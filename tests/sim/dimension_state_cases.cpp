// SPDX-License-Identifier: AGPL-3.0-only
// States of the Nether and the End, and of columns that are not loaded,
// that once ended a tick, a save or a restore with an exception.
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/jukebox.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <array>
#include <format>
#include <map>

namespace {
using namespace circuit::test;
namespace disk = circuit::storage;
constexpr std::array games{"java-1.21.4", "java-1.21.8"};
constexpr std::array away{DimensionId::the_nether, DimensionId::the_end};
constexpr PlayerKey user{41, 58};
constexpr PlayerPresence near{user, {8.5, 64, 2.5}};
constexpr BlockPos cage{8, 65, 8};

struct Host : dispenser::Rack {
    using Rack::Rack;
    // A server may save after any tick and must then open what it saved.
    void save(const WorldDump& state) {
        const disk::Checkpoint c{std::string(bundle.id), std::string(portal_rules), 23, state, {}};
        const auto back = disk::decode_checkpoint(disk::encode_checkpoint(c));
        require(back.has_value(), back ? "" : "unreadable checkpoint: " + back.error());
        require(*back == c, "the checkpoint keeps the whole state");
        open(back->state);
        require(strict->dump() == state, "the restored world is the saved one");
    }
    std::size_t refused() const { return of_kind(strict->events(), TraceKind::command_rejected).size(); }
    WorldDump saved_step(std::vector<CommandBody> input = {}) {
        auto state = step(std::move(input));
        require(!refused(), "the input is accepted");
        save(state);
        return state;
    }
    BlockState part(std::string_view name) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(registry::block(id).default_state);
    }
    // A lit grass field under open air, without other sources of mobs.
    WorldDump prepare(int spawning = 0) {
        std::vector<CommandBody> field{SetDifficulty{2}, SetDayTime{18000}, SetGameRule{"randomTickSpeed", 0},
                                       SetGameRule{"doMobSpawning", spawning}, SetGameRule{"doWeatherCycle", 0}, near,
                                       PlayerMode{user, 0}};
        for (int x = 2; x <= 14; ++x)
            for (int z = 4; z <= 14; ++z) field.push_back(place({x, 63, z}, part("grass_block")));
        const auto list = admit(std::move(field), [&](std::size_t i) { return i < 5 ? DimensionId::overworld : level; });
        strict->advance(list);
        oracle->advance(list);
        require(refused() == 0, "the field is accepted");
        return strict->dump();
    }
    SetBlock spawner(EntityKind kind, int delay = 1) const {
        PassiveSpawner clock{AnimalSpecies::cow, static_cast<std::int16_t>(delay), 20, 20, 8, 3, 16, 3};
        require(set_spawner_target(clock, kind), "supported choice");
        return {cage, part("spawner").raw(), {}, true, clock};
    }
};

const Entity* born(const WorldDump& state, DimensionId level, EntityKind kind) {
    const auto& all = state.level(level).entities;
    const auto it = std::ranges::find(all, kind, &Entity::kind);
    return it == all.end() ? nullptr : &*it;
}

CIRCUIT_TEST("a spawner of every configured mob ticks and is saved in the Nether and the End") {
    for (auto game : games) for (auto level : away) {
        Host h(game, level);
        const auto field = h.prepare();
        for (auto kind : spawner_kinds) {
            if (kind == EntityKind::happy_ghast && h.bundle.protocol == 769) continue;
            h.open(field);
            // Farm animals and cats need light nine on their grass.
            const bool lit = animal_species(kind) || kind == EntityKind::cat;
            std::vector<CommandBody> input;
            if (lit) for (int x : {4, 8, 12}) for (int z : {5, 11}) input.push_back(place({x, 63, z}, h.part("glowstone")));
            input.push_back(near);
            input.push_back(h.spawner(kind, 2));
            auto state = h.saved_step(std::move(input));
            const auto name = entity_kind_name(kind);
            require(block_entity_at(state, cage, level)->spawner->delay == 1,
                    std::format("a {} cage is placed and counts down", name));
            for (int i = 0; i < 12; ++i) state = h.step({near});
            h.save(state);
            for (int i = 0; i < 3; ++i) state = h.saved_step({near});
            const bool certain = lit || kind == EntityKind::zombie || kind == EntityKind::blaze ||
                                 kind == EntityKind::skeleton || kind == EntityKind::magma_cube ||
                                 kind == EntityKind::endermite || kind == EntityKind::wither_skeleton;
            require(!certain || born(state, level, kind), std::format("the {} cage has offspring", name));
        }
    }
}

CIRCUIT_TEST("a generated Nether column with a blaze spawner is saved, reopened and ticks") {
    using Ground = circuit::gameplay::Terrain;
    using Field = circuit::gameplay::BiomeField;
    constexpr auto below = DimensionId::the_nether;
    for (auto game : games) {
        Host h(game, below);
        const auto profile = [&](DimensionId id, std::string block, std::string biome) {
            auto version = h.bundle;
            version.world = h.bundle.shape(id);
            const auto height = static_cast<std::size_t>(version.world.height);
            const std::array biomes{std::move(biome)};
            const auto field = Field::create(version, 23, biomes, [height](ChunkPos) { return Field::Cells(4 * height); }).value();
            const std::array palette{std::move(block)};
            auto ground = Ground::create(version, 23, palette, [height](ChunkPos) {
                Ground::Cells cells(height * 256);
                std::fill_n(cells.begin() + 63 * 256, 256, Ground::MaterialId{1});
                return cells;
            }, field).value();
            if (id != below) return ground;
            // As a fortress piece leaves it: a block and its device.
            auto states = std::vector<BlockState>(ground->palette().begin(), ground->palette().end());
            const auto slot = static_cast<Ground::MaterialId>(states.size());
            states.push_back(h.part("spawner"));
            return Ground::with_features(version, ground, std::move(states), [ground, slot](ChunkPos pos) {
                auto cells = ground->column(pos);
                if (pos == ChunkPos{}) cells[static_cast<std::size_t>(cage.y * 256 + cage.z * 16 + cage.x)] = slot;
                return cells;
            }, {}, [](ChunkPos pos, Ground::BlockEntities& objects) {
                if (pos != ChunkPos{}) return;
                auto& object = objects[cage];
                object.kind = BlockType::other;
                object.spawner.emplace(SpawnerMob::blaze);
            });
        };
        auto root = profile(DimensionId::overworld, "minecraft:stone", "minecraft:plains");
        root = Ground::with_dimension(h.bundle, root, below, profile(below, "minecraft:netherrack", "minecraft:nether_wastes")).value();
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{7, 29};
        seed.next_entity_id = 1;
        h.options.terrain = root;
        h.open(seed);
        auto state = h.saved_step({ticket(5, {}, 0), near, PlayerMode{user, 0}});
        require(block_entity_at(state, cage, below) && block_entity_at(state, cage, below)->spawner->mob == SpawnerMob::blaze,
                "the generated device");
        for (int i = 0; i < 60 && !born(state, below, EntityKind::blaze); ++i) state = h.step({near, SetDifficulty{2}});
        require(born(state, below, EntityKind::blaze), "the first blazes");
        h.save(state);
        h.saved_step({near});
    }
}

CIRCUIT_TEST("caged monsters follow the light limits of their dimension and species") {
    // Observed on both official servers in all three dimensions.
    struct Limit { EntityKind kind; int nether, elsewhere; };
    constexpr Limit limits[]{{EntityKind::zombie, 7, 0}, {EntityKind::skeleton, 7, 0}, {EntityKind::wither_skeleton, 7, 0},
                             {EntityKind::blaze, 11, 11}, {EntityKind::silverfish, 11, 11}, {EntityKind::piglin, 11, 11},
                             {EntityKind::hoglin, 15, 15}, {EntityKind::magma_cube, 15, 15}};
    for (auto game : games) for (auto level : level_order) {
        Host h(game, level);
        const auto field = h.prepare();
        const auto block = registry::find_block(h.bundle.schema.content_release, "light").value();
        for (const int brightness : {7, 8, 11, 12, 15}) {
            h.open(field);
            const auto text = std::to_string(brightness);
            const std::array props{registry::Property{"level", text}, registry::Property{"waterlogged", "false"}};
            const auto lamp = BlockState::registered(registry::state_of(block, props).value());
            std::vector<CommandBody> input{near};
            // A roof and walls keep the sky out of the Overworld room.
            for (int y = 64; y <= 68; ++y) for (int x = 2; x <= 14; ++x) for (int z = 4; z <= 14; ++z) {
                const bool wall = y == 68 || x == 2 || x == 14 || z == 4 || z == 14;
                if (BlockPos{x, y, z} != cage) input.push_back(place({x, y, z}, wall ? blocks::stone() : lamp));
            }
            h.step(std::move(input));
            const auto room = h.step({near});
            for (const auto& limit : limits) {
                h.open(room);
                auto state = h.step({near, h.spawner(limit.kind)});
                for (int i = 0; i < 16; ++i) state = h.step({near});
                const bool expected = brightness <= (level == DimensionId::the_nether ? limit.nether : limit.elsewhere);
                require((born(state, level, limit.kind) != nullptr) == expected,
                        std::format("{} at block light {}", entity_kind_name(limit.kind), brightness));
            }
        }
    }
}

CIRCUIT_TEST("caged fish follow the sea level of their dimension") {
    // Observed on both official servers: cod appear at height 25 of the
    // Nether, not at 40, and nowhere in the End.
    for (auto game : games) for (auto level : away) for (const int y : {25, 40}) {
        Host h(game, level);
        h.prepare();
        std::vector<CommandBody> pool{near};
        for (int dy = -4; dy <= 4; ++dy) for (int x = 3; x <= 13; ++x) for (int z = 3; z <= 13; ++z)
            pool.push_back(place({x, y + dy, z}, dy == -4 || x == 3 || x == 13 || z == 3 || z == 13 ? blocks::stone() : blocks::water_source()));
        const PlayerPresence swimmer{user, {8.5, double(y + 5), 8.5}};
        h.step(std::move(pool));
        auto set = h.spawner(EntityKind::cod);
        set.pos = {8, y, 8};
        auto state = h.step({swimmer, set});
        for (int i = 0; i < 16; ++i) state = h.step({swimmer});
        require((born(state, level, EntityKind::cod) != nullptr) == (level == DimensionId::the_nether && y == 25), "sea level");
        h.save(state);
    }
}

CIRCUIT_TEST("a spawner minecart and a trial spawner raise farm animals in the Nether and the End") {
    constexpr std::array animals{EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::chicken};
    for (auto game : games) for (auto level : away) {
        Host h(game, level);
        h.prepare(1); // the rule also holds a trial spawner back
        std::vector<CommandBody> lamps{near};
        for (int x : {4, 8, 12}) for (int z : {5, 11}) lamps.push_back(place({x, 63, z}, h.part("glowstone")));
        const auto field = h.step(std::move(lamps));
        for (auto kind : animals) for (const bool trial : {false, true}) {
            h.open(field);
            std::vector<CommandBody> input{near};
            if (trial) {
                trial::Config config;
                trial::Spawn choice;
                choice.id = entity_kind_name(kind);
                choice.baby = kind == EntityKind::cow || kind == EntityKind::sheep;
                config.potentials.push_back({std::move(choice), 1});
                config.interval = 1;
                trial::Spawner s;
                s.normal = s.ominous = config;
                SetBlock set{cage, h.part("trial_spawner").raw(), {}, true};
                set.trial = trial::Record(std::move(s));
                input.push_back(std::move(set));
            } else {
                SummonEntity cart{"minecraft:spawner_minecart", {8.5, 64, 8.5}, {}};
                cart.cart.emplace().cage = *h.spawner(kind).spawner;
                input.push_back(std::move(cart));
            }
            auto state = h.saved_step(std::move(input));
            for (int i = 0; i < 120 && !born(state, level, kind); ++i) state = h.step({near});
            const auto* calf = born(state, level, kind);
            require(calf && breeding_host(kind, calf->animal().activity.origin, level),
                    std::format("a {} from a {} that may live here in {} of {}{}", entity_kind_name(kind), trial ? "trial" : "cart",
                                static_cast<int>(level), game, calf ? "" : ": none"));
            h.save(state);
            for (int i = 0; i < 10; ++i) state = h.step({near});
            h.save(state);
        }
    }
}

CIRCUIT_TEST("a hook in a player waits while the player stands in a column that is not loaded") {
    constexpr PlayerKey angler{17, 20}, target{94, 24};
    constexpr Vec3 feet{5.5, 64, 2.5}, far{4000.5, 64, 6.5};
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        constexpr PlayerFishing cast{angler, 36, 0, 0, 15};
        h.step({ticket(2, {}, 1), place({5, 63, 2}, blocks::stone()), place({5, 63, 6}, blocks::stone()),
                PlayerPresence{angler, feet}, PlayerMode{angler, 0}, SetPlayerSlot{angler, 36, {items::fishing_rod, 1}},
                PlayerPresence{target, {5.5, 64, 6.5}}, PlayerMode{target, 0}});
        auto state = h.step({cast});
        const auto line = [&]() -> const Entity* { return born(state, DimensionId::overworld, EntityKind::fishing_bobber); };
        for (int i = 0; i < 8 && line() && line()->fishing().state != FishingState::hooked; ++i) state = h.step();
        require(line() && line()->fishing().target_player == target && line()->fishing().state == FishingState::hooked,
                "the hook sits in the player");
        const auto held = line()->position;
        state = h.step({PlayerTransport{target, PlayerTransport::Mode::teleport, far}});
        for (int i = 0; i < 3; ++i) {
            require(line() && line()->position == held && line()->fishing().target_player == target, "the hook waits");
            h.save(state);
            state = h.step();
        }
        // The column arrives. The hook joins its target, which is now out
        // of reach of the rod.
        state = h.step({ticket(3, chunk_of(block_of(far)), 1)});
        for (int i = 0; i < 4; ++i) state = h.step();
        require(!line(), "the line breaks over the distance");
    }
}

CIRCUIT_TEST("a stored fill leaves command blocks of the same state alone in 1.21.4") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        const bool modern = h.bundle.protocol == 772;
        const auto block = h.part("command_block");
        const auto program = [&](std::string text) {
            CommandMemory data;
            data.command = std::move(text);
            return CommandRecord(std::move(data));
        };
        SetBlock prior{{1, 64, 0}, block.raw(), {}, true};
        prior.program = program("say y");
        auto state = h.step({ScoreMutation{ScoreMutation::Create{"r", "cells"}}, prior});
        const auto before = *block_entity_at(state, {1, 64, 0});
        StoredPlacement fill{{0, 64, 0}, {3, 64, 0}, block.raw(), true, {}, {}};
        fill.program = program("say x");
        fill.stores = {{false, std::vector<ScoreKey>{{"n", "r"}}}};
        // Recorded: 1.21.8 replaces the text and counts four cells, 1.21.4
        // counts three. The second fill changes nothing in either.
        for (const int count : {modern ? 4 : 3, 0}) {
            state = h.step({fill});
            const auto result = of_kind(h.strict->events(), TraceKind::placement_result);
            require(!h.refused() && result.size() == 1, "one placement");
            require(result.front().b == static_cast<std::uint64_t>(count),
                    std::format("{} changed cells of {} in {}", result.front().b, count, game));
            for (int x = 0; x < 4; ++x) {
                const auto* cell = block_entity_at(state, {x, 64, 0});
                require(cell && cell->program && cell->program->command == (x == 1 && !modern ? "say y" : "say x"), "text");
            }
            require(modern || *block_entity_at(state, {1, 64, 0}) == before, "the old block keeps its data");
            h.save(state);
        }
    }
}

CIRCUIT_TEST("a stored fill of jukeboxes over a record is refused as a whole or clears the record") {
    for (auto game : games) {
        Host h(game, DimensionId::overworld);
        auto songs = std::make_shared<GameData>();
        songs->jukebox_song = [](const ItemStack& item) -> std::optional<GameData::JukeboxSong> {
            if (item.item == items::music_disc_11) return GameData::JukeboxSong{0, 1, 11};
            return {};
        };
        h.options.data = std::move(songs);
        h.open(h.strict->dump());
        const auto empty = h.part("jukebox");
        auto state = h.step({ScoreMutation{ScoreMutation::Create{"r", "cells"}}, place({1, 64, 0}, empty),
                             place({2, 64, 0}, empty), PlayerPresence{user, {1.5, 64, 2.5}}, PlayerMode{user, 0},
                             SetPlayerSlot{user, 36, {items::music_disc_11, 1}},
                             PlayerUse{user, 36, {1, 64, 0}, Direction::south, Direction::north, Direction::north,
                                       false, true, 3, 3}});
        require(jukebox_record(state_at(state, {1, 64, 0})) == true, "a loaded jukebox");
        StoredPlacement fill{{0, 64, 0}, {3, 64, 0}, empty.raw(), true, {}, {}};
        fill.stores = {{false, std::vector<ScoreKey>{{"n", "r"}}}};
        const auto before = state;
        state = h.step({fill});
        const auto result = of_kind(h.strict->events(), TraceKind::placement_result);
        require(result.size() == 1, std::format("{} results in {}", result.size(), game));
        if (h.bundle.protocol == 769) {
            // Recorded: two cells, and the record is gone without a drop.
            require(!h.refused() && result.front().b == 2,
                    std::format("{} blocks count, {} refusals", result.front().b, h.refused()));
            require(jukebox_record(state_at(state, {1, 64, 0})) == false &&
                    (!block_entity_at(state, {1, 64, 0}) || block_entity_at(state, {1, 64, 0})->slots.front().empty()), "an empty jukebox");
            require(state.overworld().entities.empty(), "no drop");
        } else {
            // 1.21.8 hides the record behind the empty state. The model has
            // no such jukebox, so neither setblock nor a fill makes one.
            require(h.refused() == 1 && !result.front().b && state.overworld().blocks == before.overworld().blocks,
                    "nothing is placed");
            require(block_entity_at(state, {1, 64, 0})->slots == block_entity_at(before, {1, 64, 0})->slots, "the record stays");
        }
        h.save(state);
    }
}

// The same cells through `fill` and `setblock` as world operations.
CIRCUIT_TEST("a world operation that a block entity refuses leaves the engine running") {
    for (auto game : games) {
        const bool modern = std::string_view(game) == "java-1.21.8";
        Host h(game, DimensionId::overworld);
        auto songs = std::make_shared<GameData>();
        songs->jukebox_song = [](const ItemStack& item) -> std::optional<GameData::JukeboxSong> {
            if (item.item == items::music_disc_11) return GameData::JukeboxSong{0, 1, 11};
            return {};
        };
        h.options.data = std::move(songs);
        h.open(h.strict->dump());
        const auto empty = h.part("jukebox");
        CommandMemory text;
        text.command = "say y";
        SetBlock machine{{5, 64, 0}, h.part("command_block").raw(), {}, true};
        machine.program = CommandRecord(std::move(text));
        const auto before = h.step({place({1, 64, 0}, empty), place({2, 64, 0}, empty), machine,
                                    PlayerPresence{user, {1.5, 64, 2.5}}, PlayerMode{user, 0},
                                    SetPlayerSlot{user, 36, {items::music_disc_11, 1}},
                                    PlayerUse{user, 36, {1, 64, 0}, Direction::south, Direction::north, Direction::north,
                                              false, true, 3, 3}});
        require(jukebox_record(state_at(before, {1, 64, 0})) == true, "a loaded jukebox");
        const auto run = [&](BlockPos first, BlockPos last, BlockState state, bool single) {
            FillBlocks fill{first, last, state.raw()};
            fill.single = single;
            StoredPlacement body{first, first, 0, false, {}, {}};
            body.return_only = true;
            body.operation = fill;
            const auto next = h.step({body});
            const auto result = of_kind(h.strict->events(), TraceKind::placement_result);
            require(result.size() == 1, std::format("{} results in {}", result.size(), game));
            h.save(next);
            return std::pair{result.front().b, next};
        };
        const auto [changed, state] = run({0, 64, 0}, {3, 64, 0}, empty, false);
        if (modern) {
            require(!changed && state.overworld().blocks == before.overworld().blocks, "nothing is placed");
            require(block_entity_at(state, {1, 64, 0})->slots == block_entity_at(before, {1, 64, 0})->slots, "the record stays");
        } else {
            require(changed == 2, std::format("{} blocks count", changed));
            require(jukebox_record(state_at(state, {1, 64, 0})) == false && state.overworld().entities.empty(), "an empty jukebox, no drop");
        }
        (void)run({1, 64, 0}, {1, 64, 0}, empty, true);
        (void)run({4, 64, 0}, {6, 64, 0}, h.part("command_block"), false);
        const auto [stones, last] = run({4, 64, 0}, {6, 64, 0}, blocks::stone(), false);
        require(stones == 3 && state_at(last, {5, 64, 0}) == blocks::stone(), std::format("{} blocks of stone in {}", stones, game));
    }
}
} // namespace
