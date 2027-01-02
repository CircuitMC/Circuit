// SPDX-License-Identifier: AGPL-3.0-only
#include "server_inputs.hpp"
#include "../../src/server/wire.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/maps.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>

namespace circuit::bench {
namespace {
using namespace contracts;
using gameplay::Terrain;

constexpr std::uint64_t mix(std::uint64_t v) {
    v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9ULL;
    v = (v ^ (v >> 27)) * 0x94d049bb133111ebULL;
    return v ^ (v >> 31);
}
constexpr std::uint64_t cell(int x, int y, int z) {
    return mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32 | static_cast<std::uint32_t>(z)) ^
           mix(0x9e3779b97f4a7c15ULL * static_cast<std::uint32_t>(y + 4096));
}
// Lattice values of 0 to 255, interpolated in whole numbers.
constexpr int noise(int x, int y, int z, int scale) {
    const auto floor = [scale](int v) { return v >= 0 ? v / scale : -((scale - 1 - v) / scale); };
    const int bx = floor(x), by = floor(y), bz = floor(z);
    const int fx = x - bx * scale, fy = y - by * scale, fz = z - bz * scale;
    std::int64_t sum = 0;
    for (int i = 0; i < 8; ++i) {
        const int dx = i & 1, dy = i >> 1 & 1, dz = i >> 2;
        const auto weight = static_cast<std::int64_t>(dx ? fx : scale - fx) * (dy ? fy : scale - fy) * (dz ? fz : scale - fz);
        sum += weight * static_cast<std::int64_t>(mix(cell(bx + dx, by + dy, bz + dz)) >> 56);
    }
    return static_cast<int>(sum / (static_cast<std::int64_t>(scale) * scale * scale));
}
constexpr int surface(int x, int z) { return 70 + noise(x, 0, z, 48) / 8 + noise(x, 1, z, 12) / 64; }

// Hills of 70 to 104 with a soil cover, ores and caves: more than nine
// occupied sections and mixed palettes. Generated layers cannot emit light.
Terrain::Handle hills(const VersionBundle& bundle, std::uint64_t seed) {
    enum : std::uint16_t { air, stone, deepslate, dirt, grass, granite, coal };
    const std::array names{std::string("minecraft:stone"), std::string("minecraft:deepslate"), std::string("minecraft:dirt"),
                           std::string("minecraft:grass_block"), std::string("minecraft:granite"),
                           std::string("minecraft:coal_ore")};
    auto terrain = Terrain::create(bundle, seed, names, [](ChunkPos pos) {
        Terrain::Cells cells(384 * 256);
        for (int z = 0; z < 16; ++z)
            for (int x = 0; x < 16; ++x) {
                const int wx = pos.x * 16 + x, wz = pos.z * 16 + z, top = surface(wx, wz);
                for (int y = -64; y <= top; ++y) {
                    const auto draw = cell(wx, y, wz) % 1000;
                    std::uint16_t material = y == top ? grass : y > top - 4 ? dirt : y < 0 ? deepslate : stone;
                    if (y > -60 && y < top - 8 && noise(wx, y, wz, 16) > 160) material = air;
                    else if (y <= top - 4 && draw < 8) material = coal;
                    else if (y >= 0 && y <= top - 4 && noise(wx, y + 512, wz, 8) > 190) material = granite;
                    cells[static_cast<std::size_t>((y + 64) * 256 + z * 16 + x)] = material;
                }
            }
        return cells;
    }, {}, {}, Terrain::Materials::natural);
    if (!terrain) throw std::runtime_error(terrain.error());
    return *terrain;
}

ServerInput base() {
    ServerInput input;
    input.options.chunk_lifecycle = runtime::ChunkLifecycle::live;
    input.world.entity_namespace = entity::Uuid{89, 17};
    input.world.next_entity_id = 1;
    return input;
}
using Commands = std::vector<CommandBody>;
constexpr Tick scene = 40; // when the columns of the first clients are there

// One layer of dirt with its top at 0, no weather and no mobs but the scene's.
ServerInput flat() {
    auto input = base();
    input.options.overworld_floor_y = -1;
    input.view = 6;
    return input;
}
Commands quiet() {
    return {SetGameRule{"doMobSpawning", 0}, SetGameRule{"doWeatherCycle", 0}, SetGameRule{"doDaylightCycle", 0}, SetDayTime{1000}};
}
CommandBody put(BlockPos pos, gameplay::BlockState state) { return SetBlock{pos, state.raw(), std::nullopt}; }
gameplay::BlockState named(const VersionBundle& bundle, std::string_view name) {
    const auto block = gameplay::registry::find_block(bundle.schema.content_release, name);
    if (!block) throw std::runtime_error("unknown block");
    return gameplay::BlockState::registered(gameplay::registry::block(*block).default_state);
}

// Open hoppers over plain ground in 20 columns, and beside them, out of
// their reach, full stacks that neither merge nor vanish.
void farm(ServerInput& input, int hoppers, int items) {
    input.commands = [=](Tick time) {
        auto out = time == 0 ? quiet() : Commands{};
        if (time != scene) return out;
        constexpr int columns = 20;
        for (int i = 0; i < hoppers; ++i) {
            const int column = i % columns, place = i / columns;
            out.push_back(put({column % 5 * 16 + place % 9, 0, column / 5 * 16 + place / 9 % 16}, gameplay::blocks::hopper()));
            if (place >= 9 * 16) out.back() = put({column % 5 * 16 + place - 9 * 16, 3, column / 5 * 16}, gameplay::blocks::hopper());
        }
        for (int i = 0; i < items; ++i) {
            const int column = i % columns, place = i / columns;
            out.push_back(SpawnItem{{column % 5 * 16 + 11.5 + place % 4, 0, column / 5 * 16 + place / 4 % 16 + .5}, {}, {1, 64}, 32767, -32768});
        }
        return out;
    };
}
} // namespace

ServerInput server_input(std::string_view name, const VersionBundle& bundle, std::optional<int> view) {
    auto input = base();
    if (name == "client_terrain" || name == "client_terrain_walk" || name == "join_terrain") {
        input.options.terrain = hills(bundle, input.seed);
        input.clients = {{8.5, surface(8, 8) + 1., 8.5}};
        if (name == "join_terrain") {
            // The columns are there, so this is the cost of showing them.
            input.clients.push_back(input.clients.front());
            input.late = 1;
            input.ticks = 40;
        }
        input.commands = [lamp = named(bundle, "minecraft:glowstone")](Tick time) {
            auto out = time == 0 ? quiet() : Commands{};
            if (time == scene)
                for (int x = -40; x <= 56; x += 16)
                    for (int z = -40; z <= 56; z += 16) out.push_back(put({x, surface(x, z) + 1, z + 3}, lamp));
            return out;
        };
        if (name == "client_terrain_walk") {
            // A creative client in the air: no collision or fall decides its way.
            input.game_mode = 1;
            input.clients.front().y = 140;
            input.move = [from = input.clients.front()](std::size_t, int turn) {
                return turn < 0 ? std::nullopt : std::optional(Vec3{from.x + turn * .2, from.y, from.z});
            };
        }
    } else if (name == "farm") {
        input = flat();
        farm(input, 3000, 2000);
        input.clients = {{40.5, 0, -7.5}};
        input.ticks = 600;
    } else if (name == "farm60") {
        input = flat();
        farm(input, 500, 500);
        for (int i = 0; i < 60; ++i) input.clients.push_back({10.5 + i, 0, -7.5});
        input.ticks = 400;
    } else if (name == "hall400" || name == "hall400_desks") {
        // A cell of one block for each of 400 adults without a trade. They
        // look for a bed, a bell and a job. Smithing tables give each a job.
        input = flat();
        input.clients = {{-4.5, 0, 20.5}};
        input.ticks = 800;
        input.commands = [wall = gameplay::blocks::glass(), desk = named(bundle, "minecraft:smithing_table"),
                          desks = name == "hall400_desks"](Tick time) {
            auto out = time == 0 ? quiet() : Commands{};
            if (time == scene)
                for (int x = 0; x <= 40; ++x)
                    for (int z = 0; z <= 40; ++z)
                        if (x % 2 == 0 || z % 2 == 0)
                            for (int y = 0; y < 2; ++y)
                                out.push_back(put({x, y, z}, desks && !y && x % 2 && x < 40 && z && z % 2 == 0 ? desk : wall));
            if (time == scene + 1)
                for (int i = 0; i < 400; ++i) {
                    SpawnResident adult;
                    adult.position = {i % 20 * 2 + 1.5, 0, i / 20 * 2 + 1.5};
                    adult.persistent = true;
                    out.push_back(adult);
                }
            return out;
        };
    } else if (name == "dust200") {
        // 200 lines of 15 dust on wool. Every line switches in every tick:
        // 3000 changes of dust.
        input = flat();
        input.clients = {{-40.5, 0, 20.5}};
        input.ticks = 200;
        input.commands = [wool = named(bundle, "minecraft:white_wool")](Tick time) {
            auto out = time == 0 ? quiet() : Commands{};
            if (time < scene) return out;
            for (int i = 0; i < 200; ++i) {
                const BlockPos start{i % 4 * 18 - 32, 0, i / 4 * 2 - 30};
                if (time == scene)
                    for (int x = 1; x <= 15; ++x) {
                        out.push_back(put({start.x + x, -1, start.z}, wool));
                        out.push_back(put({start.x + x, 0, start.z}, gameplay::blocks::wire()));
                    }
                else out.push_back(put(start, time % 2 ? gameplay::blocks::redstone_block() : gameplay::blocks::air()));
            }
            return out;
        };
    } else if (name == "maps64") {
        // A wall of 8 by 8 framed maps and 60 clients in front of it.
        input = flat();
        for (int i = 0; i < 60; ++i) input.clients.push_back({i % 10 * 1.5 - 3, 0, 6. + i / 10 * 1.5});
        input.ticks = 200;
        for (int i = 0; i < 64; ++i) {
            auto& map = input.world.maps.emplace_back();
            map.id = i;
            map.locked = true;
            for (std::size_t n = 0; n < map.colors.size(); ++n)
                map.colors[n] = static_cast<std::uint8_t>(4 + cell(static_cast<int>(n % 128) / 4, i, static_cast<int>(n / 128) / 4) % 200);
        }
        input.world.last_map_id = 63;
        const auto part = server::Wire(bundle.protocol).components().type_id("map_id").value();
        input.commands = [part, protocol = bundle.protocol](Tick time) {
            auto out = time == 0 ? quiet() : Commands{};
            if (time != scene) return out;
            for (int i = 0; i < 64; ++i) {
                const BlockPos wall{i % 8, i / 8, 0};
                out.push_back(put(wall, gameplay::blocks::stone()));
                SummonEntity frame{"minecraft:item_frame", {wall.x + .5, double(wall.y), 1.}, {}};
                auto& object = frame.hanging.emplace().object;
                object.cell = {wall.x, wall.y, 1};
                object.face = Direction::south;
                object.item = {gameplay::items::filled_map, 1};
                object.item.components = ComponentPatch::make(protocol, {{part, {static_cast<std::byte>(i)}}}, {}, {});
                out.push_back(std::move(frame));
            }
            return out;
        };
    } else if (name == "zombies300") {
        // Zombies at night without a player to follow or a villager in the
        // world, and 700 items around them.
        input = flat();
        input.game_mode = 1;
        input.clients = {{8.5, 0, 8.5}};
        input.ticks = 400;
        input.commands = [](Tick time) {
            if (time == 0)
                return Commands{SetGameRule{"doMobSpawning", 0}, SetGameRule{"doWeatherCycle", 0}, SetGameRule{"doDaylightCycle", 0},
                                SetDayTime{18000}, SetDifficulty{2}};
            Commands out;
            if (time != scene) return out;
            for (int i = 0; i < 300; ++i) {
                SpawnZombie body;
                body.position = {i % 20 * 3 - 21.5, 0, i / 20 * 4 - 21.5};
                body.persistent = true;
                out.push_back(std::move(body));
            }
            for (int i = 0; i < 700; ++i)
                out.push_back(SpawnItem{{i % 35 * 1.7 - 21.2, 0, i / 35 * 3 - 20.2}, {}, {1, 64}, 32767, -32768});
            return out;
        };
    } else if (name == "spread60") {
        // Creative clients at night, each alone with its monsters.
        input = flat();
        input.world.spawn_monsters = input.world.spawn_water_ambient = true;
        input.game_mode = 1;
        for (int i = 0; i < 60; ++i) input.clients.push_back({i % 10 * 640 + .5, 0, i / 10 * 640 + .5});
        input.ticks = 800;
        input.commands = [](Tick time) {
            return time ? Commands{} : Commands{SetGameRule{"doWeatherCycle", 0}, SetGameRule{"doDaylightCycle", 0},
                                                SetDayTime{18000}, SetDifficulty{2}};
        };
    } else if (name == "crowd100") {
        // Creative clients who walk in circles and see each other: every one
        // has 99 viewers.
        input = flat();
        input.game_mode = 1;
        for (int i = 0; i < 100; ++i) input.clients.push_back({i % 10 * 3 - 13.5, 0, i / 10 * 3 - 13.5});
        input.ticks = 400;
        input.commands = [](Tick time) { return time ? Commands{} : quiet(); };
        input.move = [from = input.clients](std::size_t i, int turn) {
            constexpr std::array<Vec3, 4> ways{{{.2, 0, 0}, {0, 0, .2}, {-.2, 0, 0}, {0, 0, -.2}}};
            if (turn < 0) return std::optional<Vec3>{};
            auto at = from[i];
            // Eight steps along each side.
            for (int side = 0; side < 4; ++side) {
                const double steps = std::clamp(turn % 32 + 1 - side * 8, 0, 8);
                at.x += ways[static_cast<std::size_t>(side)].x * steps;
                at.z += ways[static_cast<std::size_t>(side)].z * steps;
            }
            return std::optional(at);
        };
    } else if (name == "quiet" || name == "herd200") {
        // Animals that wander by day: eight of them around one client who
        // stands still, or two hundred in front of twenty.
        const bool herd = name == "herd200";
        input = flat();
        input.game_mode = 1;
        for (int i = 0; i < (herd ? 20 : 1); ++i) input.clients.push_back({i % 5 * 3 + .5, 0, i / 5 * 3 + .5});
        input.ticks = 800;
        input.commands = [count = herd ? 200 : 8](Tick time) {
            auto out = time == 0 ? quiet() : Commands{};
            if (time != scene) return out;
            for (int i = 0; i < count; ++i) {
                SpawnAnimal body;
                body.species = i % 2 ? AnimalSpecies::sheep : AnimalSpecies::cow;
                body.position = {i % 20 * 2 - 15.5, 0, i / 20 * 3 - 12.5};
                (i % 2 ? body.mobile_livestock : body.mobile_cow) = true;
                out.push_back(body);
            }
            return out;
        };
    } else if (name == "walk200" || name == "walk1000") {
        // Animals that choose their own ways: two hundred in front of twenty
        // clients, or a thousand over the whole view of them.
        const bool spread = name == "walk1000";
        input = flat();
        input.game_mode = 1;
        for (int i = 0; i < 20; ++i) input.clients.push_back({i % 5 * 3 + .5, 0, i / 5 * 3 + .5});
        input.ticks = 800;
        input.commands = [spread](Tick time) {
            auto out = time == 0 ? quiet() : Commands{};
            if (time != scene) return out;
            constexpr std::array kinds{GroundSpecies::horse, GroundSpecies::goat, GroundSpecies::wolf, GroundSpecies::donkey};
            const int count = spread ? 1000 : 200, side = spread ? 32 : 20;
            const double gap = spread ? 4.5 : 2;
            for (int i = 0; i < count; ++i) {
                SpawnGroundMob body{.species = kinds[static_cast<std::size_t>(i) % kinds.size()]};
                body.position = {(i % side - side / 2) * gap + .5, 0, (i / side - count / side / 2) * gap + .5};
                body.natural = true;
                body.health = body.equipment.emplace(EquipmentProfile::initial(body.species)).maximum(body.species);
                out.push_back(std::move(body));
            }
            return out;
        };
    } else {
        throw std::invalid_argument("unknown input: " + std::string(name));
    }
    if (view) {
        if (*view < 2 || *view > 32) throw std::invalid_argument("view distance out of range");
        input.view = static_cast<std::uint8_t>(*view);
    }
    input.simulation = std::min(input.view, bundle.limits.max_simulation_distance);
    return input;
}

} // namespace circuit::bench
