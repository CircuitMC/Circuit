// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "rule_stub.hpp"
#include <array>
#include <map>
#include "../../src/gameplay/cow_breeding.hpp"
#include "../../src/gameplay/crowding.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <limits>

namespace {
using namespace circuit::gameplay;
using namespace circuit::gameplay::animal;
using circuit::test::require;

Entity mature(std::uint64_t id, double x) {
    Entity cow{EntityKind::cow};
    cow.assign_spawn_id({id});
    cow.uuid = {8, id};
    cow.position = {x, -56, 0.5};
    cow.last_tick = 24;
    cow.animal().no_gravity = false;
    cow.animal().activity.origin = CowOrigin::born;
    cow.animal().timers = {.in_love = 600};
    return cow;
}

CIRCUIT_TEST("mobile steering belongs to one mature body, active tick and persistent target") {
    const circuit::contracts::WorldShape world{-64, 384};
    auto cow = mature(1, -2.5);
    const auto target = mature(2, 3.5);
    auto& brain = cow.animal().activity;
    const auto accepts = [&](const CowSteering& state) { return matches_steering(cow, state, world); };
    CowSteering steering{cow.uuid, {}, cow.last_tick};
    require(accepts(steering) && !accepts({}), "initial state needs a bound identity");
    steering.waypoint = BlockPos{-2, -56, 0};
    require(!accepts(steering), "waypoint without a mate");
    brain.next = CowDecision::evaluate;
    brain.target = target.uuid;
    require(!accepts(steering), "retargeting invalidates old steering");
    steering.target = target.uuid;
    require(accepts(steering), "resume a valid turn");
    cow.id = {388};
    require(accepts(steering), "a changed runtime number preserves the binding");
    auto bad = steering;
    bad.owner = target.uuid;
    require(!accepts(bad), "other animal's steering");
    bad = steering;
    bad.yaw = std::numeric_limits<float>::quiet_NaN();
    require(!accepts(bad), "nonfinite angle");
    bad = steering;
    bad.waypoint->y = 320;
    require(!accepts(bad), "out of bounds waypoint");
    ++cow.last_tick;
    require(!accepts(steering), "already advanced");
    --cow.last_tick;
    cow.animal().timers = {.age = -1};
    brain.restart();
    steering = {cow.uuid, {}, cow.last_tick};
    require(!accepts(steering), "still growing");
    cow.animal().timers = {};
    cow.animal().no_gravity = true;
    brain.origin = CowOrigin::controlled;
    require(!accepts(steering), "a zero speed control stays in its own path");
}
using circuit::contracts::BundleRegistry;
using circuit::contracts::Generation;
using circuit::contracts::portal_rules;

// Include the full serialized field set, even fields outside the live
// payload, together with identity, random stream and tick counters.
bool same_record(const Entity& a, const Entity& b) {
    return static_cast<const EntityHeader&>(a) == static_cast<const EntityHeader&>(b) && a.fields() == b.fields();
}

struct Pasture final : circuit::test::rules::RuleStub {
    explicit Pasture(const circuit::contracts::VersionBundle& bundle) : RuleStub(bundle) {
        animals.emplace(EntityId{1}, mature(1, -2.5));
        auto other = mature(2, 3.5);
        other.animal().activity = {};
        other.animal().timers.no_ai = true;
        other.animal().no_gravity = true;
        animals.emplace(other.id, other);
    }
    std::map<EntityId, Entity> animals;
    int ledge{};
    BlockState surface{blocks::stone()};
    Tick at{25};
    bool blocked{}, west_only{}, loot{}, duplicate{}, open{true};
    EntityId initiator{}, partner{};
    unsigned capacity{2}, crossings{}, relocated{}, records{}, traces{};
    Tick now() const override { return at; }
    std::vector<circuit::gameplay::Presence> presences() override { return {}; }
    std::optional<circuit::gameplay::Presence> nearest_player(circuit::contracts::Vec3, double) override { return {}; }
    bool final_ids() const noexcept override { return open; }
    bool can_spawn_linked(unsigned n) const override { return n <= capacity; }
    std::int32_t game_rule(std::string_view rule) override {
        require(rule == "doMobLoot", "only the loot policy");
        return loot;
    }
    std::optional<Generation> chunk_generation(ChunkPos p) override {
        if (west_only && p.x >= 0) return {};
        return Generation{1};
    }
    BlockState load_block(BlockPos p) override {
        require(chunk_generation(circuit::contracts::chunk_of(p)).has_value(), "read only present cells");
        if (blocked && p == BlockPos{-3, -56, 0}) return blocks::stone();
        return p.y < -56 + (p.x >= 0 ? ledge : 0) ? surface : blocks::air();
    }
    std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override {
        std::vector<EntityId> ids;
        for (const auto& [id, cow] : animals) {
            if (chunk_generation(circuit::contracts::chunk_of(circuit::contracts::block_of(cow.position))))
                ids.push_back(id);
        }
        if (duplicate) ids.push_back({2});
        return ids;
    }
    const Entity* peek_entity(EntityId id) override {
        const auto it = animals.find(id);
        return it == animals.end() ? nullptr : &it->second;
    }
    Entity* entity(EntityId id) override { return &animals.at(id); }
    EntityId spawn_entity(const Entity& prototype) override {
        const EntityId id{10 + records};
        Entity added = prototype;
        added.assign_spawn_id(id);
        added.uuid = {8, id.value};
        require(animals.emplace(id, added).second, "fresh fixture identity");
        return id;
    }
    void relocate_entity(EntityId id, Vec3 target) override {
        const auto owner = [](Vec3 p) { return circuit::contracts::chunk_of(circuit::contracts::block_of(p)); };
        auto& active = animals.at(id);
        require(chunk_generation(owner(target)).has_value(), "destination already present");
        crossings += owner(active.position) != owner(target);
        ++relocated;
        active.position = target;
    }
    std::uint32_t record(TraceKind kind, BlockPos at, std::uint64_t a, std::uint64_t b, std::uint64_t c) override {
        const auto& body = animals.at({10 + records});
        require(circuit::contracts::block_of(body.position) == at, "record in the actual spawn cell");
        if (kind == TraceKind::animal_bred) {
            require(!initiator.value && !records && !traces && a != c && animals.contains({a}) && animals.contains({c}) &&
                        body.id.value == b && body.animal().activity.origin == BreedOrigin::born,
                    "the committed family names both adults before any spawn");
            initiator = {a};
            partner = {c};
            return 1;
        }
        const auto part = traces++ % 3;
        if (part == 0) {
            require(kind == TraceKind::entity_spawned && body.id.value == a && entity_payload(body) == b &&
                        static_cast<std::uint64_t>(body.kind) == c, "ordered spawn identity and payload");
        } else {
            const auto v = part == 1 ? body.position : body.velocity;
            require(kind == (part == 1 ? TraceKind::entity_spawn_position : TraceKind::entity_spawn_velocity) &&
                        circuit::contracts::double_bits(v.x) == a && circuit::contracts::double_bits(v.y) == b &&
                        circuit::contracts::double_bits(v.z) == c, "exact spawn position and final velocity");
            if (part == 2) ++records;
        }
        return traces + static_cast<unsigned>(initiator.value != 0);
    }
    CowSteering initial() {
        const auto& first = animals.at({1});
        return {first.uuid, first.animal().activity.target, first.last_tick};
    }
};

CIRCUIT_TEST("mobile entity turns cross once and publish the linked family before the next census") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        for (bool loot : {false, true}) {
            Pasture pasture(bundle);
            pasture.loot = loot;
            auto state = pasture.initial();
            for (int turn = 1; turn <= 59; ++turn, ++pasture.at) {
                const auto before = pasture.animals.at({1});
                const auto moved = advance_mobile_cow(pasture, {1}, 0, 0, state);
                require(moved && moved->observed == pasture.at, "one step per admitted turn");
                circuit::gameplay::detail::press(pasture, {1}); // as every turn ends
                state = *moved;
                const auto& cow = pasture.animals.at({1});
                require(cow.last_tick == pasture.at && cow.tick_count == unsigned(turn), "count exactly once");
                const int edge = bundle.protocol == 769 ? 33 : 32;
                require((cow.position.x >= 0) == (turn >= edge), "cross when the observed actor did");
                require(!advance_mobile_cow(pasture, {1}, 0, 0, state), "relocation cannot re-enter this tick");
                if (turn < 59) {
                    require(pasture.animals.size() == 2 && cow.animal().timers.in_love == 600 - turn &&
                                cow.animal().activity.target == pasture.animals.at({2}).uuid, "single timer and partner");
                } else {
                    require(pasture.crossings == 1 && pasture.records == (loot ? 2U : 1U) && !state.waypoint,
                            "one seam and the requested family");
                    const auto& calf = pasture.animals.at({10});
                    require(calf.position == before.position && calf.animal().timers.age == -24000 &&
                                !calf.tick_count && calf.animal().activity.origin == CowOrigin::born && calf.seeded,
                            "newborn deferred until next tick");
                    require((calf.velocity.x < 0) == (bundle.protocol == 769) && calf.velocity.y == 0,
                            "one parent push at the measured offset");
                    require(cow.animal().timers.age == 5999 && pasture.animals.at({2}).animal().timers.age == 6000 &&
                                state.target == circuit::entity::Uuid{}, "remaining parent turns");
                    if (loot) {
                        const auto& orb = pasture.animals.at({11});
                        require(orb.kind == EntityKind::experience_orb && orb.position == before.position &&
                                    orb.orb().experience >= 1 && orb.orb().experience <= 7, "ordered XP");
                    }
                }
                auto& partner = pasture.animals.at({2}).animal().timers;
                partner = tick(partner)->timers;
            }
        }
    }
}

CIRCUIT_TEST("mobile birth and steering remain unchanged when the destination or identities cannot commit") {
    Pasture pasture(**BundleRegistry::select_for_replay("java-1.21.4", portal_rules));
    pasture.loot = true;
    auto steering = pasture.initial();
    const auto refuses = [&](CowError why) {
        const auto all = pasture.animals;
        const auto moves = pasture.relocated;
        const auto failed = advance_mobile_cow(pasture, {1}, 0, 0, steering);
        require(!failed && failed.error() == why && all.size() == pasture.animals.size() && moves == pasture.relocated &&
                    !pasture.records && !pasture.traces && !pasture.initiator.value, "decline before spawning, assigning or moving");
    };
    pasture.west_only = true;
    refuses(CowError::unavailable);
    pasture.west_only = false;
    pasture.duplicate = true;
    refuses(CowError::duplicate);
    pasture.duplicate = false;
    for (int turn = 1; turn < 59; ++turn, ++pasture.at)
        steering = advance_mobile_cow(pasture, {1}, 0, 0, steering).value();
    pasture.capacity = 1;
    refuses(CowError::exhausted);
    pasture.capacity = 2;
    pasture.open = false;
    refuses(CowError::exhausted);
    pasture.open = true;
    require(advance_mobile_cow(pasture, {1}, 0, 0, steering).has_value() && pasture.records == 2,
            "same input can commit exactly once");
}

CIRCUIT_TEST("an exact mobile snapshot resumes through a rekey and a logical restart clears courtship") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    Pasture world(bundle), recovered(bundle), reopened(bundle);
    auto state = world.initial();
    for (int i = 0; i < 16; ++i, ++world.at)
        state = advance_mobile_cow(world, {1}, 0, 0, state).value();
    require(state.waypoint.has_value(), "turn in progress");
    recovered.animals = reopened.animals = world.animals;
    recovered.at = reopened.at = world.at;
    auto resumed = state;
    auto old = recovered.animals.extract({1});
    old.key() = old.mapped().id = {35};
    recovered.animals.insert(std::move(old));
    const auto fresh = advance_mobile_cow(reopened, {1}, 0, world.at - 1, state);
    require(fresh && !reopened.animals.at({1}).animal().activity.elapsed, "restart after the saved boundary");
    for (int i = 16; i < 59; ++i, ++world.at, ++recovered.at) {
        state = advance_mobile_cow(world, {1}, 0, 0, state).value();
        resumed = advance_mobile_cow(recovered, {35}, 0, 0, resumed).value();
        auto other = recovered.animals.at({35});
        other.id = {1};
        require(same_record(other, world.animals.at({1})) && state == resumed && recovered.records == world.records,
                "renew local identity but preserve orientation and decision intervals");
    }
    require(recovered.records == 1 && same_record(recovered.animals.at({10}), world.animals.at({10})), "same birth");
    Pasture legacy(**BundleRegistry::select_for_replay("java-1.21.8", circuit::contracts::player_rules));
    const auto rejected = advance_mobile_cow(legacy, {1}, 0, 0, legacy.initial());
    require(!rejected && rejected.error() == CowError::unsupported, "no activation of the previous rules");
}

CIRCUIT_TEST("stored steering and actor order reproduce a pair through the same entity entry") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        Pasture herd(bundle);
        auto& a = herd.animals.at({1});
        auto& b = herd.animals.at({2});
        a = mature(1, -0.5);
        b = mature(2, 1.5);
        a.animal().activity.origin = b.animal().activity.origin = CowOrigin::mobile;
        for (int i = 1; i <= 58; ++i, ++herd.at) {
            const auto before = b;
            require(advance_cow(herd, a.id, 0, 0).has_value(), "first adult");
            circuit::gameplay::detail::press(herd, a.id);
            require(b.last_tick == before.last_tick && b.animal() == before.animal() &&
                    b.tick_count == before.tick_count && b.position == before.position, "no borrowed peer turn");
            if (i == 11)
                require((b.velocity.x > 0) == (bundle.protocol == 772), "contact before peer movement");
            require(advance_cow(herd, b.id, 1, 0).has_value(), "second adult");
            circuit::gameplay::detail::press(herd, b.id);
            require(!advance_cow(herd, a.id, 0, 0) && a.tick_count == unsigned(i) && b.tick_count == unsigned(i),
                    "one opening slot per actor");
            if (i == 6)
                require(a.animal().activity.waypoint_code && b.animal().activity.waypoint_code,
                        "pending legs belong to the two bodies");
            if (i < 58) require(!herd.records && !herd.initiator.value, "no early calf or feedback");
        }
        require(herd.records == 1 && herd.initiator == b.id && herd.partner == a.id &&
                a.animal().timers.age == 6000 && b.animal().timers.age == 5999 &&
                herd.animals.at({10}).position == b.position, "one birth at the second parent");
    }
}

CIRCUIT_TEST("a walking adult outside loaded support can neither generate terrain nor lose a timer") {
    Pasture herd(**BundleRegistry::select_for_replay("java-1.21.8", portal_rules));
    auto& cow = herd.animals.at({1});
    cow.animal().activity.origin = CowOrigin::mobile;
    for (int t = 0; t < 6; ++t, ++herd.at)
        require(advance_cow(herd, cow.id, 0, 0).has_value(), "active stored route");
    const auto before = cow;
    require(before.animal().activity.waypoint_code && before.velocity.x > 0, "in motion");
    herd.west_only = true;
    require(!can_place_mobile_cow(herd, {-0.125, -56, 0.5}) && can_place_mobile_cow(herd, {-0.5, -56, 0.5}),
            "whole body support on the seam");
    require(advance_cow(herd, cow.id, 0, 0).has_value() && cow.position.x > before.position.x &&
            cow.velocity.x < before.velocity.x && !cow.animal().activity.waypoint_code &&
            cow.animal().activity.target == circuit::entity::Uuid{} &&
            cow.animal().timers.in_love == before.animal().timers.in_love - 1, "lost target coasts once");
    cow.position.x = -0.5;
    cow.velocity.x = 0.25;
    const auto previous = cow;
    ++herd.at;
    require(advance_cow(herd, cow.id, 0, 0).has_value() && cow.position == previous.position &&
            cow.velocity == previous.velocity && cow.animal().timers.in_love == previous.animal().timers.in_love - 1,
            "no movement into an unavailable footprint");
}

CIRCUIT_TEST("an active walking cow never substitutes a zero-speed adult and cannot bypass birth preflight") {
    Pasture herd(**BundleRegistry::select_for_replay("java-1.21.4", portal_rules));
    auto& cow = herd.animals.at({1});
    auto& peer = herd.animals.at({2});
    cow.animal().activity.origin = CowOrigin::mobile;
    peer.animal().activity.origin = CowOrigin::controlled;
    peer.animal().timers.no_ai = false;
    require(advance_cow(herd, cow.id, 0, 0).has_value() && advance_cow(herd, peer.id, 1, 0).has_value() &&
            cow.animal().activity.target == circuit::entity::Uuid{} &&
            peer.animal().activity.target == circuit::entity::Uuid{}, "no mixed pursuit in either direction");
    peer.animal().activity = {};
    peer.animal().timers.no_ai = true;
    herd.loot = true;
    for (int i = 0; i < 59; ++i) {
        ++herd.at;
        require(advance_cow(herd, cow.id, 0, 0).has_value() && !herd.records, "new courtship");
    }
    const auto a = cow;
    const auto b = peer;
    ++herd.at;
    herd.capacity = 1;
    const auto failed = advance_cow(herd, cow.id, 0, 0);
    require(!failed && failed.error() == CowError::exhausted && !herd.records &&
            same_record(cow, a) && same_record(peer, b), "no state changed on reservation failure");
    herd.capacity = 2;
    require(advance_cow(herd, cow.id, 0, 0).has_value() && herd.records == 2, "retry one birth");
}


CIRCUIT_TEST("the walking turn rejects older histories before changing any timers") {
    Pasture herd(**BundleRegistry::select_for_replay("java-1.21.8", circuit::contracts::player_rules));
    auto& cow = herd.animals.at({1});
    cow.animal().activity.origin = CowOrigin::mobile;
    const auto before = cow;
    const auto rejected = advance_cow(herd, cow.id, 0, 0);
    require(!rejected && rejected.error() == CowError::unsupported && same_record(cow, before),
            "no idle fallback for earlier rules");
}

CIRCUIT_TEST("a walking cow can crest one step and descend three to the same stationary mate") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int delta : {1, 2, -1, -2, -3, -4}) {
        Pasture pasture(**BundleRegistry::select_for_replay(game, portal_rules));
        pasture.ledge = delta;
        auto& self = pasture.animals.at({1});
        auto& mate = pasture.animals.at({2});
        self.animal().activity.origin = CowOrigin::mobile;
        mate.position.y += delta;
        const bool reachable = delta >= -3 && delta <= 1;
        bool airborne = false;
        for (int i = 1; i <= 59; ++i, ++pasture.at) {
            const auto result = advance_cow(pasture, self.id, 0, 0);
            require(result.has_value() && self.tick_count == unsigned(i), "one turn on the ledge");
            require(valid_cow_activity(self, self.animal()), "persistable steering");
            if (i < 59 || !reachable) require(!pasture.records, "no unsupported birth");
            if (self.position.y != std::floor(self.position.y)) {
                airborne = true;
                require(!self.on_ground && !self.animal().activity.waypoint_code, "no level waypoint in flight");
            }
        }
        require(airborne == reachable && pasture.crossings == unsigned(reachable), "one supported crossing");
        if (reachable) {
            require(self.on_ground && self.position.y == mate.position.y && self.fall_distance == 0 &&
                    pasture.records == 1 && pasture.animals.at({10}).position.y == mate.position.y &&
                    self.animal().timers.age == 5999 && mate.animal().timers.age == 6000, "birth after landing");
        } else require(self.position.y == -56 && self.position.x < 0, "blocked by height");
    }
}

CIRCUIT_TEST("a walking cow whose mate leaves in midair still reaches a loaded landing") {
    for (int delta : {1, -3}) {
        Pasture pasture(**BundleRegistry::select_for_replay("java-1.21.8", portal_rules));
        pasture.ledge = delta;
        auto& self = pasture.animals.at({1});
        self.animal().activity.origin = CowOrigin::mobile;
        pasture.animals.at({2}).position.y += delta;
        bool lost = false;
        for (int i = 1; i <= 64; ++i, ++pasture.at) {
            if (!lost && self.position.y != std::floor(self.position.y) && self.velocity.y < 0) {
                pasture.animals.erase({2});
                lost = true;
            }
            require(advance_cow(pasture, self.id, 0, 0).has_value(), "single active turn");
            if (lost)
                require(self.animal().activity.target == circuit::entity::Uuid{} && !pasture.records,
                        "no continued courtship with the missing body");
        }
        require(lost && self.position.y == -56 + delta && self.on_ground && self.fall_distance == 0,
                "landing without a destination");
    }
}

CIRCUIT_TEST("a walking cow blocked by a new solid cannot enter a missing landing column") {
    Pasture pasture(**BundleRegistry::select_for_replay("java-1.21.8", portal_rules));
    pasture.ledge = 1;
    auto& cow = pasture.animals.at({1});
    cow.animal().activity.origin = CowOrigin::mobile;
    pasture.animals.at({2}).position.y += 1;
    pasture.blocked = true;
    const auto start = cow.position;
    require(advance_cow(pasture, cow.id, 0, 0).has_value() && cow.position.y == start.y && cow.position.x < 0 &&
            cow.animal().timers.in_love == 599 && !pasture.records, "the adult stays on its floor beside the solid");
    pasture.blocked = false;
    ++pasture.at;
    for (int i = 1; i <= 44 && cow.position.y == start.y; ++i, ++pasture.at)
        require(advance_cow(pasture, cow.id, 0, 0).has_value(), "taking off");
    require(cow.position.y > start.y && cow.position.x < 0, "flight begins before the border");
    pasture.west_only = true;
    const auto before = cow;
    require(advance_cow(pasture, cow.id, 0, 0).has_value() &&
            cow.animal().timers.in_love == before.animal().timers.in_love - 1 && cow.position.x < 0 &&
            cow.animal().activity.target == circuit::entity::Uuid{} && !pasture.records,
            "no hidden block read, implicit load or stale navigation");
}

CIRCUIT_TEST("a walking cow needs a dry default state under every corner") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pasture pasture(**BundleRegistry::select_for_replay(game, portal_rules));
        const auto soil = [&](std::string_view name, std::vector<registry::Property> properties = {}) {
            const auto id = registry::find_block(pasture.bundle().schema.content_release, name).value();
            return BlockState::registered(registry::state_of(id, properties).value());
        };
        constexpr Vec3 across{-0.2, -56, 0.5};
        for (auto dry : {blocks::stone(), blocks::glass(), soil("dirt"), soil("grass_block", {{"snowy", "false"}})}) {
            pasture.surface = dry;
            require(can_place_mobile_cow(pasture, across), "both columns ready");
            pasture.west_only = true;
            require(!can_place_mobile_cow(pasture, across), "no implicit terrain at a seam");
            pasture.west_only = false;
        }
        for (auto other : {soil("grass_block", {{"snowy", "true"}}), soil("mycelium"), soil("packed_ice"),
                           soil("snow"), soil("oak_slab"), blocks::air()}) {
            pasture.surface = other;
            require(!can_place_mobile_cow(pasture, across), "partial or unmeasured surface");
        }
    }
}


CIRCUIT_TEST("a failed third reservation leaves the parents, egg timer, identities and traces untouched") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        Pasture flock(**BundleRegistry::select_for_replay(release, portal_rules));
        flock.loot = true;
        auto& hen = flock.animals.at({1});
        auto& mate = flock.animals.at({2});
        hen.set_kind(EntityKind::chicken);
        mate.set_kind(EntityKind::chicken);
        hen.position = {-0.5, -56, 0.5};
        mate.position = {1.5, -56, 0.5};
        hen.animal().no_gravity = mate.animal().no_gravity = true;
        hen.animal().timers = {0, 500, 1, false};
        mate.animal().timers = {0, 500, 25, true};
        hen.animal().activity = {mate.uuid, BreedOrigin::controlled, BreedDecision::evaluate, 57};
        hen.last_tick = flock.at - 1;
        const auto a = hen;
        const auto b = mate;
        for (unsigned n : {1U, 2U}) {
            flock.capacity = n;
            auto proposal = advance_breeding(flock, hen.id, 0, 0);
            require(!proposal && proposal.error() == CowError::exhausted && !flock.records && !flock.traces &&
                    !flock.initiator.value &&
                    flock.animals.size() == 2 && same_record(hen, a) && same_record(mate, b), "no partial family");
        }
        flock.capacity = 3;
        require(advance_breeding(flock, hen.id, 0, 0).has_value() && flock.records == 3 &&
                flock.initiator == hen.id && flock.partner == mate.id &&
                flock.animals.at({10}).kind == EntityKind::chicken &&
                flock.animals.at({11}).kind == EntityKind::experience_orb &&
                flock.animals.at({12}).item().stack == ItemStack{items::egg, 1}, "retry in the same turn");
    }
}
} // namespace
