// SPDX-License-Identifier: AGPL-3.0-only
#include "scene_fixture.hpp"
#include "../../src/gameplay/mount.hpp"
#include <circuit/storage/checkpoint.hpp>

// Bodies stand on the highest blocks, fly above them and fall out of the
// world. A frozen world presents what players do to them like at any height.
namespace circuit::test::scene {
namespace {
constexpr double top = 320, high = 330, deep = -68;

void column(Scene& h, double y) {
    if (y == top) h.tick({place({5, 319, 5}, blocks::stone()), place({3, 319, 5}, blocks::stone())});
    h.stand({3.5, y, 5.5}, -90, 20);
}
int summon(Scene& h, std::string_view kind, double y, std::string_view data) {
    h.drain();
    h.run(std::format("summon {} 5.5 {} 5.5 {{{}}}", kind, y, data));
    h.tick();
    const auto born = h.look().born;
    require(born.size() == 1, std::format("{} at {} on {}", kind, y, h.bundle.game_version));
    return born.front();
}
void touch(Scene& h, int number, bool attack = false) {
    auto w = h.play("interact").varint(number).varint(attack ? 1 : 0);
    if (!attack) w.varint(0);
    h.input(w.boolean(false).take());
}
void rise(Scene& h) {
    if (h.bundle.protocol == 769) h.input(h.play("player_command").varint(1).varint(0).varint(0).take());
    else h.input(h.play("player_input").u8(0x20).take());
}

CIRCUIT_TEST("vehicles above and below the world carry players of a frozen world") {
    for (auto version : releases) for (const double y : {top, high, deep})
        for (const std::string kind : {"oak_boat", "bamboo_chest_raft", "minecart"}) {
            Scene h(version);
            column(h, y);
            const auto number = summon(h, kind, y, kind == "minecart" ? "" : "NoGravity:1b");
            const auto what = std::format("{} at {} on {}", kind, y, version);
            Frozen world(h);
            touch(h, number);
            const auto seats = h.packet("set_passengers");
            h.drain();
            const auto refused = world.turn(false);
            const auto frames = h.selected({seats}).size();
            require(!refused && frames == 1, std::format("board {}: {} refused, {} frames", what, refused, frames));
            world.turn();
            rise(h);
            world.turn();
            require(h.selected({seats}).size() == 1, "leave " + what);
            world.turn();
            world.thaw();
            require(!h.engine->player(player)->avatar->vehicle.value, "on foot after " + what);
            for (int i = 0; i < 3; ++i) h.tick();
        }
}

CIRCUIT_TEST("vehicles above and below the world break and drop in a frozen world") {
    for (auto version : releases) for (const double y : {top, high, deep}) for (const bool creative : {false, true})
        for (const std::string kind : {"oak_boat", "minecart", "chest_minecart"}) {
            Scene h(version);
            column(h, y);
            if (!creative) h.tick({PlayerMode{player, 0}, SetPlayerSlot{player, hotbar_first, {items::iron_sword, 1}}});
            const auto number = summon(h, kind, y, kind == "oak_boat" ? "NoGravity:1b" : "");
            for (int i = 0; i < 14; ++i) h.tick();
            h.drain();
            const auto what = std::format("{} at {} on {}", kind, y, version);
            Frozen world(h);
            touch(h, number, true);
            require(!world.turn(false), "hit " + what);
            for (int i = 0; i < 12; ++i) world.turn();
            touch(h, number, true);
            world.turn(false);
            const auto seen = h.look();
            require(std::ranges::contains(seen.gone, number) && seen.born.empty() == creative, "break " + what);
            world.thaw();
            for (int i = 0; i < 3; ++i) h.tick();
        }
}
void use(Scene& h, float yaw = -90, float pitch = -20) {
    h.input(h.play("use_item").varint(0).varint(++h.sequence).f32(yaw).f32(pitch).take());
}
// Status 4 drops one item, status 5 lets go of the item in use.
void act(Scene& h, int status) {
    h.input(h.play("player_action").varint(status).i64(0).u8(0).varint(++h.sequence).take());
}
// The state after a turn has to survive a save and a new start.
void reopen(Scene& h) {
    const auto state = h.engine->dump();
    const storage::Checkpoint c{std::string(h.bundle.id), std::string(portal_rules), 7, state, {}};
    const auto back = storage::decode_checkpoint(storage::encode_checkpoint(c));
    require(back.has_value(), back ? "" : "unreadable checkpoint: " + back.error());
    require(*back == c, "the checkpoint keeps the whole state");
    h.rewrite([&](WorldDump& world) { world = back->state; });
    require(h.engine->dump() == state, "the restored world is the saved one");
}
// Runs a command from a block, for those that a player's message leaves out.
void order(Scene& h, std::string_view text) {
    h.tick({place({12, 70, 12}, blocks::air())});
    h.program({12, 70, 12}, text);
}
std::size_t refused(const Scene& h) {
    return static_cast<std::size_t>(std::ranges::count(h.engine->events(), TraceKind::command_rejected, &TraceRecord::kind));
}

CIRCUIT_TEST("a player throws, shoots and drops beyond the build limits") {
    using enum EntityKind;
    struct Use { const char* item; EntityKind kind; int hold; };
    // Observed on both official servers at the heights above the floor.
    constexpr Use uses[]{
        {"snowball", snowball, 0}, {"egg", egg, 0}, {"ender_pearl", ender_pearl, 0}, {"experience_bottle", experience_bottle, 0},
        {"wind_charge", wind_charge, 0},
        {"bow", arrow, 25}, {"trident", trident, 15}, {"fishing_rod", fishing_bobber, 0}, {"dirt", item, -1}};
    for (auto version : releases) for (const double y : {318.6, top, high, -66.}) {
        Scene h(version);
        h.tick({SetPlayerSlot{player, 9, {items::arrow, 5}}});
        h.stand({3.5, y, 5.5}, -90, -20);
        for (const auto& c : uses) {
            const auto what = std::format("{} at {} on {}", c.item, y, version);
            order(h, std::format("item replace entity @p weapon.mainhand with {}", c.item));
            const auto before = h.bodies(c.kind).size();
            if (c.hold < 0) act(h, 4);
            else use(h);
            h.tick();
            auto turned_down = refused(h);
            for (int i = 0; i < c.hold; ++i) h.tick();
            if (c.hold > 0) {
                act(h, 5);
                h.tick();
                turned_down += refused(h);
            }
            require(!turned_down && h.bodies(c.kind).size() == before + 1, what);
            reopen(h);
        }
        order(h, "give @p dirt 3");
        require(!refused(h), "give");
        for (int i = 0; i < 5; ++i) h.tick();
    }
}

CIRCUIT_TEST("commands create and move bodies beyond the build limits") {
    using enum EntityKind;
    struct Made { const char* name; EntityKind kind; const char* data = ""; };
    constexpr auto still = " {NoAI:1b,NoGravity:1b,PersistenceRequired:1b}";
    constexpr Made made[]{{"pig", pig, still}, {"sheep", sheep, still}, {"zombie", zombie}, {"villager", villager}, {"blaze", blaze}, {"cod", cod},
                          {"horse", horse}, {"armor_stand", armor_stand}, {"minecart", minecart}, {"oak_boat", boat},
                          {"end_crystal", end_crystal}, {"arrow", arrow}, {"tnt", primed_tnt},
                          {"item", item, " {NoGravity:1b,Item:{id:\"minecraft:dirt\",count:1}}"}, {"enderman", enderman}, {"allay", allay}};
    for (auto version : releases) for (const double y : {top, high, 1000., -66.}) {
        Scene h(version);
        h.stand({3.5, y, 3.5});
        for (const auto& c : made) {
            const auto what = std::format("{} at {} on {}", c.name, y, version);
            h.run(std::format("summon {} 5.5 {} 5.5{}", c.name, y, c.data));
            require(!refused(h) && h.bodies(c.kind).size() == 1, what);
        }
        order(h, std::format("execute positioned 5.5 {} 5.5 run summon creeper", y));
        require(h.bodies(creeper).size() == 1, "a positioned summon");
        order(h, std::format("tp @e[type=creeper] 6.5 {} 5.5", y + 1));
        require(!refused(h) && std::abs(h.bodies(creeper).at(0).position.y - y - 1) < 1, "a moved creeper");
        for (int i = 0; i < 5; ++i) h.tick();
    }
}
CIRCUIT_TEST("a creature keeps its seat beyond the build limits") {
    using enum EntityKind;
    struct Pair { const char* hull_name; const char* rider_name; EntityKind hull, rider; double seat; };
    // Seats and heights as on both official servers.
    constexpr Pair pairs[]{{"oak_boat", "pig", boat, pig, .1875}, {"minecart", "pig", minecart, pig, .1875},
                           {"skeleton_horse", "skeleton", skeleton_horse, skeleton, .61875}};
    for (auto version : releases) for (const double y : {top, high, -66.}) for (const auto& c : pairs) {
        Scene h(version);
        const bool mount = c.hull == skeleton_horse;
        const auto what = std::format("{} on {} at {} on {}", c.rider_name, c.hull_name, y, version);
        h.run(std::format("summon {} 5.5 {} 5.5{}", c.hull_name, y,
                          mount ? " {NoGravity:1b,NoAI:1b,Tame:1b}" : c.hull == boat ? " {NoGravity:1b}" : ""));
        h.run(std::format("summon {} 5.5 {} 5.5 {{NoGravity:1b,NoAI:1b,PersistenceRequired:1b}}", c.rider_name, y));
        if (mount) h.rewrite([&](WorldDump& world) {
            auto& all = world.levels.at(0).entities;
            const auto horse = std::ranges::find(all, c.hull, &Entity::kind), archer = std::ranges::find(all, c.rider, &Entity::kind);
            horse->mob().edit_equipped().jockey = archer->id;
            archer->position = circuit::gameplay::detail::mounts::jockey_seat(*horse);
        });
        // The boat takes a creature within it by itself (boat_kinds).
        else if (c.hull != boat || !h.bodies(boat).at(0).vehicle_ride().read().seats[0].creature.value)
            order(h, std::format("ride @e[type={},limit=1] mount @e[type={},limit=1]", c.rider_name, c.hull_name));
        for (int i = 0; i < 40; ++i) {
            h.tick();
            if (i % 13 == 0) reopen(h);
        }
        const auto hull = h.bodies(c.hull), rider = h.bodies(c.rider);
        require(hull.size() == 1 && rider.size() == 1, "both are there: " + what);
        const auto seated = mount ? hull[0].jockey() : hull[0].vehicle_ride().read().seats[0].creature;
        // The cart falls with its passenger.
        require(seated == rider[0].id && (c.hull == minecart || std::abs(hull[0].position.y - y) < 1.e-9) &&
                std::abs(rider[0].position.y - hull[0].position.y - c.seat) < 1.e-3, std::format("{}: rider at {}", what, rider[0].position.y));
    }
}

CIRCUIT_TEST("mobs on the highest blocks shoot, cast and hatch above them") {
    using enum EntityKind;
    struct Scenario { const char* shooter; const char* prey; EntityKind shot; };
    // Each of these appears above 320 on both official servers.
    constexpr Scenario scenarios[]{
        {"skeleton 3.5 320 5.5", nullptr, arrow},
        {"snow_golem 3.5 320 5.5", "zombie 9.5 320 5.5 {NoAI:1b}", snowball}, {"blaze 3.5 320 5.5", nullptr, small_fireball},
        {"shulker 3.5 320 5.5", nullptr, shulker_bullet}, {"evoker 3.5 320 5.5", nullptr, evoker_fangs},
        {"evoker 3.5 320 5.5", nullptr, vex}, {"skeleton_horse 3.5 320 5.5 {SkeletonTrap:1b}", nullptr, skeleton}};
    std::string silent;
    for (auto version : releases) for (const auto& c : scenarios) {
        Scene h(version, 0);
        std::vector<CommandBody> field{SetDayTime{18000}};
        for (int x = 0; x < 16; ++x) for (int z = 0; z < 12; ++z) field.push_back(place({x, 319, z}, blocks::stone()));
        h.tick(std::move(field));
        h.stand({10.5, top, 5.5}, 90, 0);
        order(h, "effect give @p resistance infinite 5");
        order(h, "effect give @p regeneration infinite 5");
        h.run(std::string("summon ") + c.shooter);
        if (c.prey) h.run(std::string("summon ") + c.prey);
        const auto what = std::format("{} from {} on {}", entity_kind_name(c.shot), c.shooter, version);
        bool seen{};
        for (int i = 0; i < 400 && !seen; ++i) {
            h.tick();
            for (const auto& e : h.bodies(c.shot)) seen |= e.position.y >= top;
        }
        if (!seen) silent += "\n" + what;
        reopen(h);
        for (int i = 0; i < 5; ++i) h.tick();
        reopen(h);
    }
    require(silent.empty(), "nothing above the blocks:" + silent);
}

CIRCUIT_TEST("a dispenser under the highest blocks launches above them") {
    using enum EntityKind;
    struct Load { std::uint16_t item; EntityKind kind; };
    const std::vector<Load> loads{{items::snowball, snowball}, {items::arrow, arrow}, {items::wind_charge, wind_charge},
                                  {items::firework_rocket, firework_rocket}, {items::dirt, item}, {items::tnt, primed_tnt}};
    for (auto version : releases) for (const auto& c : loads) {
        Scene h(version);
        h.stand({3.5, high, 5.5});
        h.tick({place({5, 319, 5}, blocks::dispenser(Direction::up)), InsertItem{{5, 319, 5}, 0, {c.item, 1}}});
        h.tick({place({6, 319, 5}, blocks::redstone_block())});
        bool seen{};
        for (int i = 0; i < 8 && !seen; ++i) {
            h.tick();
            for (const auto& e : h.bodies(c.kind)) seen |= e.position.y >= top;
        }
        require(seen, std::format("{} on {}", entity_kind_name(c.kind), version));
        reopen(h);
        for (int i = 0; i < 5; ++i) h.tick();
    }
}
} // namespace
} // namespace circuit::test::scene
