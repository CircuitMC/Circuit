// SPDX-License-Identifier: AGPL-3.0-only
#include "rule_stub.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/gameplay/hostile.hpp"
#include "../../src/gameplay/mount.hpp"
#include "../../src/gameplay/raiders.hpp"
#include "../../src/gameplay/root_boat.hpp"
#include <circuit/gameplay/entity_height.hpp>
#include <map>
#include <utility>

namespace {
using namespace circuit::test;
using namespace circuit::gameplay::detail;
constexpr const char* games[]{"java-1.21.4", "java-1.21.8"};

struct Field : rules::RuleStub {
    explicit Field(const char* game) : RuleStub(**BundleRegistry::select_for_replay(game, portal_rules)) {}
    std::map<BlockPos, BlockState> blocks;
    RaidState raids;
    BlockState load_block(BlockPos p) override {
        const auto i = blocks.find(p);
        return i == blocks.end() ? blocks::air() : i->second;
    }
    RaidState* raid_state() override { return &raids; }
    std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override { return {}; }
    std::optional<Generation> chunk_generation(ChunkPos) override { return Generation{1}; }
};

struct Ride : Field {
    using Field::Field;
    Entity hull, cow{EntityKind::cow};
    EntityId vehicle{};
    EntityId vehicle_of(EntityId) override { return vehicle; }
    void bind_vehicle(EntityId, EntityId id) override { vehicle = id; }
    Entity* entity(EntityId id) override { return id == cow.id ? &cow : &hull; }
    const Entity* peek_entity(EntityId id) override { return entity(id); }
    void relocate_entity(EntityId id, Vec3 feet) override { entity(id)->position = feet; }
    std::uint32_t record(TraceKind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t) override { return 0; }
};

CIRCUIT_TEST("navigation drops food and courtship waypoints when a vehicle seats a cow") {
    for (auto game : games) for (auto kind : {EntityKind::boat, EntityKind::minecart}) for (bool food : {true, false}) {
        Ride field(game);
        auto& cow = field.cow;
        cow.assign_spawn_id({1});
        cow.uuid = {1, 1};
        cow.position = {2.5, 64., 4.5};
        auto& a = cow.animal();
        a.activity.origin = animal::CowOrigin::mobile;
        a.activity.next = animal::CowDecision::skip;
        if (food) a.food_follow = {true, 0, 6};
        else {
            a.timers.in_love = 600;
            a.activity.target = {1, 2};
            a.activity.waypoint_code = 6;
        }
        require(!entity_payload_fault(cow), "walking before pickup");
        auto& hull = field.hull;
        hull.set_kind(kind);
        hull.assign_spawn_id({3});
        hull.position = {4.5, 64., 4.5};
        auto take = boats::seat_creature(field, hull.id, cow.id);
        require(take.has_value(), "free seat");
        (*take)();
        require(cow.position.y == 64.1875 && !a.food_follow.waypoint && !a.activity.waypoint_code &&
                !entity_payload_fault(cow), "valid steering at passenger height before the next turn");
        require(food ? a.food_follow.active : a.activity.target == circuit::entity::Uuid{1, 2}, "keep the pursuit");
        // A seat at whole height permits a fresh waypoint before dismount.
        hull.position.y -= .1875;
        boats::follow(field, cow.id);
        (food ? a.food_follow.waypoint : a.activity.waypoint_code) = 6;
        require(!entity_payload_fault(cow), "valid at whole height");
        boats::leave_seat(field, cow.id);
        require(!field.vehicle.value && !a.food_follow.waypoint && !a.activity.waypoint_code &&
                !entity_payload_fault(cow), "valid on leaving");
    }
}

CIRCUIT_TEST("navigation starts fresh on a returning llama and on a passenger of a returning boat") {
    for (auto game : games) for (bool mount : {true, false}) {
        PlayerInventory player;
        player.player = {1, 2};
        auto& avatar = player.avatar.emplace();
        auto& hull = player.saved_boat.emplace_back(mount ? EntityKind::llama : EntityKind::boat);
        hull.position = {4.5, 64., 4.5};
        if (mount) {
            mounts::set_driver(hull, player.player);
            avatar.position = mounts::seat(hull);
        } else {
            auto& seats = hull.vehicle_ride().edit().seats;
            seats[0].player = player.player;
            seats[1].creature = {2};
            avatar.position = boats::player_seat(hull);
            player.saved_boat.emplace_back(EntityKind::villager);
        }
        auto& actor = player.saved_boat.back();
        actor.tick_count = 205;
        require(actor.set_ground_roam(GroundRoam{{7, 64, 4}, 200, 6}), "parked during a walk");
        std::uint64_t next = 100;
        const auto group = boats::resume_root(std::exchange(player.saved_boat, {}), next,
                                              **BundleRegistry::select_for_replay(game, portal_rules));
        require(group.front().id.value == 100 && !group.back().tick_count && !group.back().ground_roam(),
                "no route from before the clock reset");
    }
}

CIRCUIT_TEST("navigation above the saved trip range permits successful and failed flights") {
    for (auto game : games) for (double height : {4100., -4100.}) for (bool short_range : {false, true}) {
        Field field(game);
        Entity bee{EntityKind::bee};
        bee.position = {4.5, height, 4.5};
        require(entity_level(field.bundle(), field.world(), height), "legal entity height");
        const GroundWalker body{.7f, .6f, .3f, short_range ? 1. : 32.};
        const auto stop = next_stop(field, bee, body, {8.5, height, 4.5}, Medium::air);
        require(short_range ? !stop : stop && *stop == Vec3{5.5, height, 4.5}, "same first step as at build height");
        const auto trip = bee.ground_roam();
        require(!trip || trip->valid(bee.tick_count), "only keep a representable leg");
    }
}

CIRCUIT_TEST("navigation rechecks a villager's way through a door across a column boundary") {
    using blocks::DoorKind;
    struct Hall : Field {
        using Field::Field;
        int missing{-1};
        BlockState load_block(BlockPos p) override {
            if (chunk_of(p).x == missing) return BlockState::unloaded_sentinel();
            return Field::load_block(p);
        }
    };
    for (auto game : games) for (bool child : {false, true}) {
        Hall hall(game);
        Entity villager{EntityKind::villager};
        const BlockPos start{15, 64, 4}, goal{19, 64, 4};
        for (int x = start.x; x <= goal.x; ++x) hall.blocks[{x, 63, 4}] = blocks::stone();
        const auto door = [&](DoorKind kind) {
            for (int y : {64, 65}) hall.blocks[{16, y, 4}] = blocks::door(kind, Direction::east, y == 65);
        };
        const auto reachable = [&] { return can_approach(hall, villager, start, goal, child); };
        door(DoorKind::oak);
        require(reachable(), "through a wooden door");
        hall.missing = 1;
        require(!reachable(), "the doorway is no longer loaded");
        hall.missing = 0;
        require(!reachable(), "no first cell in an unloaded starting column");
        hall.missing = -1;
        door(DoorKind::iron);
        require(!reachable(), "iron blocks the only way");
        door(DoorKind::copper);
        require(reachable(), "the copper door opens by hand");
    }
}

CIRCUIT_TEST("navigation ends on entering bed and on the first turn of an already sleeping villager") {
    for (auto game : games) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        WorldDump state;
        state.entity_namespace = circuit::entity::Uuid{161, 83};
        state.next_entity_id = 1;
        Admissions admit;
        const auto tick = [&](std::vector<CommandBody> commands = {}) {
            auto strict = circuit::runtime::strict_engine_factory()(bundle, 41, {}, &state);
            auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
            const auto input = admit(std::move(commands));
            strict->advance(input);
            oracle->advance(input);
            state = strict->dump();
            require(state == oracle->dump() && strict->trace() == oracle->trace() &&
                    strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                    "both engines agree after restore");
        };
        tick({ticket(1, {}, 0), SetDayTime{18000}, SetGameRule{"doDaylightCycle", 0}, SetGameRule{"randomTickSpeed", 0}});
        const BlockPos head{4, 64, 4};
        const auto foot = head.relative(Direction::north);
        tick({place(foot.relative(Direction::down), blocks::stone()), place(head.relative(Direction::down), blocks::stone()),
              place(foot, registry_block("red_bed", {{"facing", "south"}, {"part", "foot"}})),
              place(head, registry_block("red_bed", {{"facing", "south"}, {"part", "head"}}))});
        auto& e = state.level(DimensionId::overworld).entities.emplace_back(EntityKind::villager);
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {12, e.id.value};
        e.position = {5.5, 64., 4.5};
        e.edit_resident().home = VillageSite{DimensionId::overworld, head};
        for (bool asleep : {false, true}) {
            auto& actor = state.level(DimensionId::overworld).entities.front();
            require(actor.resident().sleeping == asleep, "starting sleep state");
            if (asleep) actor.tick_count = GroundRoam::limit;
            require(actor.set_ground_roam(GroundRoam{{10, 64, 4}, 0, 6}), "idle trip away from the bed");
            tick();
            const auto& sleeper = state.overworld().entities.front();
            require(sleeper.resident().sleeping && !sleeper.ground_roam() && !entity_payload_fault(sleeper),
                    "sleep leaves a saveable record");
        }
        tick();
    }
}

CIRCUIT_TEST("navigation stops when raiders celebrate a loss") {
    for (auto game : games) {
        Field field(game);
        auto& raid = field.raids.levels[0].events.emplace_back();
        raid.id = 2;
        raid.started = true;
        raid.status = RaidStatus::loss;
        raid.members.push_back({{1, 2}, 24.f, 1});
        Entity raider{EntityKind::vindicator};
        raider.assign_spawn_id({1});
        raider.uuid = {1, 2};
        std::get<RaiderData>(raider.mob().edit_equipped().profile.data).raid = raid.id;
        require(raider.set_ground_roam(GroundRoam{{9, 64, 4}, 0, 6}), "on the march");
        Vec3 speed{};
        require(raiders::march(field, raider, {.6f, 1.95f, .35f, 32.}, speed) &&
                raider.mob().equipped().celebration && !raider.ground_roam(), "a celebration ends the march");
    }
}

CIRCUIT_TEST("navigation forgets a lost victim but keeps a golem's idle walk") {
    for (auto game : games) for (bool hunting : {false, true}) {
        Field field(game);
        Entity golem{EntityKind::iron_golem};
        golem.assign_spawn_id({1});
        if (hunting) golem.mob().victim = {1, 2};
        require(golem.set_ground_roam(GroundRoam{{9, 64, 4}, 0, 6}), "active walk");
        const HostileProfile profile{1.4f, 2.7f, .25f, 2.3, 16., 15.f, false, false, true};
        require(!hunt_ground_mob(field, golem, profile) && golem.mob().victim == circuit::entity::Uuid{}, "empty field");
        require(golem.ground_roam().has_value() != hunting, "only a lost target cancels navigation");
    }
}

CIRCUIT_TEST("navigation rechecks a bee's next flight cell when it fills with water") {
    for (auto game : games) {
        Field field(game);
        Entity bee{EntityKind::bee};
        bee.position = {4.5, 64., 4.5};
        const auto fly = [&] { return next_stop(field, bee, {.7f, .6f, .3f, 32.}, {8.5, 64., 4.5}, Medium::air); };
        const auto first = fly();
        require(first && *first == Vec3{5.5, 64., 4.5}, "straight through air");
        field.blocks[block_of(*first)] = blocks::water_source();
        ++bee.tick_count;
        const auto second = fly();
        require(second && second != first && bee.ground_roam() && bee.ground_roam()->goal == block_of(*second), "replan around water");
    }
}
} // namespace
