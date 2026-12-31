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
    for (bool mount : {true, false}) {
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
        const auto group = boats::resume_root(player, DimensionId::overworld, next);
        require(avatar.vehicle == group.front().id && !group.back().tick_count && !group.back().ground_roam(),
                "no route from before the clock reset");
    }
}

} // namespace
