// SPDX-License-Identifier: AGPL-3.0-only
// What a command leaves behind is judged as a save would judge it, and taken
// back if it cannot be saved.
#include "rule_stub.hpp"
#include "../support/check.hpp"
#include "../../src/gameplay/entity_travel.hpp"
#include "../../src/gameplay/state_ward.hpp"
#include <cmath>
#include <limits>
#include <map>

namespace {
using namespace circuit::gameplay;
using namespace circuit::contracts;
using circuit::test::require;

// Bodies and players by number, told to the ward as both engines tell them.
class Place final : public circuit::test::rules::RuleStub {
public:
    using RuleStub::RuleStub;
    std::map<EntityId, Entity> bodies;
    std::map<EntityId, EntityId> carriers;
    std::map<PlayerKey, PlayerInventory> people;
    std::vector<std::string> refusals;
    std::uint64_t next{1};

    Tick now() const override { return 100; }
    std::optional<Generation> chunk_generation(ChunkPos) override { return Generation{}; }
    const Entity* peek_entity(EntityId id) override {
        const auto it = bodies.find(id);
        return it == bodies.end() ? nullptr : &it->second;
    }
    Entity* entity(EntityId id) override {
        const auto it = bodies.find(id);
        if (it == bodies.end()) return nullptr;
        touching(it->second);
        return &it->second;
    }
    EntityId spawn_entity(const Entity& prototype) override {
        const EntityId id{next++};
        auto& e = bodies.emplace(id, prototype).first->second;
        e.assign_spawn_id(id);
        e.uuid = {7, id.value};
        born(id);
        return id;
    }
    void relocate_entity(EntityId id, Vec3 to) override {
        touching(bodies.at(id));
        bodies.at(id).position = to;
    }
    void remove_entity(EntityId id) override { bodies.erase(id); }
    EntityId vehicle_of(EntityId id) override {
        const auto it = carriers.find(id);
        return it == carriers.end() ? EntityId{} : it->second;
    }
    void bind_vehicle(EntityId rider, EntityId to) override {
        if (to.value) carriers[rider] = to;
        else carriers.erase(rider);
    }
    const PlayerInventory* peek_player(PlayerKey key) override {
        const auto it = people.find(key);
        return it == people.end() ? nullptr : &it->second;
    }
    PlayerInventory& player(PlayerKey key) override {
        touching(key, peek_player(key));
        return people[key];
    }
    void state_refused(const std::string& why) override { refusals.push_back(why); }

    EntityId pig(Vec3 at) {
        Entity e(EntityKind::pig);
        e.position = at;
        e.animal().timers.no_ai = e.animal().no_gravity = true;
        return spawn_entity(e);
    }
};

const VersionBundle& bundle(std::string_view rules = portal_rules) {
    return **BundleRegistry::select_for_replay("java-1.21.8", rules);
}
constexpr PlayerKey who{4, 9};
constexpr double nan = std::numeric_limits<double>::quiet_NaN();

CIRCUIT_TEST("a command that leaves bodies nobody can save is undone as a whole") {
    Place place(bundle());
    const auto low = place.pig({8.5, 64, 8.5}), top = place.pig({9.5, 64, 8.5});
    place.people[who].player = who;
    place.people[who].avatar.emplace().position = {1, 64, 1};
    const auto bodies = place.bodies;
    const auto people = place.people;
    {
        StateWard ward(place);
        place.entity(low)->aboard.edit().seats.push_back({.creature = top});
        place.bind_vehicle(top, low);
        place.relocate_entity(top, {8.5, 65, 8.5});
        place.player(who).avatar->position = {2, 64, 2};
        (void)place.pig({4, 64, 4});
        const bool kept = ward.settle();
        require(kept, kept ? "" : place.refusals.back());
    }
    require(place.refusals.empty() && place.bodies.size() == 3 && place.vehicle_of(top) == low, "the changes stay");
    const auto seated = place.bodies;
    const auto moved = place.people;
    for (const int odd : {0, 1, 2}) {
        StateWard ward(place);
        place.entity(low)->aboard.edit().seats.clear();
        place.bind_vehicle(top, {});
        place.relocate_entity(top, {20.5, 64, 8.5});
        const auto child = place.pig({5, 64, 4});
        place.player(who).avatar->yaw = 12;
        if (odd == 0) place.entity(top)->velocity.y = nan;
        if (odd == 1) place.entity(child)->velocity.x = 1e9;
        if (odd == 2) place.player(who).avatar->living.absorption = static_cast<float>(nan);
        require(!ward.settle(), "one of them cannot be saved");
        require(place.bodies == seated && place.people == moved && place.vehicle_of(top) == low, "as before the command");
        require(place.refusals.size() == static_cast<std::size_t>(odd) + 1 &&
                place.refusals.back().contains(odd == 2 ? "player" : "pig"), place.refusals.back());
    }
    require(bodies.size() == 2 && people.size() == 1, "the scene");
}

CIRCUIT_TEST("a body that was odd before can still be mended or removed") {
    Place place(bundle());
    const auto id = place.pig({8.5, 64, 8.5});
    place.bodies.at(id).velocity.y = nan;
    {
        StateWard ward(place);
        place.entity(id)->position.x = 9;
        require(ward.settle(), "no command made it worse");
    }
    StateWard ward(place);
    place.entity(id)->velocity = {};
    require(ward.settle() && place.bodies.at(id).velocity == Vec3{}, "mended");
}

CIRCUIT_TEST("older rule sets run their commands without a judge") {
    Place place(bundle(player_rules));
    const auto id = place.pig({8.5, 64, 8.5});
    StateWard ward(place);
    place.entity(id)->velocity.y = nan;
    require(ward.settle() && place.refusals.empty() && std::isnan(place.bodies.at(id).velocity.y), "as they were released");
}
} // namespace
