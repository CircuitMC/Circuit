// SPDX-License-Identifier: AGPL-3.0-only
// World states that ordinary play reaches and that once ended a tick, a
// save or a restore with an exception.
#include "../oracle/oracle_engine.hpp"
#include "transit.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/creature_attributes.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <map>
#include <ranges>
#include <set>
#include <utility>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
namespace disk = circuit::storage;
constexpr PlayerKey player{17, 20};
constexpr Vec3 feet{56.5, 64., 8.5};
constexpr auto level = DimensionId::overworld;
constexpr std::array games{"java-1.21.4", "java-1.21.8"};

struct Field {
    const VersionBundle& bundle;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    std::vector<TraceRecord> trace; // of the last tick; a restart clears the engine's own

    explicit Field(std::string_view game) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{161, 83};
        seed.next_entity_id = 1;
        open(seed);
        step({ticket(11, {3, 0}, 1), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0},
              SetGameRule{"doMobLoot", 0}, SetGameRule{"mobGriefing", 0}, SetDifficulty{2}});
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
        require(strict->dump() == oracle->dump(), "same actors at restart");
    }
    WorldDump run(const std::vector<Command>& actions) {
        strict->advance(actions);
        oracle->advance(actions);
        auto state = strict->dump();
        const auto reference = oracle->dump();
        require(state == reference && digest(state) == digest(reference) && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence(), "both engines agree");
        trace.assign(strict->trace().begin(), strict->trace().end());
        return state;
    }
    WorldDump step(std::vector<CommandBody> input = {}) { return run(admit(std::move(input))); }
    // A server may save after any tick and must then open what it saved.
    void save(const WorldDump& state) {
        const disk::Checkpoint c{std::string(bundle.id), std::string(portal_rules), 41, state, {}};
        const auto back = disk::decode_checkpoint(disk::encode_checkpoint(c));
        require(back.has_value(), back ? "" : "unreadable checkpoint: " + back.error());
        require(*back == c, "the checkpoint keeps the whole state");
        open(back->state);
        require(strict->dump() == state, "the restored world is the saved one");
    }
    WorldDump saved_step(std::vector<CommandBody> input = {}) {
        auto state = step(std::move(input));
        save(state);
        return state;
    }
};

BlockState part(const Field& field, std::string_view name) {
    const auto block = registry::find_block(field.bundle.schema.content_release, name).value();
    return BlockState::registered(registry::block(block).default_state);
}

Entity& put(WorldDump& state, EntityKind kind, Vec3 position = feet) {
    auto& e = state.level(level).entities.emplace_back(kind);
    e.position = position;
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {21, e.id.value};
    e.seeded = true;
    e.own_random = LevelRandom(4411).state();
    return e;
}

Entity& creature(WorldDump& state, EntityKind kind, Vec3 position = feet) {
    auto& e = put(state, kind, position);
    e.mob().persistent = true;
    return e;
}

Entity& cow(WorldDump& state, Vec3 position, std::int32_t age, animal::CowOrigin origin = animal::CowOrigin::born) {
    auto& e = put(state, EntityKind::cow, position);
    e.animal().timers.age = age;
    e.animal().timers.no_ai = false;
    e.animal().no_gravity = false;
    e.animal().activity.origin = origin;
    return e;
}

const Entity* find(const WorldDump& state, EntityId id) { return entity_in(state, id); }

CIRCUIT_TEST("a creaking bound to its heart ignores a fall, a cactus, lava and lightning") {
    constexpr BlockPos root{60, 65, 12};
    for (auto game : games) for (const std::string_view hazard : {"fall", "cactus", "lava", "wall", "lightning"}) {
        Field f(game);
        const auto log = part(f, "pale_oak_log");
        std::vector<CommandBody> build{SetDayTime{18000}, place(root.relative(Direction::down), log),
                                       place(root.relative(Direction::up), log), place(root, part(f, "creaking_heart"))};
        for (int x = 54; x < 59; ++x) for (int z = 6; z < 11; ++z) build.push_back(place({x, 63, z}, blocks::stone()));
        auto state = f.step(std::move(build));
        auto& actor = creature(state, EntityKind::creaking, {hazard == "cactus" ? 56.68 : 56.5, hazard == "fall" ? 79. : 64., 8.5});
        std::get<CreakingData>(actor.mob().edit_equipped().profile.data).home = root;
        actor.mob().health = 1.f;
        const auto id = actor.id;
        for (auto& [pos, cell] : state.level(level).block_entities)
            if (pos == root) {
                auto& link = cell.heart.edit();
                link.high = actor.uuid.high;
                link.low = actor.uuid.low;
            }
        f.open(state);
        if (hazard == "cactus") f.step({place({57, 62, 8}, blocks::stone()), place({57, 63, 8}, part(f, "sand")), place({57, 64, 8}, part(f, "cactus"))});
        if (hazard == "lava") f.step({place({56, 64, 8}, part(f, "lava"))});
        if (hazard == "wall") f.step({place({56, 66, 8}, blocks::stone())});
        for (int i = 0; i < 30; ++i) {
            state = i == 2 && hazard == "lightning" ? f.saved_step({SummonEntity{"minecraft:lightning_bolt", feet, {}}}) :
                    i % 9 == 0 ? f.saved_step() : f.step();
            const auto* now = find(state, id);
            require(now && now->mob().health == 1.f && !now->mob().hurt_time && !now->mob().death_time,
                    std::format("{} leaves a bound creaking untouched", hazard));
        }
        require(hazard != "fall" || find(state, id)->position.y == 64., "the fall ends on the floor");
    }
}

CIRCUIT_TEST("a curled armadillo survives several contacts within one hurt window") {
    for (auto game : games) for (bool wall : {false, true}) {
        Field f(game);
        auto state = f.step({place({56, 63, 8}, blocks::stone()), place({57, 62, 8}, blocks::stone()), place({57, 63, 8}, part(f, "sand")),
                             place(wall ? BlockPos{56, 64, 8} : BlockPos{57, 64, 8}, wall ? blocks::stone() : part(f, "cactus"))});
        auto& actor = creature(state, EntityKind::armadillo, {wall ? 56.5 : 56.8, 64., 8.5});
        actor.mob().no_ai = true;
        actor.mob().health = 12.f;
        wildlife::as<wildlife::Armadillo>(actor.mob().edit_equipped().profile).state = 2;
        const auto id = actor.id;
        f.open(state);
        // A wall leaves it curled at 12 points. A cactus opens the shell, so
        // that the next contact is stronger than the absorbed one.
        std::vector<float> health{12.f};
        unsigned hits{};
        std::uint8_t window{};
        for (int i = 0; i < 24; ++i) {
            state = i < 4 ? f.saved_step() : f.step();
            const auto* now = find(state, id);
            require(now != nullptr, "alive");
            if (now->mob().health != health.back()) health.push_back(now->mob().health);
            hits += now->mob().hurt_time > window;
            window = now->mob().hurt_time;
            require(hits || now->mob().health == 12.f, "nothing before the first hit");
            if (hits == 1 && i == 0) require(now->mob().health == 12.f, "the shell absorbs one point");
        }
        require(hits >= 2, std::format("each window starts with a hit: {} in {}, at {}", hits, health.size(), find(state, id)->position.x));
        require(wall ? health.size() == 1 : health.size() > 1 && health[1] == 11.f, "the health seen on the official servers");
    }
}

CIRCUIT_TEST("a charging wither ignores a cactus, a wall and lightning") {
    for (auto game : games) for (const std::string_view hazard : {"cactus", "wall", "lightning"}) {
        Field f(game);
        auto state = f.step({place({56, 63, 8}, blocks::stone()), place({57, 62, 8}, blocks::stone()), place({57, 63, 8}, part(f, "sand"))});
        auto& boss = creature(state, EntityKind::wither, feet);
        boss.mob().health = 100.f;
        boss.mob().no_ai = true;
        std::get<WitherData>(boss.mob().edit_equipped().profile.data).invulnerable = 100;
        const auto id = boss.id;
        f.open(state);
        if (hazard == "cactus") f.step({place({57, 64, 8}, part(f, "cactus"))});
        if (hazard == "wall") f.step({place({56, 66, 8}, blocks::stone()), place({56, 67, 8}, blocks::stone())});
        for (int i = 0; i < 12; ++i) {
            state = i == 1 && hazard == "lightning" ? f.saved_step({SummonEntity{"minecraft:lightning_bolt", feet, {}}}) : f.saved_step();
            const auto* now = find(state, id);
            require(now && now->mob().health >= 100.f && !now->mob().hurt_time, "the charge protects it");
        }
    }
}

CIRCUIT_TEST("a creature set on fire late in a tick can be saved at once") {
    // The bolt is newer than the creature and so strikes after its turn.
    for (auto game : games)
        for (auto kind : {EntityKind::horse, EntityKind::wolf, EntityKind::armadillo, EntityKind::hoglin, EntityKind::panda,
                          EntityKind::camel, EntityKind::iron_golem, EntityKind::cat, EntityKind::spider, EntityKind::villager,
                          EntityKind::zombie, EntityKind::skeleton, EntityKind::cow}) {
            Field f(game);
            auto state = f.step({place({56, 63, 8}, blocks::stone())});
            const auto id = kind == EntityKind::cow ? cow(state, feet, 6000, animal::CowOrigin::walking_born).id : put(state, kind).id;
            f.open(state);
            f.saved_step();
            state = f.saved_step({SummonEntity{"minecraft:lightning_bolt", feet, {}}});
            require(!of_kind(f.trace, TraceKind::entity_spawned).empty(), "a strike");
            for (int i = 0; i < 4; ++i) state = f.saved_step();
            require(find(state, id) || kind == EntityKind::villager, std::format("{} survives one strike", entity_kind_name(kind)));
        }
}

CIRCUIT_TEST("short Overworld conversions keep the two recorded tags across a restart") {
    // commands/life starts each clock close to conversion and looks again after 20 ticks.
    constexpr std::array changes{
        std::pair{EntityKind::hoglin, EntityKind::zoglin},
        std::pair{EntityKind::piglin, EntityKind::zombified_piglin},
        std::pair{EntityKind::zombie_villager, EntityKind::villager}
    };
    for (auto game : games) for (auto [from, to] : changes) {
        Field f(game);
        auto state = f.step({SetDayTime{18000}, place({56, 63, 8}, blocks::stone())});
        const auto tags = EntityTags::make({"t1", "t2"}).value();
        auto& actor = put(state, from);
        require(actor.set_tags(tags), game);
        if (from == EntityKind::zombie_villager) actor.edit_resident().curing = 5;
        else std::get<NetherData>(actor.mob().edit_equipped().profile.data).overworld = 295;
        f.open(state);
        for (int tick = 1; tick <= 20; ++tick) {
            state = f.step();
            if (tick == 2) f.save(state);
        }
        const auto& bodies = state.overworld().entities;
        require(std::ranges::count(bodies, to, &Entity::kind) == 1 &&
                std::ranges::find(bodies, to, &Entity::kind)->tags() == tags, entity_kind_name(from));
        f.save(state);
    }
}

CIRCUIT_TEST("a witch keeps both tags of the villager struck by lightning") {
    // Repeat the villager exchange in commands/life across cold restarts.
    for (auto game : games) {
        Field f(game);
        auto state = f.step({place({56, 63, 8}, blocks::stone())});
        const auto tags = EntityTags::make({"t1", "t2"}).value();
        put(state, EntityKind::villager).mob().tags = tags;
        f.open(state);
        f.saved_step({SummonEntity{"minecraft:lightning_bolt", feet, {}}});
        require(of_kind(f.trace, TraceKind::resident_conversion).empty(), "no cure or infection");
        for (int tick = 0; tick < 10; ++tick) {
            state = f.saved_step();
            require(of_kind(f.trace, TraceKind::resident_conversion).empty(), "no cure or infection");
        }
        const auto& bodies = state.overworld().entities;
        require(std::ranges::count(bodies, EntityKind::witch, &Entity::kind) == 1 &&
                std::ranges::none_of(bodies, [](const Entity& e) { return e.kind == EntityKind::villager; }), game);
        require(std::ranges::find(bodies, EntityKind::witch, &Entity::kind)->tags() == tags, game);
    }
}

CIRCUIT_TEST("a burning arrow wounds and lights a horse") {
    for (auto game : games) {
        Field f(game);
        auto state = f.step({place({56, 63, 8}, blocks::stone())});
        const auto id = put(state, EntityKind::horse).id;
        const auto whole = find(state, id)->mob().health;
        f.open(state);
        state = f.saved_step();
        auto& arrow = put(state, EntityKind::arrow, {54.5, 65., 8.5});
        arrow.velocity = {2., 0., 0.};
        arrow.arrow().fire = 100;
        PlayerArrow shot;
        shot.has_origin = shot.ownerless = shot.launched = shot.recorded_air = true;
        arrow.arrow().shot = shot;
        f.open(state);
        for (int i = 0; i < 3; ++i) state = f.saved_step();
        require(find(state, id)->mob().health < whole && find(state, id)->mob().activity.arrow_fire > 80, "wounded and alight");
    }
}

CIRCUIT_TEST("slimes and magma cubes split wherever they finish dying") {
    for (auto game : games) for (auto kind : {EntityKind::slime, EntityKind::magma_cube})
        for (const double height : {319., 320., 400., -80.}) {
            Field f(game);
            auto state = f.step();
            auto& parent = creature(state, kind, {56.5, height, 8.5});
            parent.mob().no_ai = parent.mob().no_gravity = true;
            parent.mob().slime.size = 2;
            parent.mob().health = 0.f;
            parent.mob().death_time = 19;
            const auto id = parent.id;
            f.open(state);
            state = f.saved_step();
            const auto& all = state.level(level).entities;
            require(!find(state, id) && all.size() >= 2 && all.size() <= 4, "two to four children replace the parent");
            for (const auto& child : all)
                require(child.kind == kind && child.mob().slime.size == 1 && child.position.y == height + .5 &&
                        std::abs(child.position.x - 56.5) < .6 && std::abs(child.position.z - 8.5) < .6,
                        "half a block above the parent, as on the official servers");
            for (int i = 0; i < 3; ++i) f.saved_step();
        }
}

CIRCUIT_TEST("a calf and a grown animal fly over the build limit and come back") {
    for (auto game : games) for (bool grown : {false, true}) {
        Field f(game);
        auto state = f.step();
        auto& actor = cow(state, {56.5, 319.5, 8.5}, grown ? 6000 : -24000,
                          grown ? animal::CowOrigin::walking_born : animal::CowOrigin::born);
        actor.velocity.y = 1.;
        const auto id = actor.id;
        f.open(state);
        double top{};
        for (int i = 0; i < 60; ++i) {
            state = i < 30 ? f.saved_step() : f.step();
            const auto* now = find(state, id);
            require(now != nullptr, "still in the world");
            top = std::max(top, now->position.y);
        }
        require(top > 324. && find(state, id)->position.y < 300., "a full arc through the ceiling");
    }
}

CIRCUIT_TEST("an animal in full flight stops at the edge of the loaded columns") {
    for (auto game : games) {
        Field f(game);
        auto state = f.step();
        auto& calf = cow(state, {56.5, 100., 8.5}, -24000);
        calf.velocity = {60., .5, 0.};
        const auto id = calf.id;
        f.open(state);
        for (int i = 0; i < 4; ++i) {
            state = f.saved_step();
            const auto* now = find(state, id);
            require(now && now->position.x > 56.5 && now->position.x < 112. && !now->velocity.x, "no turn in an unknown column");
        }
    }
}

CIRCUIT_TEST("a blast leaves an area effect cloud where it is and in a state that can be saved") {
    for (auto game : games) for (double distance : {1., 3.}) {
        Field f(game);
        std::vector<CommandBody> floor;
        for (int x = 53; x < 62; ++x) for (int z = 6; z < 11; ++z) floor.push_back(place({x, 63, z}, part(f, "obsidian")));
        auto state = f.step(std::move(floor));
        auto& cloud = put(state, EntityKind::area_effect_cloud);
        cloud.area_cloud().effects = {{0, {{1, 600}}}};
        cloud.tick_count = cloud.area_cloud().age = 9;
        const auto id = cloud.id;
        f.open(state);
        state = f.step({SummonEntity{"minecraft:tnt", {56.5 + distance, 64., 8.5}, {}, 2}});
        for (int i = 0; i < 5; ++i) {
            state = f.saved_step();
            const auto* now = find(state, id);
            require(now && now->position == feet && now->velocity == Vec3{}, "clouds have no motion");
        }
    }
}

CIRCUIT_TEST("a piston does not move an area effect cloud") {
    for (auto game : games) for (const std::string_view load : {"stone", "slime_block", "honey_block"}) {
        Field f(game);
        std::vector<CommandBody> floor;
        for (int x = 52; x < 62; ++x) for (int z = 6; z < 11; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
        floor.push_back(place({54, 64, 8}, blocks::piston(Direction::east)));
        floor.push_back(place({55, 64, 8}, part(f, load)));
        auto state = f.step(std::move(floor));
        const auto id = put(state, EntityKind::area_effect_cloud, {56.3, 64., 8.5}).id;
        auto& cloud = state.level(level).entities.back();
        cloud.area_cloud().effects = {{0, {{1, 600}}}};
        cloud.tick_count = cloud.area_cloud().age = 9;
        f.open(state);
        f.saved_step({place({54, 64, 7}, blocks::redstone_block())});
        for (int i = 0; i < 5; ++i) {
            state = f.saved_step();
            const auto* now = find(state, id);
            require(now && now->position == Vec3{56.3, 64., 8.5} && now->velocity == Vec3{}, "clouds ignore pistons");
        }
        require(state_at(state, {55, 64, 8}).is(BlockType::piston_head),
                std::format("the piston has pushed its {}: {} {}", load, int(state_at(state, {55, 64, 8}).type()), int(state_at(state, {56, 64, 8}).type())));
    }
}

// Observed on both releases with NoAI, NoGravity, both and neither: animals
// stay where a command puts them, unhurt down to 64 blocks below the floor.
// Farther down the void takes 4 points at once and then every ten ticks.
CIRCUIT_TEST("animals teleported out of the build limits leave a world that runs and reopens") {
    using animal::BreedOrigin;
    for (auto game : games)
        for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::chicken})
            for (auto origin : {BreedOrigin::stationary, BreedOrigin::born, BreedOrigin::walking_flock})
                for (const bool floating : {false, true}) for (const double y : {330., 4000., -70., -100., -200.}) {
        const bool fixed = origin == BreedOrigin::stationary;
        fault_subject(std::format("a {}{} of origin {} at {} on {}", floating ? "floating " : "", entity_kind_name(kind),
                                  int(origin), y, game));
        Field f(game);
        auto state = f.step({place({56, 63, 8}, blocks::stone())});
        const auto id = put(state, kind).id;
        auto& e = state.level(level).entities.back();
        auto& body = e.animal();
        body.timers.no_ai = fixed;
        body.no_gravity = floating;
        if (kind == EntityKind::chicken) body.timers.egg_lay_time = 6400;
        if (origin == BreedOrigin::born) body.timers.age = -800;
        body.activity.origin = origin == BreedOrigin::walking_flock && kind == EntityKind::cow ? BreedOrigin::mobile : origin;
        require(e.set_animal_traits({.mobile = !fixed, .held_motion = fixed && !floating, .floating = !fixed && floating}), "a loaded body");
        const auto full = e.animal_health();
        const BoundActor cow{id, e.uuid.high, e.uuid.low, level};
        f.open(state);
        StoredPlacement go{{56, 64, 8}, {56, 64, 8}, 0, false, {}, {}};
        go.return_only = true;
        go.operation = MoveActors{Vec3{56.5, y, 8.5}, {cow}};
        try {
            state = f.step({go});
            const auto* moved = find(state, id);
            if (!moved || std::abs(moved->position.y - y) > 1.) note_fault("the command did not move it", "");
            state = f.step();
            const auto* now = find(state, id);
            if (!now || now->animal_health() != (y < -128 ? full - 4 : full)) note_fault("another health", "");
            for (int i = 0; i < 40; ++i) state = f.step();
        } catch (const std::exception& error) { note_fault(error.what(), "in a tick"); }
    }
}

// Observed on both releases: a frame, painting or knot goes to the block that
// holds the point and faces as before. Exhibits go to the point itself. All
// of them count as standing on the ground from then on.
CIRCUIT_TEST("the move command takes frames, paintings and exhibits along") {
    for (auto game : games)
        for (auto kind : {EntityKind::item_frame, EntityKind::glow_item_frame, EntityKind::painting, EntityKind::interaction,
                          EntityKind::marker, EntityKind::item_display, EntityKind::block_display, EntityKind::text_display})
            for (const Vec3 goal : {Vec3{54.3, 66.3, 8.6}, Vec3{56.5, 400., 8.5}, Vec3{56.5, -100., 8.5}}) {
        Field f(game);
        auto state = f.step({place({56, 64, 7}, blocks::stone())});
        auto& e = put(state, kind);
        const auto id = e.id;
        if (e.hanging()) {
            e.wall().object.cell = {56, 64, 8};
            e.wall().object.face = Direction::south;
            e.position = e.wall().object.center(kind == EntityKind::painting);
        }
        const auto from = e.position;
        const bool hangs = e.hanging();
        const BoundActor who{id, e.uuid.high, e.uuid.low, level};
        f.open(state);
        StoredPlacement go{{56, 64, 8}, {56, 64, 8}, 0, false, {}, {}};
        go.return_only = true;
        go.operation = MoveActors{goal, {who}};
        state = f.saved_step({go});
        const auto* now = find(state, id);
        const auto to = block_of(goal);
        require(now && now->on_ground, std::format("a {} stays", entity_kind_name(kind)));
        require(now->position == (hangs ? Vec3{from.x + (to.x - 56), from.y + (to.y - 64), from.z} : goal),
                std::format("a {} at {} {} {}", entity_kind_name(kind), now->position.x, now->position.y, now->position.z));
        for (int i = 0; i < 110; ++i) state = f.step();
        require((find(state, id) == nullptr) == hangs, std::format("without a wall a {} falls", entity_kind_name(kind)));
    }
}

// The middle of a painting two blocks wide lies on the edge of its block, and
// may so belong to the next column, which need not be loaded. No official
// record covers that. Here the command is refused.
CIRCUIT_TEST("a wide painting does not move into a column that is not loaded") {
    for (auto game : games) {
        Field f(game);
        auto state = f.step({place({56, 64, 7}, blocks::stone())});
        auto& e = put(state, EntityKind::painting);
        const auto id = e.id;
        auto& object = e.wall().object;
        object.cell = {56, 64, 8};
        object.face = Direction::south;
        while (circuit::contracts::paintings[object.variant].width % 2) ++object.variant;
        e.position = object.center(true);
        const auto from = e.position;
        const BoundActor who{id, e.uuid.high, e.uuid.low, level};
        std::int32_t last = 3;
        const auto loaded = [&](std::int32_t x) {
            return std::ranges::any_of(state.overworld().chunks, [&](const auto& c) { return c.pos == ChunkPos{x, 0}; });
        };
        while (loaded(last + 1)) ++last;
        const double edge = last * 16 + 15.5;
        f.open(state);
        StoredPlacement go{{56, 64, 8}, {56, 64, 8}, 0, false, {}, {}};
        go.return_only = true;
        go.operation = MoveActors{Vec3{edge, 66, 8.5}, {who}};
        state = f.saved_step({go});
        require(find(state, id) && find(state, id)->position == from, "it stays where it hung");
        go.operation = MoveActors{Vec3{edge - 1, 66, 8.5}, {who}};
        state = f.saved_step({go});
        require(find(state, id) && find(state, id)->position.x == edge - .5, "one block before it fits");
        for (int i = 0; i < 12; ++i) {
            go.operation = SpreadPlayers{static_cast<float>(edge), 8.5f, 0.f, 1.f, {}, false, {who}};
            state = f.saved_step({go});
            require(find(state, id) != nullptr, "spreading keeps it in the loaded part");
        }
    }
}

// An official world may hold a drop chance of -0. The two families of gear
// record disagree about it.
CIRCUIT_TEST("a piglin with a drop chance of minus zero can turn into a zombified piglin") {
    for (auto game : games) {
        Field f(game);
        auto state = f.step({place({56, 63, 8}, blocks::stone())});
        auto& m = put(state, EntityKind::piglin).mob();
        m.persistent = true;
        auto& profile = m.edit_equipped().profile;
        profile.gear[0] = {items::golden_sword, 1};
        profile.drop[0] = -0.f;
        std::get<NetherData>(profile.data).overworld = 299;
        f.open(state);
        for (int i = 0; i < 3; ++i) state = f.saved_step();
        const auto& all = state.level(level).entities;
        require(std::ranges::contains(all, EntityKind::zombified_piglin, &Entity::kind) &&
                !std::ranges::contains(all, EntityKind::piglin, &Entity::kind), "it has turned");
    }
}

// Without game data nobody knows the effect on the tipped arrow of a stray
// or a bogged. The arrow is left out; the death itself still has to work.
CIRCUIT_TEST("archers that a player wounded die in lava without game data") {
    for (auto game : games) for (auto kind : {EntityKind::stray, EntityKind::bogged}) {
        Field f(game);
        std::vector<CommandBody> floor{SetGameRule{"doMobLoot", 1}};
        for (int x = 52; x < 62; ++x) for (int z = 6; z < 11; ++z) {
            floor.push_back(place({x, 63, z}, blocks::stone()));
            floor.push_back(place({x, 64, z}, part(f, "lava")));
        }
        auto state = f.step(std::move(floor));
        for (int x = 53; x < 61; ++x) for (int z = 7; z < 10; ++z) {
            put(state, kind, {x + .5, 64., z + .5});
            auto& body = state.level(level).entities.back().undead();
            body.no_ai = true;
            body.health = 1;
            body.player_credit = 100;
        }
        f.open(state);
        bool credited = false;
        for (int i = 0; i < 3; ++i) {
            state = f.saved_step();
            credited |= std::ranges::contains(state.level(level).entities, EntityKind::experience_orb, &Entity::kind);
        }
        require(std::ranges::none_of(state.level(level).entities, [&](const Entity& e) {
            return e.kind == kind && e.undead().health > 0;
        }), "all of them died");
        require(credited, "and a player was given the credit");
    }
}

CIRCUIT_TEST("a saved raider keeps the pause between its shots") {
    for (auto game : games) for (auto kind : {EntityKind::pillager, EntityKind::illusioner}) {
        Field f(game);
        auto state = f.step({place({56, 63, 8}, blocks::stone())});
        const auto id = put(state, kind, {56.5, 64., 8.5}).id;
        auto& m = state.level(level).entities.back().mob();
        m.no_ai = true;
        m.edit_equipped().shot_delay = 17;
        f.open(state);
        state = f.saved_step();
        const auto* now = find(state, id);
        require(now && now->hostile_mob().health > 0, "the raider is there");
    }
}

// Observed on both releases with stone and slime, and with TNT two blocks
// away: neither position changes.
CIRCUIT_TEST("pistons leave lightning and ominous item spawners in place, and blasts lightning and wind charges") {
    for (auto game : games) for (const std::string_view load : {"stone", "slime_block"}) for (const bool bolt : {true, false}) {
        Field f(game);
        std::vector<CommandBody> floor;
        for (int x = 52; x < 62; ++x) for (int z = 6; z < 11; ++z) floor.push_back(place({x, 63, z}, part(f, "obsidian")));
        floor.push_back(place({54, 64, 8}, blocks::piston(Direction::east)));
        floor.push_back(place({55, 64, 8}, part(f, load)));
        f.step(std::move(floor));
        constexpr Vec3 at{56.3, 64., 8.5};
        SummonEntity body{bolt ? "minecraft:lightning_bolt" : "minecraft:ominous_item_spawner", at, {}};
        if (!bolt) {
            auto& egg = body.ominous_item.emplace();
            egg.item = {items::stone, 1};
            egg.after = 200;
        }
        f.step({place({54, 64, 7}, blocks::redstone_block()), std::move(body)});
        for (int i = 0; i < 4; ++i) {
            const auto state = f.saved_step();
            for (const auto& e : state.level(level).entities)
                if (e.kind == EntityKind::lightning_bolt || e.kind == EntityKind::ominous_item_spawner)
                    require(e.position == at && e.velocity == Vec3{}, "pistons move neither");
        }
    }
    for (auto game : games) for (const std::string_view type : {"minecraft:lightning_bolt", "minecraft:wind_charge"})
        for (const bool wind : {false, true}) {
        Field f(game);
        std::vector<CommandBody> floor;
        for (int x = 52; x < 62; ++x) for (int z = 6; z < 11; ++z) floor.push_back(place({x, 63, z}, part(f, "obsidian")));
        f.step(std::move(floor));
        constexpr Vec3 at{56.5, 64., 8.5};
        SummonEntity body{std::string(type), at, {}};
        if (type.ends_with("charge")) body.projectile.emplace().directional.emplace().acceleration = 0.;
        SummonEntity blast{"minecraft:tnt", {58.5, 64., 8.5}, {}, 2};
        if (wind) {
            blast = {"minecraft:wind_charge", {58.5, 64.2, 8.5}, {0., -.5, 0.}};
            blast.projectile.emplace().directional.emplace().acceleration = 0.;
        }
        f.step({std::move(body), std::move(blast)});
        for (int i = 0; i < 4; ++i) {
            const auto state = f.saved_step();
            for (const auto& e : state.level(level).entities)
                if (entity_kind_name(e.kind) == type && e.position == at)
                    require(e.velocity == Vec3{}, std::string(type) + " takes no push");
        }
    }
}

CIRCUIT_TEST("many blasts in one tick keep a speed that a saved world accepts") {
    for (auto game : games) {
        Field f(game);
        std::vector<CommandBody> shot{place({56, 63, 8}, part(f, "obsidian"))};
        shot.push_back(SummonEntity{"minecraft:tnt", {56.5, 69., 8.5}, {}, 60});
        for (int i = 0; i < 140; ++i) shot.push_back(SummonEntity{"minecraft:tnt", {56.5, 68., 8.5}, {}, 2});
        auto state = f.step(std::move(shot));
        double fastest{};
        for (int i = 0; i < 5; ++i) {
            state = f.saved_step();
            for (const auto& e : state.level(level).entities) fastest = std::max(fastest, std::abs(e.velocity.y));
        }
        require(fastest > 60. && fastest <= max_entity_speed, std::format("the launch reaches the documented limit, not {}", fastest));
    }
}

// The passenger is newer than its vehicle and so acts after it.
CIRCUIT_TEST("a passenger that dies on its own turn stays seated until it is removed") {
    for (auto game : games) for (auto hull : {EntityKind::boat, EntityKind::minecart})
        for (auto kind : {EntityKind::cow, EntityKind::villager, EntityKind::zombie, EntityKind::skeleton,
                          EntityKind::pillager, EntityKind::endermite}) {
            Field f(game);
            std::vector<CommandBody> floor;
            for (int x = 54; x < 59; ++x) for (int z = 6; z < 11; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
            auto state = f.step(std::move(floor));
            const auto carrier = put(state, hull).id;
            auto& rider = kind == EntityKind::cow ? cow(state, feet, -24000) : put(state, kind);
            const auto id = rider.id;
            if (kind == EntityKind::cow) {
                rider.animal().injury = {9, 0, 0, true};
                rider.animal().timers.arrow_fire = 41;
            } else if (kind == EntityKind::endermite) {
                rider.endermite().health = 1.f;
                rider.endermite().activity.arrow_fire = 41;
            } else if (rider.undead_family()) {
                rider.undead().health = 1.f;
                rider.undead().activity.arrow_fire = 41;
            } else {
                rider.hostile_mob().health = 1.f;
                rider.hostile_mob().activity.arrow_fire = 41;
            }
            auto& seated = *std::ranges::find(state.level(level).entities, carrier, &Entity::id);
            seated.vehicle_ride().edit().seats[0].creature = id;
            for (auto& e : state.level(level).entities)
                if (e.id == id) e.position.y += hull == EntityKind::boat ? .1875 : 0.;
            f.open(state);
            const auto dying = [&](const Entity& e) {
                return kind == EntityKind::cow ? e.animal().injury.dead(e.kind) : kind == EntityKind::endermite ? !e.endermite().health :
                       e.undead_family() ? !e.undead().health : !e.hostile_mob().health;
            };
            unsigned down{};
            for (int i = 0; i < 80; ++i) {
                state = f.step();
                const auto* body = find(state, id);
                if (!body) break;
                if (!dying(*body)) continue;
                if (down < 3 || down > 17) f.save(state);
                ++down;
                require(find(state, carrier)->vehicle_ride().read().seats[0].creature == id, "still aboard while it falls over");
            }
            f.save(state);
            require(down >= 18 && !find(state, id) && !find(state, carrier)->vehicle_ride().read().seats[0].occupied(),
                    std::format("{} in {}: an empty seat after the removal, {} dying ticks",
                                entity_kind_name(kind), entity_kind_name(hull), down));
        }
}

CIRCUIT_TEST("a seated enderman lets arrows pass and burns without teleporting") {
    for (auto game : games) for (bool burning : {false, true}) {
        Field f(game);
        std::vector<CommandBody> floor;
        for (int x = 32; x < 80; ++x) for (int z = -16; z < 32; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
        auto state = f.step(std::move(floor));
        const auto carrier = put(state, EntityKind::boat).id;
        auto& rider = creature(state, EntityKind::enderman, {feet.x, feet.y + .1875, feet.z});
        if (burning) rider.mob().activity.arrow_fire = 90;
        const auto id = rider.id;
        if (!burning) {
            auto& arrow = put(state, EntityKind::arrow, {53.5, 65.5, 8.5});
            arrow.velocity = {2., 0., 0.};
            PlayerArrow shot;
            shot.has_origin = shot.ownerless = shot.launched = shot.recorded_air = true;
            arrow.arrow().shot = shot;
        }
        std::ranges::find(state.level(level).entities, carrier, &Entity::id)->vehicle_ride().edit().seats[0].creature = id;
        f.open(state);
        const auto check = [&] {
            require(of_kind(f.trace, TraceKind::enderman_teleport).empty() &&
                    find(state, carrier)->vehicle_ride().read().seats[0].creature == id &&
                    find(state, id)->position.x == feet.x && find(state, id)->position.z == feet.z, "it keeps its seat");
        };
        if (burning) {
            for (int i = 0; i < 90; ++i) {
                state = i % 9 ? f.step() : f.saved_step();
                check();
            }
            require(find(state, id)->mob().health < 40.f, "the fire hurts it");
            continue;
        }
        // The flight that both official servers showed, 48 blocks to the east.
        const std::array path = f.bundle.protocol == 772
            ? std::array{55.5, 56.199999988079071, 58.160200025844574, 60.100798081926346}
            : std::array{55.5, 55.899999976158142, 57.860200013923645, 59.800798070005417};
        state = f.saved_step();
        for (const double x : path) {
            const auto arrow = std::ranges::find(state.level(level).entities, EntityKind::arrow, &Entity::kind);
            require(arrow != state.level(level).entities.end(), "the arrow flies on");
            require(std::abs(arrow->position.x - x) < 1e-9, std::format("arrow at {}, not {}", arrow->position.x, x));
            require(find(state, id)->mob().health == 40.f, "the arrow does no harm");
            check();
            state = f.saved_step();
        }
    }
}

CIRCUIT_TEST("a cow stays in its boat when a player hits it") {
    for (auto game : games) for (bool grown : {false, true}) {
        Field f(game);
        std::vector<CommandBody> floor;
        for (int x = 50; x < 63; ++x) for (int z = 4; z < 13; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
        floor.push_back(PlayerPresence{player, {58.5, 64., 8.5}});
        floor.push_back(PlayerMode{player, 0});
        auto state = f.step(std::move(floor));
        const auto carrier = put(state, EntityKind::boat).id;
        const auto id = cow(state, {feet.x, feet.y + .1875, feet.z}, grown ? 6000 : -24000,
                            grown ? animal::CowOrigin::walking_born : animal::CowOrigin::born).id;
        std::ranges::find(state.level(level).entities, carrier, &Entity::id)->vehicle_ride().edit().seats[0].creature = id;
        f.open(state);
        state = f.saved_step({PlayerAttackAnimal{player, id, 40, true}});
        require(find(state, id)->animal().injury.damage, "hurt");
        for (int i = 0; i < 12; ++i) {
            state = f.saved_step();
            require(find(state, carrier)->vehicle_ride().read().seats[0].creature == id &&
                    find(state, id)->position.x == find(state, carrier)->position.x, "the seat holds the animal");
        }
    }
}

CIRCUIT_TEST("a piston moves a boat together with its passengers") {
    for (auto game : games) for (bool rider : {false, true}) {
        Field f(game);
        std::vector<CommandBody> floor;
        for (int x = 52; x < 63; ++x) for (int z = 4; z < 13; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
        floor.push_back(place({54, 64, 8}, blocks::piston(Direction::east)));
        floor.push_back(PlayerPresence{player, {56.5, 64., 10.5}});
        floor.push_back(PlayerMode{player, 0});
        auto state = f.step(std::move(floor));
        const auto carrier = put(state, EntityKind::boat, {55.9, 64., 8.5}).id;
        if (!rider) {
            const auto id = put(state, EntityKind::zombie, {55.9, 64.1875, 8.5}).id;
            std::ranges::find(state.level(level).entities, carrier, &Entity::id)->vehicle_ride().edit().seats[0].creature = id;
        }
        f.open(state);
        state = f.saved_step(rider ? std::vector<CommandBody>{PlayerBoat{player, carrier, PlayerBoat::Action::board}} : std::vector<CommandBody>{});
        require(find(state, carrier)->vehicle_ride().read().seats[0].occupied(), "aboard");
        const auto start = find(state, carrier)->position.x;
        f.saved_step({place({54, 64, 7}, blocks::redstone_block())});
        for (int i = 0; i < 6; ++i) state = f.saved_step();
        require(find(state, carrier)->position.x > start + .2 && find(state, carrier)->vehicle_ride().read().seats[0].occupied(),
                "pushed with the passenger aboard");
    }
}

struct Ferry {
    Field f;
    EntityId hull;
    Vec3 berth;

    explicit Ferry(std::string_view game, rt::BlockInterpreter program = {}) : f(game) {
        f.options.block_interpreter = std::move(program);
        std::vector<CommandBody> floor;
        for (int x = 52; x < 63; ++x) for (int z = 4; z < 13; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
        floor.push_back(PlayerPresence{player, {56.5, 64., 10.5}});
        floor.push_back(PlayerMode{player, 1});
        auto state = f.step(std::move(floor));
        hull = put(state, EntityKind::boat).id;
        f.open(state);
        f.step({PlayerBoat{player, hull, PlayerBoat::Action::board}});
        state = f.step();
        berth = find(state, hull)->position;
        require(state.players.front().avatar->vehicle == hull, "aboard");
    }
    WorldDump leave(std::vector<CommandBody> more = {}) {
        more.insert(more.begin(), PlayerPresence{player, f.strict->player(player)->avatar->position, false, false});
        const auto state = f.step(std::move(more));
        require(!state.players.front().saved_boat.empty() && state.level(level).entities.empty(), "the boat leaves with its only player");
        return state;
    }
    void check(const WorldDump& state, DimensionId where) {
        const auto& avatar = *state.players.front().avatar;
        require(avatar.dimension == where && !avatar.vehicle.value, "the player went on without the boat");
        const auto& there = state.level(level).entities;
        require(there.size() == 1 && there.front().kind == EntityKind::boat && there.front().position == berth &&
                !there.front().vehicle_ride().read().seats[0].occupied(), "the empty boat is where it was saved");
        for (const auto& l : state.levels) require(l.dimension == level || l.entities.empty(), "and nowhere else");
    }
};

CIRCUIT_TEST("a boat returns to the level it was saved in when the same batch takes its player away") {
    for (auto game : games) for (auto where : {DimensionId::the_nether, DimensionId::the_end, DimensionId::overworld}) {
        Ferry ferry(game);
        ferry.leave();
        ferry.f.step();
        const PlayerTransport away{player, PlayerTransport::Mode::teleport, {100.5, 80., 0.5}};
        const auto state = ferry.f.run(ferry.f.admit({PlayerResume{player}, away}, [&](std::size_t i) { return i ? where : level; }));
        ferry.f.save(state);
        ferry.check(state, where);
        ferry.f.saved_step();
    }
}

// Runs without a restart in between: a restored engine builds its indices anew.
CIRCUIT_TEST("a boat that came back with its player carries items, unloads and loads again") {
    for (auto game : games) for (bool herd : {false, true}) {
        Ferry ferry(game);
        auto& f = ferry.f;
        if (herd) {
            auto state = f.strict->dump();
            const auto id = cow(state, {ferry.berth.x, ferry.berth.y + .1875, ferry.berth.z}, 6000).id;
            std::ranges::find(state.level(level).entities, ferry.hull, &Entity::id)->vehicle_ride().edit().seats[1].creature = id;
            f.open(state);
            f.step();
        }
        ferry.leave();
        f.step();
        auto state = f.step({PlayerResume{player}});
        const auto boat = [&]() -> const Entity& {
            const auto it = std::ranges::find(state.level(level).entities, EntityKind::boat, &Entity::kind);
            require(it != state.level(level).entities.end(), "the boat is there");
            return *it;
        };
        require(state.players.front().avatar->vehicle == boat().id, "the player sits in it again");
        state = f.step({PlayerBoat{player, boat().id, PlayerBoat::Action::leave},
                        SpawnItem{{ferry.berth.x, 66., ferry.berth.z}, {}, {items::stone, 1}, 40}});
        for (int i = 0; i < 30; ++i) state = f.step();
        const auto item = std::ranges::find(state.level(level).entities, EntityKind::item, &Entity::kind);
        require(item != state.level(level).entities.end() && item->position.y > 64.4, "the item lies on the boat");
        const auto before = boat().id;
        const auto who = boat().uuid;
        f.step({RemoveTicket{11}, PlayerTransport{player, PlayerTransport::Mode::teleport, {1000.5, 80., 0.5}}});
        for (int i = 0; i < 3; ++i) f.step();
        state = f.step({ticket(11, {3, 0}, 1)});
        for (int i = 0; i < 3; ++i) state = f.step();
        require(boat().id != before && boat().uuid == who, "the same boat under a new number");
        f.saved_step();
    }
}

CIRCUIT_TEST("a command block that teleports a returning player leaves an empty boat") {
    for (auto game : games) for (auto where : {DimensionId::the_nether, DimensionId::overworld}) {
        Ferry ferry(game, [where](rt::BlockSource& source, const CommandMemory&) {
            const auto done = source.apply({0, PlayerTransport{player, PlayerTransport::Mode::teleport, {100.5, 80., 0.5}}, where});
            return command_cell::Reply{done.value, {}};
        });
        auto& f = ferry.f;
        f.open(f.strict->dump());
        const BlockPos cell{152, 64, 12};
        const EditCommandBlock edit{player, cell, CommandBlockMode::automatic, "tp @a 100 80 0", true, false, true};
        SetBlock put_cell{cell, part(f, "repeating_command_block").raw(), std::nullopt};
        put_cell.command_placement = true;
        ferry.leave();
        // The boat's own column holds still, so that nothing tidies its seats.
        f.step({SetCommandBlocks{true}, RemoveTicket{11}, ticket(12, {9, 0}, 1)});
        f.step({put_cell});
        const auto state = f.run(f.admit({PlayerResume{player}, edit}, [&](std::size_t) { return level; }));
        f.save(state);
        ferry.check(state, where);
    }
}

// Players' calls that run line by line wait for the inputs of their tick.
CIRCUIT_TEST("a running command starts after the tick's inputs, for a present player, up to the limit") {
    for (auto game : games) {
        std::vector<std::string> ran;
        Ferry ferry(game, [&ran](rt::BlockSource& source, const CommandMemory& memory) {
            require(source.player == player && !source.server, "the player is the source");
            ran.push_back(memory.command);
            const auto done = source.apply({0, SetDayTime{source.day_time + 1}, source.world.dimension()});
            return command_cell::Reply{done.success, {}};
        });
        const auto call = [](PlayerKey who) {
            StoredPlacement body{{1, 64, 1}, {1, 64, 1}, 0, false, {}, {}};
            body.return_only = true;
            body.operation = RunCommand{"function a:b", who};
            return body;
        };
        std::vector<CommandBody> batch(max_running_commands + 1, call(player));
        batch.push_back(SetDayTime{1000});
        const auto state = ferry.f.saved_step(std::move(batch));
        // Both engines share the interpreter.
        require(ran.size() == 2 * max_running_commands, std::format("{} calls ran", ran.size()));
        require(state.day_time >= 1000 + static_cast<std::int64_t>(max_running_commands), "after the clock was set");
        ran.clear();
        ferry.f.saved_step({call({90, 91})});
        ferry.f.saved_step();
        require(ran.empty(), "nobody runs a command for an absent player, and none is left over");
    }
}

StoredPlacement order(WorldOperation what) {
    StoredPlacement body{{1, 64, 1}, {1, 64, 1}, 0, false, {}, {}};
    body.return_only = true;
    body.operation = std::move(what);
    return body;
}

BoundActor actor(const Entity& e) { return {e.id, e.uuid.high, e.uuid.low, level}; }
constexpr BoundActor person(PlayerKey key = player) { return {{}, key.hi, key.lo, level}; }

SpreadPlayers scatter(std::vector<BoundActor> targets, float x, float z) {
    return {x, z, 0.f, 1.f, std::nullopt, true, std::move(targets)};
}

// A stone floor with one player next to its middle.
struct Yard {
    Field f;
    explicit Yard(std::string_view game, Vec3 at = {56.5, 64., 10.5}) : f(game) {
        std::vector<CommandBody> floor;
        for (int x = 48; x < 80; ++x) for (int z = 0; z < 16; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
        floor.push_back(PlayerPresence{player, at});
        floor.push_back(PlayerMode{player, 0});
        f.step(std::move(floor));
    }
    PlayerAvatar& avatar(WorldDump& state) { return *state.players.front().avatar; }
};

// A dead player leaves the level at the end of the tick; until then later
// commands of the same tick still find them.
CommandBody death() { return order(DamageAction{person(), 1000.f, "minecraft:generic_kill"}); }

CIRCUIT_TEST("spreading players who cannot travel never stops the engine") {
    for (auto game : games) for (const std::string_view why : {"dead", "crowd"}) {
        Yard yard(game);
        std::vector<CommandBody> batch;
        if (why == "crowd") batch.assign(4096, PlayerTransport{player, PlayerTransport::Mode::teleport, {52.5, 64., 4.5}});
        else batch.push_back(death());
        batch.push_back(order(scatter({person()}, 70.f, 8.f)));
        batch.push_back(order(DamageAction{person(), 1.f, "minecraft:generic"}));
        batch.push_back(order(EditTags{false, "late", {person()}}));
        const auto state = yard.f.saved_step(std::move(batch));
        require(state.players.front().avatar->living.dead == (why == "dead"), "the player is as expected");
        yard.f.saved_step({order(scatter({person()}, 70.f, 8.f)), order(EditTags{false, "later", {person()}})});
        yard.f.saved_step();
    }
}

// Recorded on both official servers (netherC, `moved`): a pig at 4096.9 64 0.4
// touches a two by three portal, is teleported to z 2.4 before its next turn,
// and that turn still brings it to 513.309 64 0.5, with 300 ticks to wait.
CIRCUIT_TEST("a body that a command moves after it touched a portal still goes through") {
    using namespace transit;
    constexpr Opening entry{{512, 64, 0}, Direction::east, 2, 3}, exit{{64, 64, 0}, Direction::east, 3, 4};
    for (auto game : games) for (const auto kind : {EntityKind::cow, EntityKind::item})
        for (const auto to : {Vec3{512.9, 64., 2.4}, Vec3{512.9, 64., 18.5}})
            for (bool spread : {false, true}) {
                if (spread && to.z < 18.) continue;
                Transit trial(game);
                ignite(trial, lower, exit, 11);
                ignite(trial, surface, entry, 12);
                trial.advance(trial.admit({ticket(13, chunk_of(block_of(to)), 1), SetDifficulty{2}}));
                std::vector<CommandBody> floor;
                for (int x = 508; x < 520; ++x) for (int z = 14; z < 24; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
                auto state = trial.advance(trial.admit(std::move(floor)));
                const Vec3 start{512.9, 64., .4};
                auto& e = kind == EntityKind::item ? put(state, kind, start) : cow(state, start, 0);
                if (kind == EntityKind::item) e.item().stack = {items::coal, 1};
                e.last_tick = state.time;
                const auto id = e.id;
                const auto uuid = e.uuid;
                trial.open(state);
                state = trial.advance({});
                const auto* now = find(state, id);
                const auto touching = [&] { return kind == EntityKind::item ? now->item().portal.nether_entry : now->gateway_cell; };
                require(now && touching(), "one contact");
                const auto who = actor(*now);
                state = trial.advance(trial.admit({spread ? order(scatter({who}, 512.f, 18.f)) : order(MoveActors{to, {who}})}));
                const auto there = std::ranges::find(state.level(lower).entities, uuid, &Entity::uuid);
                require(there != state.level(lower).entities.end(),
                        std::format("{} moved to {} {} is on the other side", entity_kind_name(kind), to.x, to.z));
                if (kind == EntityKind::cow && to.z < 3.) {
                    const auto at = there->position;
                    require(std::abs(at.x - 65.3090909) < 1.e-5 && at.y == 64. && at.z == .5,
                            std::format("landed at {} {} {}", at.x, at.y, at.z));
                    require(there->gateway_wait == 300, "and waits");
                }
                for (int i = 0; i < 3; ++i) trial.advance({});
            }
}

CIRCUIT_TEST("a body moved far to where no entity ticks keeps its contact, also in a saved world") {
    for (auto game : games) for (const auto kind : {EntityKind::item, EntityKind::cow}) {
        Yard yard(game);
        yard.f.step({ticket(12, {21, 0}, 1), order(FillBlocks{{52, 64, 4}, {52, 66, 4}, part(yard.f, "nether_portal").raw(),
                                                              FillBlocks::Mode::replace, false, game == games[1]})});
        auto state = yard.f.step();
        auto& e = kind == EntityKind::item ? put(state, kind, {52.5, 64., 4.5}) : cow(state, {52.5, 64., 4.5}, 0);
        if (kind == EntityKind::item) {
            e.item().stack = {items::coal, 1};
            e.item().portal.nether_entry = BlockPos{52, 64, 4};
        } else e.gateway_cell = BlockPos{52, 64, 4};
        const auto id = e.id;
        const auto who = actor(e);
        yard.f.open(state);
        state = yard.f.saved_step({order(MoveActors{Vec3{312.5, 64., 8.5}, {who}})});
        for (int i = 0; i < 3; ++i) state = yard.f.saved_step();
        const auto* now = find(state, id);
        require(now && now->position.x == 312.5, std::format("{} waits where the command put it, not at {}", entity_kind_name(kind),
                                                                   now ? now->position.x : 0.));
        require((kind == EntityKind::item ? now->item().portal.nether_entry : now->gateway_cell) == BlockPos{52, 64, 4}, "with its contact");
    }
}

// Recorded on both official servers for a cow and `damage ... at`.
CIRCUIT_TEST("a wound from a place pushes its victim away only for the official damage types") {
    constexpr std::string_view still[]{
        "bad_respawn_point", "cactus", "campfire", "cramming", "dragon_breath", "drown", "dry_out", "ender_pearl", "explosion",
        "fall", "fly_into_wall", "freeze", "generic", "generic_kill", "hot_floor", "in_fire", "in_wall", "lava", "lightning_bolt",
        "magic", "on_fire", "out_of_world", "outside_border", "player_explosion", "stalagmite", "starve", "sweet_berry_bush", "wither"};
    constexpr std::string_view pushing[]{
        "arrow", "falling_anvil", "falling_block", "falling_stalactite", "fireball", "fireworks", "indirect_magic", "mace_smash",
        "mob_attack", "mob_attack_no_aggro", "mob_projectile", "player_attack", "sonic_boom", "spit", "sting", "thorns", "thrown",
        "trident", "unattributed_fireball", "wind_charge", "wither_skull"};
    for (auto game : games) {
        Yard yard(game);
        const auto ready = yard.f.step();
        const auto speed = [&](std::string_view type) {
            auto state = ready;
            const auto& e = cow(state, {60.5, 64., 8.5}, 0);
            const auto who = actor(e);
            yard.f.open(state);
            state = yard.f.step({order(DamageAction{who, 1.f, "minecraft:" + std::string(type), Vec3{60.5, 64., 2.5}})});
            const auto* now = find(state, who.id);
            require(now != nullptr, std::format("{} leaves the cow alive", type));
            return now->velocity.z + (now->position.z - 8.5);
        };
        for (const auto type : still) require(std::abs(speed(type)) < .05, std::format("{} does not push", type));
        for (const auto type : pushing) require(speed(type) > .2, std::format("{} pushes", type));
    }
}

EntityId seatless(WorldDump& state, EntityKind kind, Vec3 at) {
    auto& e = kind == EntityKind::cow || kind == EntityKind::pig ? cow(state, at, 0) : put(state, kind, at);
    if (kind == EntityKind::horse) {
        e.mob().persistent = e.mob().no_ai = true;
        std::get<MountData>(e.mob().edit_equipped().profile.data).tame = true;
    }
    return e.id;
}

CIRCUIT_TEST("a vehicle moved by a command keeps its passengers, also where no entity ticks") {
    for (auto game : games) for (const auto kind : {EntityKind::boat, EntityKind::minecart, EntityKind::horse})
        for (bool spread : {false, true}) for (const float x : {56.f, 70.f}) {
            Yard yard(game);
            auto state = yard.f.step();
            const auto id = seatless(state, kind, {54.5, 64., 6.5});
            const auto who = actor(*find(state, id));
            yard.f.open(state);
            state = yard.f.saved_step({order(RideAction{person(), who})});
            require(yard.avatar(state).vehicle == id, "seated");
            const auto go = spread ? order(scatter({who}, x, 8.f)) : order(MoveActors{Vec3{x + .5, 70., 8.5}, {who}});
            state = yard.f.saved_step({go});
            require(yard.avatar(state).vehicle == id, "still seated");
            require(std::abs(yard.avatar(state).position.x - find(state, id)->position.x) < .01, "at the same place");
            require(std::abs(find(state, id)->position.x - x) < 2.5, "which is the new one");
            yard.f.saved_step();
        }
}

CIRCUIT_TEST("a vehicle that a command sends past the last height leaves its passengers behind") {
    for (auto game : games) for (const auto kind : {EntityKind::boat, EntityKind::minecart, EntityKind::horse})
        for (const double y : {-4096., 4096.}) {
            Yard yard(game);
            auto state = yard.f.step();
            const auto id = seatless(state, kind, {54.5, 64., 6.5});
            const auto who = actor(*find(state, id));
            yard.f.open(state);
            yard.f.saved_step({order(RideAction{person(), who})});
            state = yard.f.saved_step({order(MoveActors{Vec3{54.5, y, 6.5}, {who}})});
            require(!yard.avatar(state).vehicle.value && std::abs(yard.avatar(state).position.y - 64.) < 3., "the player stays");
            yard.f.saved_step();
        }
}

CIRCUIT_TEST("ride refuses a spectator and a dead player, and wakes a sleeping one") {
    for (auto game : games) for (const auto kind : {EntityKind::boat, EntityKind::minecart, EntityKind::horse})
        for (const std::string_view rider : {"spectator", "dead", "asleep"}) {
            Yard yard(game);
            const auto bed = [&](const char* half) {
                return registry_block("red_bed", {{"facing", "south"}, {"part", half}, {"occupied", "true"}});
            };
            auto state = yard.f.step({place({60, 64, 8}, bed("foot")), place({60, 64, 9}, bed("head")), SetDayTime{14000}});
            const auto id = seatless(state, kind, {54.5, 64., 6.5});
            const auto who = actor(*find(state, id));
            auto& a = yard.avatar(state);
            if (rider == "asleep") {
                a.sleeping_at = BlockPos{60, 64, 9};
                a.position = {60.5, 64.6875, 9.5};
                a.sleep_timer = 1;
                state.level(level).presences.front().position = a.position;
            }
            yard.f.open(state);
            if (rider == "spectator") yard.f.saved_step({PlayerMode{player, 3}});
            std::vector<CommandBody> batch{order(RideAction{person(), who})};
            if (rider == "dead") batch.insert(batch.begin(), death());
            state = yard.f.saved_step(std::move(batch));
            const bool aboard = yard.avatar(state).vehicle == id;
            require(aboard == (rider == "asleep"), std::format("{} on {}: {}", rider, entity_kind_name(kind), aboard));
            require(!yard.avatar(state).sleeping_at, "awake");
            yard.f.saved_step();
        }
}

constexpr PlayerKey other{18, 20};

CIRCUIT_TEST("a player who disconnects on the back of a creature takes it along and comes back on it") {
    for (auto game : games)
        for (int turn = 0; turn < 14; ++turn) {
            const auto kind = std::array{EntityKind::pig, EntityKind::strider, EntityKind::horse, EntityKind::camel, EntityKind::donkey,
                                         EntityKind::llama, EntityKind::happy_ghast}[static_cast<std::size_t>(turn / 2)];
            const bool hit = turn % 2;
            if (kind == EntityKind::happy_ghast && game == games[0]) continue;
            Yard yard(game);
            WorldDump state;
            if (kind == EntityKind::pig) {
                SpawnAnimal pig{.species = AnimalSpecies::pig, .position = {54.5, 64., 6.5}};
                pig.pig.emplace().saddled = true;
                state = yard.f.step({pig});
            } else {
                state = yard.f.step();
                auto& mount = put(state, kind, {54.5, 64., 6.5});
                mount.mob().persistent = mount.mob().no_ai = true;
                if (auto* data = std::get_if<MountData>(&mount.mob().edit_equipped().profile.data)) data->tame = true;
                auto& profile = mount.mob().edit_equipped().profile;
                if (kind == EntityKind::strider) profile.at(GearSlot::saddle) = {items::saddle, 1};
                if (kind == EntityKind::happy_ghast) profile.at(GearSlot::body) = {items::red_harness, 1};
            }
            const auto body = std::ranges::find(state.level(level).entities, kind, &Entity::kind);
            require(body != state.level(level).entities.end(), "the mount is there");
            const auto id = body->id;
            const auto name = entity_kind_name(kind);
            const auto who = body->uuid;
            const auto target = actor(*body);
            yard.f.open(state);
            state = yard.f.saved_step({order(RideAction{person(), target})});
            for (int i = 0; i < 3; ++i) state = yard.f.step();
            require(yard.avatar(state).vehicle == id, std::format("seated on the {}", name));
            if (hit) {
                yard.f.saved_step({PlayerPresence{other, {56.5, 64., 6.5}}, PlayerMode{other, 0}});
                yard.f.saved_step({PlayerAttackAnimal{other, id, 20}});
                state = yard.f.step();
                require(find(state, id)->animal_attacker().player, "it knows who hit it");
            }
            state = yard.f.saved_step({PlayerPresence{player, yard.avatar(state).position, false, false}});
            require(state.level(level).entities.empty() && state.players.front().saved_boat.size() == 1 &&
                    state.players.front().saved_boat.front().uuid == who, std::format("the {} waits with its rider", name));
            for (const bool restart : {false, true}) {
                yard.f.open(state);
                if (restart) yard.f.saved_step();
                auto back = yard.f.saved_step({PlayerResume{player}});
                for (int i = 0; i < 2; ++i) back = yard.f.saved_step();
                const auto& there = back.level(level).entities;
                require(there.size() == 1 && there.front().uuid == who && yard.avatar(back).vehicle == there.front().id,
                        std::format("back on the {}", name));
            }
        }
}

CIRCUIT_TEST("a mount that was on its way when its rider left makes no more of that way") {
    for (auto game : games)
        for (const auto kind : {EntityKind::strider, EntityKind::horse, EntityKind::camel, EntityKind::llama}) {
            Yard yard(game);
            auto state = yard.f.step();
            auto& mount = put(state, kind, {54.5, 64., 6.5});
            const auto id = mount.id;
            mount.mob().persistent = true;
            mount.tick_count = 500;
            if (kind == EntityKind::strider) mount.mob().edit_equipped().profile.at(GearSlot::saddle) = {items::saddle, 1};
            const auto target = actor(mount);
            yard.f.open(state);
            state = yard.f.saved_step({order(RideAction{person(), target})});
            auto& body = *std::ranges::find(state.level(level).entities, id, &Entity::id);
            require(body.set_ground_roam(GroundRoam{{58, 64, 6}, body.tick_count - 1}), "it is on its way");
            yard.f.open(state);
            state = yard.f.saved_step({PlayerPresence{player, yard.avatar(state).position, false, false}});
            require(state.players.front().saved_boat.size() == 1, std::format("the {} waits with its rider", entity_kind_name(kind)));
            // Its column is loaded, but does not run yet: no turn comes to its aid.
            yard.f.saved_step({RemoveTicket{11}});
            state = yard.f.saved_step({PlayerResume{player}});
            yard.f.saved_step({ticket(11, {3, 0}, 1)});
            for (int i = 0; i < 3; ++i) state = yard.f.saved_step();
            require(state.level(level).entities.size() == 1, "it came back");
        }
}

// Nobody else holds the column, so what comes back with the player waits in a
// column that does not run, or goes with it.
// Each action comes in the batch of the return (wait 0), in the ticks after it,
// or as groups of one frozen tick (wait -1), after which the vehicle enters.
CIRCUIT_TEST("whatever happens to a player or a vehicle that just came back leaves a world that can be saved") {
    constexpr std::array ways{"nothing", "end", "nether", "far away", "death", "respawn", "spectator", "another ride",
                              "vehicle killed", "vehicle hurt", "vehicle moved", "passenger killed"};
    constexpr std::array kinds{EntityKind::horse, EntityKind::mule, EntityKind::skeleton_horse, EntityKind::camel, EntityKind::llama,
                               EntityKind::pig, EntityKind::strider, EntityKind::happy_ghast, EntityKind::boat, EntityKind::minecart};
    std::set<std::string> failures;
    const auto trial = [&](std::string_view game, EntityKind kind, bool held, std::string_view way, int wait, int exits) {
        Yard yard(game);
        auto& f = yard.f;
        const bool hull_only = kind == EntityKind::boat || kind == EntityKind::minecart;
        const bool passenger = way == "passenger killed";
        std::vector<CommandBody> setup{SummonEntity{"minecraft:minecart", {52.5, 64., 10.5}, {}}};
        if (hull_only) setup.push_back(SummonEntity{kind == EntityKind::boat ? "minecraft:oak_boat" : "minecraft:minecart", {54.5, 64., 6.5}, {}});
        if (kind == EntityKind::pig) {
            SpawnAnimal pig{.species = AnimalSpecies::pig, .position = {54.5, 64., 6.5}};
            pig.pig.emplace().saddled = true;
            setup.push_back(pig);
        }
        if (passenger) setup.push_back(SpawnAnimal{.species = AnimalSpecies::cow, .position = {58.5, 64., 6.5}});
        auto state = f.step(std::move(setup));
        if (!hull_only && kind != EntityKind::pig) {
            auto& profile = creature(state, kind, {54.5, 64., 6.5}).mob().edit_equipped().profile;
            if (kind == EntityKind::strider) profile.at(GearSlot::saddle) = {items::saddle, 1};
            if (kind == EntityKind::happy_ghast) profile.at(GearSlot::body) = {items::red_harness, 1};
            if (auto* data = std::get_if<MountData>(&profile.data)) data->tame = true;
            f.open(state);
        }
        const auto& bodies = state.level(level).entities;
        const auto hull = *std::ranges::find_if(bodies, [&](const Entity& e) { return e.kind == kind && e.position.x == 54.5; });
        const auto cart = *std::ranges::find_if(bodies, [&](const Entity& e) { return e.kind == EntityKind::minecart && e.position.x == 52.5; });
        const auto animal = passenger ? *std::ranges::find(bodies, EntityKind::cow, &Entity::kind) : cart;
        std::vector<CommandBody> aboard{order(RideAction{person(), actor(hull)})};
        if (passenger) aboard.push_back(order(RideAction{actor(animal), actor(hull)}));
        state = f.step(std::move(aboard));
        require(yard.avatar(state).vehicle == hull.id, "seated");
        const auto leave = [&] { return PlayerPresence{player, yard.avatar(state).position, false, false}; };
        std::vector<CommandBody> out{leave()};
        if (!held) out.push_back(RemoveTicket{11});
        state = f.step(std::move(out));
        require(state.players.front().saved_boat.size() == (passenger ? 2 : 1), "the vehicle waits with the player");
        f.step();

        // Each group of a frozen tick is applied alone.
        std::vector<CommandBody> input;
        const auto place_in = [&](DimensionId where) {
            const auto commands = f.admit(std::exchange(input, {}), [&](std::size_t) { return where; });
            if (wait < 0) {
                const auto receipt = f.strict->apply_command_prefix(commands);
                require(receipt == f.oracle->apply_command_prefix(commands), "both engines agree on a group");
                return std::vector<Command>{};
            }
            return commands;
        };
        std::vector<Command> batch;
        const auto add = [&](CommandBody body, DimensionId where = level) {
            input.push_back(std::move(body));
            for (auto& c : place_in(where)) batch.push_back(std::move(c));
        };
        const auto back = [&] {
            add(PlayerPresence{player, yard.avatar(state).position}, yard.avatar(state).dimension);
            add(PlayerResume{player}, yard.avatar(state).dimension);
        };
        back();
        if (wait > 0) {
            state = f.run(std::exchange(batch, {}));
            for (int i = 1; i < wait; ++i) state = f.step();
        }
        const auto now = [&](const Entity& e) { // the numbers change with a return
            const auto& there = state.level(level).entities;
            const auto it = std::ranges::find(there, e.uuid, &Entity::uuid);
            return actor(it == there.end() ? e : *it);
        };
        if (way == "end" || way == "nether" || way == "far away")
            add(PlayerTransport{player, PlayerTransport::Mode::teleport, {100.5, 80., .5}},
                way == "end" ? DimensionId::the_end : way == "nether" ? DimensionId::the_nether : level);
        else if (way == "death" || way == "respawn") {
            add(death());
            if (way == "respawn") add(PlayerRespawn{player, {60.5, 64., 8.5}});
        } else if (way == "spectator") add(PlayerMode{player, 3});
        else if (way == "another ride") add(order(RideAction{person(), now(cart)}));
        else if (way == "vehicle killed") add(order(DamageAction{now(hull), 1000.f, "minecraft:generic_kill"}));
        else if (way == "vehicle hurt") add(order(DamageAction{now(hull), 1.f, "minecraft:generic"}));
        else if (way == "vehicle moved") add(order(MoveActors{Vec3{90.5, 64., 8.5}, {now(hull)}}));
        else if (passenger) add(order(DamageAction{now(animal), 1000.f, "minecraft:generic_kill"}));
        // Out, out and in, or out and in and out again.
        for (int i = 0; i < exits; ++i) {
            if (i % 2 == 0) add(leave(), wait > 0 ? yard.avatar(state).dimension : level);
            else back();
        }
        state = f.run(batch);
        f.save(state);
        for (int i = 0; i < 2; ++i) state = f.saved_step();
        state = f.saved_step({ticket(11, {3, 0}, 1), ticket(12, {5, 0}, 1)});
        for (int i = 0; i < 2; ++i) state = f.saved_step();
        auto count = static_cast<std::ptrdiff_t>(std::ranges::count(state.players.front().saved_boat, hull.uuid, &Entity::uuid));
        for (const auto& l : state.levels) count += std::ranges::count(l.entities, hull.uuid, &Entity::uuid);
        require(count == 1 || (!count && way == "vehicle killed"), std::format("{} bodies of one vehicle", count));
    };
    for (auto game : games) for (const auto kind : kinds) for (const std::string_view way : ways) {
        if ((kind == EntityKind::happy_ghast && game == games[0]) || (way == "passenger killed" && kind != EntityKind::boat)) continue;
        for (const int wait : {-1, 0, 1, 3}) for (int exits = 0; exits < 4; ++exits) {
            // Somebody else keeps the column loaded, in every other case.
            const bool held = (wait + exits) & 1;
            try {
                trial(game, kind, held, way, wait, exits);
            } catch (const std::exception& e) {
                failures.insert(std::format("{} {}: {}, wait {}, exits {}, held {}: {}", game, entity_kind_name(kind), way, wait, exits, held, e.what()));
            }
        }
    }
    std::string report = std::format("{} cases fail", failures.size());
    for (const auto& line : failures | std::views::take(40)) report += "\n  " + line;
    require(failures.empty(), report);
}

// Recorded on both official servers (storage/vehicle_return): whoever boards
// first, the player is the first passenger, and still is after a return.
CIRCUIT_TEST("a player sits in front of a creature that was in the boat first") {
    for (auto game : games) for (const bool first : {false, true}) {
        Yard yard(game);
        auto& f = yard.f;
        auto state = f.step({SummonEntity{"minecraft:oak_boat", {54.5, 64., 6.5}, {}},
                             SpawnAnimal{.species = AnimalSpecies::cow, .position = {52.5, 64., 6.5}}});
        const auto body = [&](EntityKind kind) { return *std::ranges::find(state.level(level).entities, kind, &Entity::kind); };
        const auto hull = body(EntityKind::boat), animal = body(EntityKind::cow);
        const auto mount = [&](BoundActor who) { state = f.saved_step({order(RideAction{who, actor(hull)})}); };
        if (first) mount(actor(animal));
        mount(person());
        if (!first) mount(actor(animal));
        const auto seated = [&](std::string_view when) {
            const auto boat = body(EntityKind::boat);
            const auto& seats = boat.boat().ride.read().seats;
            require(seats[0].player == player && seats[1].creature == body(EntityKind::cow).id, when);
        };
        seated("on boarding");
        state = f.saved_step({PlayerPresence{player, yard.avatar(state).position, false, false}});
        require(state.players.front().saved_boat.size() == 2, "both wait with the player");
        if (first) { // as an earlier version kept them
            auto& seats = state.players.front().saved_boat.front().boat().ride.edit().seats;
            std::swap(seats[0], seats[1]);
            f.open(state);
        }
        state = f.saved_step({PlayerResume{player}});
        for (int i = 0; i < 2; ++i) state = f.saved_step();
        seated("after a return");
    }
}

CIRCUIT_TEST("a passenger that was hit just before the player left the boat comes back with them") {
    for (auto game : games) {
        Ferry ferry(game);
        auto& f = ferry.f;
        auto state = f.strict->dump();
        const auto id = cow(state, {ferry.berth.x, ferry.berth.y + .1875, ferry.berth.z}, 0).id;
        std::ranges::find(state.level(level).entities, ferry.hull, &Entity::id)->vehicle_ride().edit().seats[1].creature = id;
        f.open(state);
        f.step();
        f.step({PlayerPresence{other, {56.5, 64., 10.5}}, PlayerMode{other, 0}});
        state = f.step({PlayerAttackAnimal{other, id, 20}});
        require(find(state, id)->animal_attacker().player, "the cow knows who hit it");
        for (int i = 0; i < 20; ++i) f.step();
        f.save(ferry.leave());
        state = f.saved_step({PlayerResume{player}});
        for (int i = 0; i < 3; ++i) state = f.saved_step();
        require(state.level(level).entities.size() == 2 && state.players.front().avatar->vehicle.value, "all are aboard again");
    }
}

// Above and below the world no block of a missing column holds a body back,
// and a projectile passes its missing blocks at any height. A tick that fails
// here would fail again at every replay.
CIRCUIT_TEST("what flies faster than the loaded columns reach waits for the next one") {
    const ItemStack stone{items::stone, 1};
    for (auto game : games) for (const double height : {100., 330., -80.})
        for (auto kind : {EntityKind::item, EntityKind::experience_orb, EntityKind::primed_tnt, EntityKind::falling_block,
                          EntityKind::arrow, EntityKind::trident, EntityKind::firework_rocket, EntityKind::snowball, EntityKind::egg,
                          EntityKind::ender_pearl, EntityKind::experience_bottle, EntityKind::splash, EntityKind::boat, EntityKind::minecart}) {
            Field f(game);
            auto state = f.step();
            auto& body = put(state, kind, {56.5, height, 8.5});
            body.velocity = {63., 0., -61.};
            const SnowballThrow thrown{player, 0, 0, false, {}};
            const auto carried = [](std::uint16_t item) { return ItemStack{item, 1}; };
            switch (kind) {
            case EntityKind::item: body.item().stack = stone; break;
            case EntityKind::experience_orb: body.orb().experience = 3; break;
            case EntityKind::primed_tnt: body.tnt().fuse = 60; break;
            case EntityKind::falling_block: body.falling().carried = blocks::stone(); break;
            case EntityKind::trident: body.trident().projectile = carried(items::trident); body.trident().ownerless = true; break;
            case EntityKind::firework_rocket: body.rocket().projectile = carried(items::firework_rocket); body.rocket().lifetime = 30; break;
            case EntityKind::snowball: body.snowball().thrown = thrown; break;
            case EntityKind::egg: body.egg().thrown = thrown; break;
            case EntityKind::ender_pearl: body.ender_pearl().thrown = thrown; break;
            case EntityKind::experience_bottle: body.experience_bottle().thrown = thrown; break;
            case EntityKind::splash: body.splash().thrown = thrown; body.splash().thrown->projectile = carried(items::splash_potion); break;
            default: break;
            }
            const auto id = body.id;
            bool gone{};
            for (int i = 0; i < 6 && !gone; ++i) {
                try {
                    if (!i) f.open(state);
                    state = f.step();
                } catch (const std::logic_error& error) {
                    throw std::runtime_error(std::format("{} at {}: {}", entity_kind_name(kind), height, error.what()));
                }
                f.save(state);
                const auto* now = find(state, id);
                gone = !now;
                const auto column = now ? chunk_of(block_of(now->position)) : ChunkPos{};
                require(gone || std::ranges::any_of(state.level(level).chunks, [&](const auto& c) { return c.pos == column; }),
                        "it stays over a loaded column");
            }
            require(!gone || height < 0, std::format("{} at {} is not lost", entity_kind_name(kind), height));
        }
}

CIRCUIT_TEST("standing animals in love find each other after a blow lifted one of them") {
    for (auto game : games) for (const auto species : {AnimalSpecies::cow, AnimalSpecies::pig}) {
        Yard yard(game);
        const bool cattle = species == AnimalSpecies::cow;
        for (const double x : {60.5, 62.5})
            yard.f.step({SpawnAnimal{.species = species, .position = {x, 64., 8.5}, .in_love = 600,
                                     .controlled_cow = cattle, .controlled_livestock = !cattle}});
        auto state = yard.f.step();
        auto& bodies = state.level(level).entities;
        require(bodies.size() == 2, "two that stand still");
        bodies.front().velocity = {0., .4, 0.}; // as an arrow or an explosion gives it
        yard.f.save(state);
        for (int n = 0; n < 5; ++n) state = yard.f.saved_step();
        require(state.level(level).entities.front().position.y > 64., "it rises");
    }
}

CIRCUIT_TEST("an animal heals between the hits of the void") {
    for (auto game : games) for (const auto kind : {EntityKind::cow, EntityKind::sheep}) {
        Field f(game);
        auto state = f.step();
        auto& body = put(state, kind, {56.5, -135., 8.5});
        body.animal().activity.origin = animal::CowOrigin::born;
        require(body.set_splash_effects({{effects::id("regeneration").value(), {{9, 200}}}}), "a strong regeneration");
        const auto id = body.id;
        f.save(state);
        // A point in each turn after a hit of four, which protects it as before.
        for (int n = 0; n < 24; ++n) {
            state = f.saved_step();
            const auto* now = find(state, id);
            require(now && now->animal().injury.damage == std::max(0, 3 - n % 10) &&
                    now->animal().injury.hurt_time == 9 - n % 10, "the loss and the window of the hit");
        }
    }
}

// Each amount is a number and passes. The first two together are none. If the
// third takes that away again, no number is left, and the official servers
// fall back to the minimum (commands/overflow).
enum class Excess { cancelled, above, below };
constexpr std::array excesses{Excess::cancelled, Excess::above, Excess::below};
std::vector<CommandBody> overflow(const BoundActor& who, AttributeKey key, Excess excess) {
    const double most = excess == Excess::below ? -1.7e308 : 1.7e308;
    std::vector<CommandBody> out;
    for (const auto& [id, amount, operation] : {std::tuple{"t:a", most, AttributeOperation::add_value},
                                                std::tuple{"t:b", most, AttributeOperation::add_value},
                                                std::tuple{"t:c", excess == Excess::cancelled ? -1. : 0., AttributeOperation::add_multiplied_total}})
        out.push_back(order(SetAttribute{who, key, SetAttribute::Write::modifier_add, amount, id, operation}));
    return out;
}
std::vector<AttributeKey> attribute_keys(const VersionBundle& bundle) {
    std::vector<AttributeKey> out;
    for (unsigned i = 0; attribute_name(static_cast<AttributeKey>(i)) != std::string_view{}; ++i)
        if (const auto key = static_cast<AttributeKey>(i); attribute_exists(key, bundle.protocol)) out.push_back(key);
    return out;
}

CIRCUIT_TEST("no list of attribute modifiers leaves a creature that cannot be saved") {
    for (auto game : games) for (const auto excess : excesses)
        for (const auto kind : {EntityKind::cow, EntityKind::zombie, EntityKind::horse, EntityKind::bee}) {
        Field f(game);
        auto state = f.step();
        const auto keys = attribute_keys(f.bundle);
        std::vector<EntityId> bodies;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            // The body that grows to sixteen times its size stays away from the crowd.
            const Vec3 at{50.5 + 2. * static_cast<double>(i % 6), keys[i] == AttributeKey::scale ? 200. : 70., 2.5 + 2. * static_cast<double>(i / 6)};
            auto& e = put(state, kind, at);
            if (kind == EntityKind::cow) {
                e.animal().activity.origin = animal::CowOrigin::walking_born;
                e.animal().timers.no_ai = false;
                e.animal().no_gravity = false;
            }
            bodies.push_back(e.id);
        }
        f.open(state);
        std::vector<CommandBody> batch;
        for (std::size_t i = 0; i < keys.size(); ++i)
            for (auto& body : overflow(actor(*find(state, bodies[i])), keys[i], excess)) batch.push_back(std::move(body));
        state = f.saved_step(std::move(batch));
        unsigned known{};
        for (std::size_t i = 0; i < keys.size(); ++i) {
            const auto read = read_attribute(*find(state, bodies[i]), keys[i], f.bundle.protocol, nullptr);
            if (!read) continue;
            ++known;
            const auto range = attribute_range(keys[i]);
            require(read->value == (excess == Excess::above ? range.maximum : range.minimum),
                    std::format("{} of a {}: {}", attribute_name(keys[i]), entity_kind_name(kind), read->value));
        }
        require(known >= 15, std::format("{} attributes", known));
        for (int n = 0; n < 30; ++n) state = f.saved_step();
    }
}

CIRCUIT_TEST("a librarian of the fourth level can be saved whatever it asks for") {
    for (auto game : games) {
        Field f(game);
        std::vector<CommandBody> group;
        for (int i = 0; i < 40; ++i) {
            SpawnResident seller{.position = {52.5 + i % 8, 64., 4.5 + i / 8}, .no_ai = true, .silent = true};
            seller.profile.data = {.type = VillagerType::plains, .job = Profession::librarian, .level = 4, .xp = 300};
            group.push_back(seller);
        }
        f.saved_step(std::move(group));
        const auto state = f.saved_step();
        int books{}, sellers{};
        for (const auto& e : state.level(level).entities) if (e.kind == EntityKind::villager) {
            ++sellers;
            books += std::ranges::any_of(e.resident().profile.offers, [](const auto& o) { return o.buy == ItemStack{items::writable_book, 2}; });
        }
        require(sellers == 40 && books, std::format("{} librarians, {} ask for two writable books", sellers, books));
    }
}

CIRCUIT_TEST("no list of attribute modifiers leaves a player who cannot be saved") {
    for (auto game : games) for (const auto excess : excesses) for (const bool floating : {false, true}) {
        Yard yard(game, {56.5, floating ? 90. : 64., 10.5});
        for (const auto key : attribute_keys(yard.f.bundle)) {
            yard.f.saved_step(overflow(person(), key, excess));
            for (int n = 0; n < 3; ++n) yard.f.saved_step();
            std::vector<CommandBody> back;
            for (const auto* id : {"t:a", "t:b", "t:c"})
                back.push_back(order(SetAttribute{person(), key, SetAttribute::Write::modifier_remove, 0, id}));
            yard.f.saved_step(std::move(back));
        }
    }
}

CIRCUIT_TEST("what shows something rides with its ground flag, and what hangs does not ride") {
    // vehicles/things_aboard: nothing takes the flag of a display that a
    // command moved. A frame would drop from its seat; Circuit refuses it.
    for (auto game : games)
        for (const auto kind : {EntityKind::text_display, EntityKind::item_display, EntityKind::block_display, EntityKind::interaction,
                                EntityKind::marker, EntityKind::end_crystal, EntityKind::painting, EntityKind::item_frame, EntityKind::glow_item_frame})
            for (const bool moved : {false, true}) for (const auto hull : {EntityKind::cow, EntityKind::minecart, EntityKind::armor_stand}) {
        Yard yard(game);
        auto state = yard.f.step({place({60, 64, 7}, blocks::stone())});
        auto& thing = put(state, kind, {60.5, 64., 8.5});
        const auto id = thing.id;
        const bool hangs = thing.hanging();
        if (hangs) {
            thing.wall().object.cell = {60, 64, 8};
            thing.wall().object.face = Direction::south;
            thing.position = thing.wall().object.center(kind == EntityKind::painting);
        }
        const auto before = thing;
        const auto low = seatless(state, hull, {55.5, 64., 8.5});
        yard.f.open(state);
        const auto what = std::format("{} on {}{}", entity_kind_name(kind), entity_kind_name(hull), moved ? ", moved" : "");
        if (moved && !hangs) yard.f.saved_step({order(MoveActors{Vec3{58.5, 64., 8.5}, {actor(before)}})});
        state = yard.f.saved_step({order(RideAction{actor(before), actor(*find(state, low))})});
        for (int n = 0; n < 5; ++n) state = yard.f.saved_step();
        const auto& now = *find(state, id);
        const auto& below = *find(state, low);
        if (hangs) require(now.position == before.position && below.aboard.read().seats.empty(), what);
        else require(now.position.x == below.position.x && now.position.z == below.position.z && now.on_ground == moved, what);
    }
}
} // namespace
