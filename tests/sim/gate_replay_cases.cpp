// SPDX-License-Identifier: AGPL-3.0-only
// Where both official servers built or chose the other end of a Nether portal
// (probes travel/ground and travel/links), layout by layout.
#include "recorded.hpp"
#include "transit.hpp"
#include <cmath>
#include <format>
#include <sstream>

namespace circuit::test::transit {
namespace {
using recorded::Json;

// "fill x y z x y z block" or "setblock x y z block"
void build(const std::string& line, std::vector<CommandBody>& out) {
    std::istringstream in(line);
    std::string word, block;
    BlockPos a, b;
    in >> word >> a.x >> a.y >> a.z;
    b = a;
    if (word == "fill") in >> b.x >> b.y >> b.z;
    in >> block;
    require(bool(in), line);
    const auto state = recorded::block(block);
    for (int y = a.y; y <= b.y; ++y)
        for (int z = a.z; z <= b.z; ++z)
            for (int x = a.x; x <= b.x; ++x) out.push_back(place({x, y, z}, state));
}

int number(const Json& list, std::size_t i) { return static_cast<int>(list.items().at(i).as_number()); }
Direction along(const Json& axis) { return axis.as_string() == "x" ? Direction::east : Direction::south; }

// The opening that the traveller leaves through, as the probe writes it.
// `read` tells which chunks of a flat Overworld are loaded before the body leaves.
enum class Read { all, east, none };
std::string passage(const std::string& version, Opening entry, DimensionId from, const std::vector<std::string>& built,
                    const std::vector<Opening>& exits, Read read = Read::all, std::optional<Vec3> body = {}) {
    Transit world("java-" + version);
    if (from == lower) {
        world.config.overworld_floor_y = -61;
        world.open(world.strict->dump());
    }
    const auto to = from == surface ? lower : surface;
    std::vector<CommandBody> ground{SetGameRule{"doTileDrops", 0}};
    const int reach = to == lower ? 3 : 2;
    const ChunkPos middle = chunk_of({to == lower ? entry.origin.x >> 3 : entry.origin.x * 8, 0,
                                      to == lower ? entry.origin.z >> 3 : entry.origin.z * 8});
    if (read == Read::all) world.advance(world.admit({ticket(7, middle, static_cast<std::uint8_t>(reach))}, [&](auto) { return to; }));
    if (read == Read::east) world.advance(world.admit({ticket(7, {middle.x + 1, middle.z}, 0)}, [&](auto) { return to; }));
    for (const auto& line : built) build(line, ground);
    world.advance(world.admit(std::move(ground), [&](auto) { return to; }));
    ignite(world, from, entry, 8);
    for (std::uint32_t i = 0; i < exits.size(); ++i) ignite(world, to, exits[i], 9 + i);
    // The probe summons at a whole number across the plane, which means the middle of that block.
    const Vec3 at = body.value_or(Vec3{entry.origin.x + (entry.along == Direction::east ? 1.5 : .5), entry.origin.y + .25,
                                       entry.origin.z + (entry.along == Direction::east ? .5 : 1.5)});
    world.advance(world.admit({SpawnItem{at, {}, {items::coal, 1}, 200, 20}}, [&](auto) { return from; }));
    for (int i = 0; i < 6; ++i) {
        const auto state = world.advance({});
        for (const auto& e : state.level(to).entities) {
            if (e.kind != EntityKind::item || e.item().stack.item != items::coal) continue;
            const auto gate = gameplay::detail::nether_opening(block_of(e.position), [&](BlockPos p) { return state_at(state, p, to); });
            if (!gate) return std::format("beside a portal at {} {} {}", e.position.x, e.position.y, e.position.z);
            return std::format("{} {} {} {} {}x{}", gate->along == Direction::east ? "x" : "z", gate->origin.x, gate->origin.y,
                               gate->origin.z, gate->width, gate->height);
        }
    }
    return "stayed";
}

// In travel/back nobody has been in the Overworld near the target, except
// where the name of the case says so.
void replay(const std::string& probe, const std::string& version) {
    std::string wrong;
    int count = 0, differ = 0;
    recorded::each("travel/" + probe, version, [&](const std::string& name, const Json& value) {
        const auto& entry = recorded::at(value, "entry");
        const auto& seen = recorded::at(value, "gate");
        if (!seen.find("corner")) return; // the body was not seen in time
        std::vector<std::string> built;
        std::vector<Opening> exits;
        if (const auto* list = value.find("built"))
            for (const auto& l : list->items()) built.push_back(l.as_string());
        if (const auto* list = value.find("exits"))
            for (const auto& e : list->items())
                exits.push_back({{number(e, 0), number(e, 1), number(e, 2)}, along(e.items().at(3)), number(e, 4), number(e, 5)});
        const auto& corner = recorded::at(seen, "corner");
        const auto& size = recorded::at(seen, "size");
        const bool x = recorded::at(seen, "axis").as_string() == "x";
        const auto expected = std::format("{} {} {} {} {}x{}", x ? "x" : "z", number(corner, 0), number(corner, 1), number(corner, 2),
                                          number(size, x ? 0 : 2), number(size, 1));
        const auto* place = value.find("from");
        const auto from = place || entry.items().at(4).as_string() != "overworld" ? lower : surface;
        const auto read = from == surface || name.ends_with("the ground is there before") ? Read::all :
                          name.ends_with("the next chunk is there before") ? Read::east : Read::none;
        std::optional<Vec3> body;
        if (place) body = Vec3{place->items().at(0).as_number(), place->items().at(1).as_number(), place->items().at(2).as_number()};
        const auto here = passage(version, {{number(entry, 0), number(entry, 1), number(entry, 2)}, along(entry.items().at(3)), 2, 3},
                                  from, built, exits, read, body);
        ++count;
        if (here != expected && ++differ <= 40) wrong += std::format("\n{}: recorded {}, here {}", name, expected, here);
    });
    require(count > 35 && !differ, std::format("{} {}: {} of {} differ{}", probe, version, differ, count, wrong));
}

// A body that lands within a block slides out of it to a drawn side, along z
// here, and water lifts it a little.
std::string column(double x, double y, double z) {
    return std::format("{} {}{}", std::floor(x), std::round(y * 50) / 50, std::abs(z - .5) < 1 ? "" : std::format(" {}", z));
}

// Where a gateway without an exact exit sets a body down (probe travel/gateways).
void exits(const std::string& version) {
    constexpr BlockPos from{284, 90, 0}, exit{300, 80, 0};
    std::string wrong;
    int count = 0;
    recorded::each("travel/gateways", version, [&](const std::string& name, const Json& value) {
        const auto* built = value.find("built");
        if (!built) return;
        Transit world("java-" + version);
        const auto there = [](auto) { return destination; };
        world.advance(world.admit({ticket(7, chunk_of(exit), 3)}, there));
        std::vector<CommandBody> blocks{SetGameRule{"doTileDrops", 0}, place(from, registry_block("end_gateway"))};
        for (const auto& b : built->items())
            blocks.push_back(place({number(b, 0), number(b, 1), number(b, 2)}, recorded::block(b.items().at(3).as_string())));
        auto scene = world.advance(world.admit(std::move(blocks), there));
        for (auto& [at, box] : scene.level(destination).block_entities)
            if (at == from) {
                box.gateway->exit = exit;
                box.gateway->age = 300;
            }
        world.open(scene);
        world.advance(world.admit({SpawnItem{{from.x + .5, from.y + .2, from.z + .5}, {}, {items::coal, 1}, 200, 20}}, there));
        std::string here = "stayed";
        for (int i = 0; i < 4 && here == "stayed"; ++i)
            for (const auto& e : world.advance({}).level(destination).entities)
                if (e.position.x > 290) here = column(e.position.x, std::ceil(e.position.y), e.position.z);
        const auto& to = recorded::at(recorded::at(value, "at"), "Pos").items();
        const auto expected = column(to.at(0).as_number(), to.at(1).as_number(), to.at(2).as_number());
        ++count;
        if (here != expected) wrong += std::format("\n{}: recorded {}, here {}", name, expected, here);
    });
    require(count > 100 && wrong.empty(), std::format("{} cases{}", count, wrong));
}

CIRCUIT_TEST("a gateway finds the ground around its exit that the official servers find (1.21.4)") { exits("1.21.4"); }
CIRCUIT_TEST("a gateway finds the ground around its exit that the official servers find (1.21.8)") { exits("1.21.8"); }
CIRCUIT_TEST("new frames stand where the official servers build them (1.21.4)") { replay("ground", "1.21.4"); }
CIRCUIT_TEST("new frames stand where the official servers build them (1.21.8)") { replay("ground", "1.21.8"); }
CIRCUIT_TEST("a new Overworld frame stands beside a target that nobody had loaded (1.21.4)") { replay("back", "1.21.4"); }
CIRCUIT_TEST("a new Overworld frame stands beside a target that nobody had loaded (1.21.8)") { replay("back", "1.21.8"); }
CIRCUIT_TEST("a portal leads to the exit that the official servers choose (1.21.4)") { replay("links", "1.21.4"); }
CIRCUIT_TEST("a portal leads to the exit that the official servers choose (1.21.8)") { replay("links", "1.21.8"); }
// A body in a lit frame while the server keeps the Nether closed: the cooldown
// after every turn there, outside and there again (probe travel/shut).
void shut(const std::string& version) {
    const std::map<std::string, EntityKind> kinds{
        {"item", EntityKind::item}, {"pig", EntityKind::pig}, {"zombie", EntityKind::zombie}, {"boat", EntityKind::boat},
        {"minecart", EntityKind::minecart}, {"orb", EntityKind::experience_orb}, {"tnt", EntityKind::primed_tnt},
        {"snowball", EntityKind::snowball}, {"pearl", EntityKind::ender_pearl}, {"arrow", EntityKind::arrow},
        {"trident", EntityKind::trident}, {"crystal", EntityKind::end_crystal}};
    std::string wrong;
    int compared = 0;
    recorded::each("travel/shut", version, [&](const std::string& name, const Json& value) {
        const auto kind = kinds.find(name);
        if (kind == kinds.end()) return;
        Transit world("java-" + version);
        world.advance(world.admit({ticket(1, {}, 3), SetDifficulty{2}, SetGameRule{"doMobSpawning", 0}, SetGameRule{"doTileDrops", 0}}));
        std::vector<CommandBody> floor;
        for (int x = 0; x <= 15; ++x)
            for (int z = 0; z <= 15; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
        world.advance(world.admit(std::move(floor)));
        ignite(world, surface, {{4, 64, 8}, Direction::east, 3, 3}, 8);
        if (kind->second == EntityKind::pig)
            world.advance(world.admit({SpawnAnimal{.species = AnimalSpecies::pig, .position = {5.5, 64, 12.5}}}));
        auto state = world.strict->dump();
        state.host_rules.nether = false;
        auto& all = state.level(surface).entities;
        auto& body = kind->second == EntityKind::pig ? all.back() : all.emplace_back(kind->second);
        body.position = {5.5, 65.3, 8.5};
        if (!body.id.value) body.assign_spawn_id({state.next_entity_id++});
        body.uuid = {21, body.id.value};
        if (body.kind != EntityKind::pig) body.seeded = true;
        if (body.kind == EntityKind::trident) {
            body.trident().projectile = {items::trident, 1};
            body.trident().ownerless = true;
        }
        if (body.kind == EntityKind::primed_tnt) body.tnt().fuse = 100;
        if (body.kind == EntityKind::ender_pearl) body.ender_pearl().thrown.emplace().ownerless = true;
        if (body.kind == EntityKind::item) body.item().stack = {items::apple, 1};
        try {
            world.open(state);
        } catch (const std::exception& e) {
            wrong += std::format("\n  {}: {}", name, e.what());
            return;
        }
        const auto find = [&](WorldDump& all) -> Entity* {
            for (auto& e : all.level(surface).entities)
                if (e.uuid.high == 21 && e.kind == kind->second) return &e;
            return nullptr;
        };
        const auto stage = [&](std::string_view part, double z, int turns) {
            state = world.strict->dump();
            auto* e = find(state);
            if (!e) return void(wrong += std::format("\n  {} {}: gone", name, part));
            e->position = {5.5, 65.3, z};
            e->velocity = {};
            world.open(state);
            const auto& rows = recorded::at(value, part).items();
            std::size_t row = 0;
            for (int turn = 1; turn <= turns; ++turn) {
                state = world.advance({});
                e = find(state);
                if (!e) return void(wrong += std::format("\n  {} {} turn {}: gone", name, part, turn));
                while (row + 1 < rows.size() && rows[row + 1].items().at(0).as_number() <= turn) ++row;
                const auto expected = static_cast<int>(
                    recorded::at(recorded::at(rows[row].items().at(1), "lit"), "PortalCooldown").as_number());
                const int here = e->kind == EntityKind::item ? e->item().portal.cooldown : e->gateway_wait;
                ++compared;
                if (here != expected) wrong += std::format("\n  {} {} turn {}: {}, recorded {}", name, part, turn, here, expected);
            }
        };
        stage("stay", 8.5, 5);
        stage("out", 12.5, 4);
        if (kind->second != EntityKind::item) stage("again", 8.5, 4); // a resting item looks around only every fourth turn
    });
    require(wrong.empty(), wrong);
    require(compared >= 140, std::format("{} turns", compared));
}
CIRCUIT_TEST("a closed Nether costs every body the cooldown of a trip (1.21.4)") { shut("1.21.4"); }
CIRCUIT_TEST("a closed Nether costs every body the cooldown of a trip (1.21.8)") { shut("1.21.8"); }

// What flies on through such a frame slows down and falls like everywhere.
CIRCUIT_TEST("a closed Nether does not hold the drag and the gravity of a turn") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"})
        for (const auto kind : {EntityKind::arrow, EntityKind::trident, EntityKind::falling_block}) {
            Transit world(version);
            world.advance(world.admit({ticket(1, {}, 3), SetGameRule{"doTileDrops", 0}}));
            ignite(world, surface, {{2, 64, 6}, Direction::east, 3, 3}, 8);
            auto state = world.strict->dump();
            state.host_rules.nether = false;
            for (const double x : {3.5, 11.5}) {
                auto& body = state.level(surface).entities.emplace_back(kind);
                body.position = {x, 65.5, kind == EntityKind::falling_block ? 5.9 : 4.5};
                body.velocity = kind == EntityKind::falling_block ? Vec3{0, -.3, .25} : Vec3{0, 0, .55};
                body.assign_spawn_id({state.next_entity_id++});
                body.uuid = {21, body.id.value};
                body.seeded = true;
                if (kind == EntityKind::falling_block) body.falling().carried = registry_block("sand");
                if (kind == EntityKind::trident) {
                    body.trident().projectile = {items::trident, 1};
                    body.trident().ownerless = true;
                }
            }
            world.open(state);
            for (int turn = 1; turn <= 3; ++turn) { // then the sand lies on the frame
                state = world.advance({});
                const auto& bodies = state.level(surface).entities;
                require(bodies.size() == 2 && bodies[0].velocity == bodies[1].velocity && bodies[0].position.y == bodies[1].position.y &&
                            bodies[0].position.z == bodies[1].position.z,
                        std::format("{} {} turn {}", version, entity_kind_name(kind), turn));
            }
        }
}

} // namespace
} // namespace circuit::test::transit
