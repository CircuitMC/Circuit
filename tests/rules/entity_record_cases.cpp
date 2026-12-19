// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/gameplay/internal.hpp"
#include "rule_stub.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/gameplay/bow.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/wool.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <string_view>

namespace {
using namespace circuit::gameplay;
using circuit::test::require;

Entity of(EntityKind kind) {
    Entity e;
    e.id = circuit::contracts::EntityId{1};
    e.set_kind(kind);
    switch (kind) {
    case EntityKind::item: e.item().stack = {items::stone, 3}; break;
    case EntityKind::falling_block: e.falling().carried = blocks::stone(); break;
    case EntityKind::primed_tnt: e.tnt().fuse = 80; break;
    case EntityKind::experience_orb: e.orb().experience = 7; break;
    case EntityKind::boat: e.boat().variant = 2; e.boat().status = 1; break;
    case EntityKind::minecart: e.minecart().yaw = 90.0f; break;
    case EntityKind::endermite:
        e.seeded = true;
        e.endermite().lifetime = 51;
        break;
    case EntityKind::ender_pearl:
        e.seeded = true;
        e.ender_pearl().thrown = SnowballThrow{{17, 23}};
        break;
    case EntityKind::splash:
        e.seeded = true;
        e.splash().thrown = SnowballThrow{{17, 23}, 0, 0, false, {items::splash_potion, 1}};
        break;
    case EntityKind::experience_bottle:
        e.seeded = true;
        e.experience_bottle().thrown = SnowballThrow{{17, 23}};
        break;
    case EntityKind::egg:
        e.seeded = true;
        e.egg().thrown = SnowballThrow{{17, 23}};
        break;
    case EntityKind::arrow: e.arrow().life = 20; e.arrow().fire = 100; break;
    case EntityKind::chicken: case EntityKind::cow: case EntityKind::sheep: case EntityKind::pig:
        e.seeded = true;
        e.animal().timers.no_ai = e.animal().no_gravity = true;
        if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 0;
        break;
    default: break;
    }
    return e;
}



CIRCUIT_TEST("an executor without a block entity creation contract cannot admit new cages") {
    const auto& b = **circuit::contracts::BundleRegistry::select_for_replay("java-1.21.8", circuit::contracts::portal_rules);
    const circuit::test::rules::RuleStub inactive(b);
    require(!inactive.available_block_entity_order(), "no optimistic placement without an order");
}

CIRCUIT_TEST("spawner animals are independent of the ambient generation option and keep their species") {
    using animal::BreedOrigin;
    for (const auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::chicken, EntityKind::pig}) {
        auto adult = of(kind);
        auto& p = adult.animal();
        p.no_gravity = p.timers.no_ai = false;
        const bool cow = kind == EntityKind::cow;
        p.activity.origin = cow ? BreedOrigin::cage_cow : BreedOrigin::cage_flock;
        require(p.activity.walking() && !p.activity.wild() && p.activity.from_spawner() &&
                !entity_payload_fault(adult), "configured cage origin");
        p.activity.origin = cow ? BreedOrigin::cage_flock : BreedOrigin::cage_cow;
        require(entity_payload_fault(adult).has_value(), "wrong species");
    }
}

CIRCUIT_TEST("the configured cage clock is simulated state and cannot coexist with opaque data") {
    using namespace circuit::contracts;
    WorldDump state;
    auto& be = state.level(DimensionId::overworld).block_entities.emplace_back().second;
    be.kind = BlockType::other;
    const auto inert = digest(state);
    be.spawner = PassiveSpawner{AnimalSpecies::cow};
    const auto initial = digest(state);
    --be.spawner->delay;
    require(be.valid_spawner() && inert != initial && initial != digest(state), "clock contributes to the digest");
    be.saved = Blob(std::vector<std::byte>{std::byte{0}});
    require(!be.valid_spawner(), "cannot discard saved data");
    be.saved = {};
    be.kind = BlockType::hopper;
    require(!be.valid_spawner(), "wrong block entity");
}

CIRCUIT_TEST("natural adults retain an origin separate from commanded and bred animals") {
    using animal::BreedOrigin;
    for (auto species : {EntityKind::cow, EntityKind::chicken, EntityKind::sheep, EntityKind::pig}) {
        auto body = of(species);
        auto& p = body.animal();
        const bool cow = species == EntityKind::cow;
        p.activity.origin = cow ? BreedOrigin::wild_cow : BreedOrigin::wild_flock;
        require(p.activity.walking() && p.activity.wild(), "a natural group has walking adults");
        require(entity_payload_fault(body).has_value(), "stationary flags cannot be reused");
        p.no_gravity = p.timers.no_ai = false;
        require(!entity_payload_fault(body) && !body.has_active_kind(), "only in a versioned overworld");
        WorldDump state;
        auto& saved = state.level(circuit::contracts::DimensionId::overworld).entities.emplace_back(body);
        const auto before = digest(state);
        saved.animal().activity.origin = cow ? BreedOrigin::mobile : BreedOrigin::walking_flock;
        require(!saved.animal().activity.wild() && digest(state) != before, "origin participates in replay");
        p.timers.age = -1;
        require(entity_payload_fault(body).has_value(), "no young natural adult");
        p.timers.age = 0;
        p.activity.origin = cow ? BreedOrigin::wild_flock : BreedOrigin::wild_cow;
        require(entity_payload_fault(body).has_value(), "no cross-species origin");
    }
}

CIRCUIT_TEST("only an active sheep can retain the intermediate grazing clock") {
    auto sheep = of(EntityKind::sheep);
    auto& p = sheep.animal();
    p.timers.grazing = 39;
    require(entity_payload_fault(sheep).has_value(), "NoAI cannot start grazing");
    p.timers.no_ai = false;
    p.activity.origin = animal::BreedOrigin::controlled;
    p.activity.next = animal::BreedDecision::skip;
    require(!entity_payload_fault(sheep), "first residual turn");
    WorldDump state;
    auto& subject = state.level(circuit::contracts::DimensionId::overworld).entities.emplace_back(sheep);
    const auto before = digest(state);
    subject.animal().timers.grazing = 1;
    require(!entity_payload_fault(subject) && digest(state) != before, "a distinct final turn");
    p.timers.grazing = 40;
    require(entity_payload_fault(sheep).has_value(), "reject impossible remaining time");
    p.timers.grazing = 1;
    p.activity.next = animal::BreedDecision::opening;
    require(entity_payload_fault(sheep).has_value(), "a pending bite follows a decision");
    for (auto kind : {EntityKind::pig, EntityKind::cow, EntityKind::chicken}) {
        auto other = of(kind);
        auto& body = other.animal();
        body.timers.no_ai = false;
        body.activity.origin = animal::BreedOrigin::controlled;
        body.activity.next = animal::BreedDecision::evaluate;
        require(!entity_payload_fault(other), "a supported actor");
        body.timers.grazing = 2;
        require(entity_payload_fault(other).has_value(), "no grazing on other species");
    }
}

CIRCUIT_TEST("sheep preserve all sixteen coat colors independently of shearing and juvenile age") {
    using namespace circuit::contracts;
    auto original = of(EntityKind::sheep);
    WorldDump dump;
    auto& body = dump.level(DimensionId::overworld).entities.emplace_back(original);
    const auto white = digest(dump);
    for (std::uint8_t i = 0; i < 16; ++i) {
        auto sheep = original;
        sheep.animal().wool_color = i;
        require(!entity_payload_fault(sheep) && sheep.has_active_kind(portal_rules) &&
                sheep.has_active_kind(player_rules) == !i && !sheep.has_active_kind(), "color eligibility");
        body = sheep;
        require((digest(dump) == white) == !i && (body == original) == !i, "nonwhite digest");
        const auto intact = digest(dump);
        body.animal().sheared = true;
        require(!entity_payload_fault(body) && digest(dump) != intact &&
                sheep.restore_fields(body.kind, body.fields()) && sheep == body, "a cut coat still has a color");
        body.animal().sheared = false;
        body.animal().timers.age = -100;
        require(!entity_payload_fault(body) && body.animal().wool_color == i, "lamb");
        const auto wool_item = wool::items_by_color[i], dye = wool::dyes_by_color[i];
        require(wool::dye_color(dye) == i && !wool::dye_color(wool_item) &&
                wool::one_piece(pack_stack({wool_item, 1})) && !wool::one_piece(pack_stack({wool_item, 2})) &&
                !wool::one_piece(pack_stack({dye, 1})), "one ordinary wool item");
    }
    for (auto kind : {EntityKind::pig, EntityKind::cow, EntityKind::chicken, EntityKind::sheep}) {
        auto invalid = of(kind);
        invalid.animal().wool_color = kind == EntityKind::sheep ? 16 : 1;
        require(entity_payload_fault(invalid).has_value() && !original.restore_fields(kind, invalid.fields()),
                "only a sheep can carry a valid color");
    }
}

CIRCUIT_TEST("only an adult sheep can carry a sheared coat and only v15 can restore one") {
    auto sheep = of(EntityKind::sheep);
    auto& p = sheep.animal();
    p.sheared = true;
    require(!entity_payload_fault(sheep) && sheep.has_active_kind(circuit::contracts::portal_rules) &&
            !sheep.has_active_kind(circuit::contracts::player_rules) && !sheep.has_active_kind(),
            "a stored coat must not enter legacy rules or unversioned projections");
    Entity restored = of(EntityKind::sheep);
    require(restored != sheep && restored.restore_fields(sheep.kind, sheep.fields()) && restored == sheep,
            "field projection preserves the coat");
    WorldDump state;
    auto& body = state.level(circuit::contracts::DimensionId::overworld).entities.emplace_back(sheep);
    const auto cut = digest(state);
    body.animal().sheared = false;
    require(digest(state) != cut, "coat contributes to the digest");
    p.timers.age = 33;
    require(!entity_payload_fault(sheep), "a breeding cooldown is still adult");
    p.timers.age = -1;
    require(entity_payload_fault(sheep).has_value(), "a lamb cannot enter the sheared profile");
    for (auto kind : {EntityKind::pig, EntityKind::cow, EntityKind::chicken}) {
        auto other = of(kind);
        other.animal().sheared = true;
        require(entity_payload_fault(other).has_value() && !restored.restore_fields(kind, other.fields()),
                "no foreign coat on another species");
    }
}

CIRCUIT_TEST("food pursuit preserves stopping time and steering independently of mate and love state") {
    auto e = of(EntityKind::pig);
    auto& p = e.animal();
    p.food_follow.active = true;
    require(entity_payload_fault(e).has_value(), "stationary animals cannot follow");
    p.timers.no_ai = p.no_gravity = false;
    p.activity.origin = animal::BreedOrigin::walking_flock;
    require(entity_payload_fault(e).has_value(), "opening has no previous decision");
    p.activity.next = animal::BreedDecision::skip;
    for (auto f : {FoodFollow{true, 0, 9}, {true, 0, 0}, {false, 99, 0}, {false, 1, 0}}) {
        p.food_follow = f;
        auto copy = of(EntityKind::pig);
        require(!entity_payload_fault(e) && copy.restore_fields(e.kind, e.fields()) && copy == e,
                "independent pursuit record");
        auto sheep = of(EntityKind::sheep);
        sheep.animal() = p;
        require(!entity_payload_fault(sheep), "a sheep can follow food with the shared walking profile");
        sheep.animal().activity.origin = animal::BreedOrigin::mobile;
        require(entity_payload_fault(sheep).has_value(), "food pursuit does not authorize a cattle profile");
        auto hen = of(EntityKind::chicken);
        hen.animal() = p;
        require(entity_payload_fault(hen).has_value(), "food pursuit cannot substitute for the egg timer");
    }
    for (auto f : {FoodFollow{true, 0, 10}, {false, 0, 1}, {false, 100, 0}, {true, 1, 0}}) {
        p.food_follow = f;
        require(entity_payload_fault(e).has_value(), "invalid steering or contradictory stop state");
    }
    p.food_follow = {true, 0, 1};
    p.activity.target = {1, 2};
    require(entity_payload_fault(e).has_value(), "a mate and a food route cannot own motion together");
    p.activity.cancel();
    e.position.y = 1.5;
    require(entity_payload_fault(e).has_value(), "no saved ground route in flight");
    e.position.y = 1;
    WorldDump state;
    auto& follow = state.level(circuit::contracts::DimensionId::overworld).entities.emplace_back(e).animal().food_follow;
    const auto first = digest(state);
    follow.waypoint = 2;
    require(first != digest(state), "route changes digest");
    follow = {false, 2, 0};
    const auto stopped = digest(state);
    --follow.cooldown;
    require(stopped != first && stopped != digest(state), "restart boundary changes digest");
}

CIRCUIT_TEST("breeding damage and death preserve each species limit and the observer-independent state") {
    for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::chicken}) {
        auto e = of(kind);
        const auto hp = static_cast<std::uint8_t>(kind == EntityKind::cow ? 10 : kind == EntityKind::sheep ? 8 : 4);
        e.animal().injury = {hp, 9, 1};
        require(entity_payload_fault(e).has_value(), "stationary records do not carry void damage");
        e.animal().timers.no_ai = e.animal().no_gravity = false;
        e.animal().activity.origin = animal::BreedOrigin::born;
        require(!entity_payload_fault(e), "the lethal hit begins the first of twenty turns");
        auto copy = e;
        copy.animal().injury = {};
        require(copy.restore_fields(kind, e.fields()) && e == copy, "record projection");
        WorldDump state;
        auto& life = state.level(circuit::contracts::DimensionId::overworld).entities.emplace_back(e).animal().injury;
        const auto first = digest(state);
        life = {hp, 0, 18};
        const auto later = digest(state);
        life.death_time = 19;
        require(later != first && digest(state) != later, "last visible turn is distinct");
        for (AnimalInjury bad : {AnimalInjury{0, 1, 0}, {1, 1, 0}, {hp, 0, 0}, {hp, 10, 1}, {hp, 9, 2},
                                 {hp, 0, 20}, {99, 9, 1}}) {
            copy.animal().injury = bad;
            require(entity_payload_fault(copy).has_value() && !e.restore_fields(kind, copy.fields()),
                    "invalid injury rejected before mutation");
        }
        require(e.animal().injury == AnimalInjury{hp, 9, 1}, "retain all fields after rejection");
    }
}

CIRCUIT_TEST("a burning animal retains a signed short timer independently of its injury") {
    for (auto kind : {EntityKind::cow, EntityKind::chicken, EntityKind::sheep, EntityKind::pig}) {
        auto e = of(kind);
        auto& p = e.animal();
        p.timers.arrow_fire = 100;
        auto copy = of(kind);
        require(!entity_payload_fault(e) && copy.restore_fields(kind, e.fields()) && copy == e,
                "external ignition does not create a stationary injury");
        p.timers.no_ai = p.no_gravity = false;
        p.activity.origin = animal::BreedOrigin::born;
        p.timers.arrow_fire = 101;
        require(!entity_payload_fault(e) && copy.restore_fields(kind, e.fields()) && copy == e,
                "an uninjured mobile animal can exceed the arrow timer");
        p.injury = {3, 10, 0, false, 3};
        p.timers.arrow_fire = 32767;
        require(!entity_payload_fault(e) && copy.restore_fields(kind, e.fields()) && copy == e, "projection");
        p.timers.arrow_fire = 32768;
        require(entity_payload_fault(e).has_value() && !copy.restore_fields(kind, e.fields()) &&
                copy.animal().timers.arrow_fire == 32767, "reject overflow without changing the prior body");
        WorldDump state;
        auto& left = state.level(circuit::contracts::DimensionId::overworld).entities.emplace_back(copy).animal().timers.arrow_fire;
        const auto previous = digest(state);
        --left;
        require(previous != digest(state), "the timer participates in the digest");
    }
}

CIRCUIT_TEST("animal health and prior hit preserve exact fractions without aliasing a different payload") {
    using circuit::contracts::encode_animal_health;
    using circuit::contracts::read_animal_health;
    for (float hp : {0.f, 1.f, 1.25f, 4.f, 8.79232f, 9.792f, 10.f}) {
        const auto code = encode_animal_health(hp);
        require(read_animal_health(code) == hp && code >> 32 == (hp != std::floor(hp)), "canonical trace");
    }
    for (auto bits : std::array<std::uint64_t, 6>{11, 1ULL << 32, 0x13f800000ULL, 0x17fc00000ULL,
                                                  0x180000000ULL, 0x23fc00000ULL})
        require(!read_animal_health(bits), "malformed trace health");
    for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::chicken, EntityKind::pig}) {
        auto e = of(kind);
        const auto original = e;
        const float limit = static_cast<float>(AnimalInjury::maximum(kind));
        const float weak = .208f;
        e.animal().injury.hurt_time = 10;
        require(e.set_animal_health(limit - weak, weak) && e.animal_health() == limit - weak &&
                e.animal_last_hit() == weak && !entity_payload_fault(e), "loss smaller than one");
        const auto copy = e;
        auto clone = of(kind);
        require(clone.restore_fields(kind, copy.fields()) && clone == copy, "exact health projection");
        for (float bad : {-0.f, -1.f, limit + 1, std::numeric_limits<float>::quiet_NaN(),
                          std::numeric_limits<float>::infinity()}) {
            require(!e.set_animal_health(bad, weak) && !e.set_animal_health(limit - weak, bad) &&
                    e == copy && !read_animal_health(encode_animal_health(bad == limit + 1 ? 11.f : bad)),
                    "reject invalid health before mutation");
        }
        for (float bad : {-0.f, -1.f, 1.f, limit, .25f, std::numeric_limits<float>::quiet_NaN()}) {
            auto fields = copy.fields();
            fields.animal_fractions.remaining = bad;
            require(!e.restore_fields(kind, fields) && e == copy, "invalid or mismatched projection");
        }
        auto item = of(EntityKind::item);
        auto f = item.fields();
        f.animal_fractions.remaining = -0.f;
        require(!item.restore_fields(item.kind, f), "do not discard a foreign negative zero");
        require(e.set_animal_health(limit - .3f, .3f) && e != clone && e.animal().injury == clone.animal().injury &&
                clone == copy && clone.animal_last_hit() == weak, "same coarse fields, different values");
        require(e.set_animal_health(std::numeric_limits<float>::min(), .3f) &&
                !e.animal().injury.dead(kind) && !entity_payload_fault(e), "positive health never aliases death");
        require(e.set_animal_health(limit, weak) && !e.animal_fractions().remaining &&
                e.animal_last_hit() == weak && !entity_payload_fault(e), "healing during protection");
        e.animal().injury.hurt_time = 0;
        require(e.set_animal_health(limit, 0) && !e.animal_fractions().present() && e == original,
                "whole values release the extended data");
        e = copy;
        e.set_kind(EntityKind::item);
        require(!e.animal_fractions().present() && !e.set_animal_health(2, .25f), "retag clears exact data");
    }
}

CIRCUIT_TEST("only a validated fixed arrow wound may retain motion in the new rule set") {
    for (auto kind : {EntityKind::cow, EntityKind::chicken, EntityKind::sheep, EntityKind::pig}) {
        for (bool ai : {false, true}) {
            auto e = of(kind);
            auto& p = e.animal();
            if (ai) {
                p.activity.origin = animal::BreedOrigin::controlled;
                p.timers.no_ai = false;
            }
            e.velocity.x = 0.4f;
            require(entity_payload_fault(e).has_value(), "no velocity on an uninjured fixed animal");
            p.injury = {3, 10, 0, false, 3};
            p.timers.arrow_fire = 100;
            require(!entity_payload_fault(e) && !e.has_active_kind(circuit::contracts::player_rules) &&
                    !e.has_active_kind(), "a fixed arrow victim needs v15");
            auto copy = of(kind);
            require(copy.restore_fields(kind, e.fields()), "a complete wound is representable");
            e.velocity.y = std::numeric_limits<double>::infinity();
            require(entity_payload_fault(e).has_value(), "finite velocity only");
            e.velocity = {};
            p.injury = {};
            require(!entity_payload_fault(e) && copy.restore_fields(kind, e.fields()) && !copy.animal().injury.active(),
                    "fire can outlive the wound");
            e.velocity.y = .25;
            require(entity_payload_fault(e).has_value(), "fire alone cannot authorize motion");
            e.velocity = {};
            p.injury = {3, 10, 0, false, 4};
            require(entity_payload_fault(e).has_value(), "no excess loss");
            p.injury = {2, 10, 0, true};
            require(entity_payload_fault(e).has_value(), "no landing on either fixed profile");
        }
    }
}

CIRCUIT_TEST("an arrow wound preserves its effective loss independently of accumulated damage") {
    static_assert(sizeof(AnimalInjury) == 4);
    for (auto kind : {EntityKind::cow, EntityKind::chicken, EntityKind::sheep, EntityKind::pig}) {
        auto e = of(kind);
        auto& p = e.animal();
        p.injury = {3, 10, 0, true};
        require(entity_payload_fault(e).has_value(), "a stationary source cannot borrow a landing record");
        p.injury = {3, 10, 0, false, 2};
        p.timers.no_ai = p.no_gravity = false;
        p.activity.origin = animal::BreedOrigin::born;
        require(!entity_payload_fault(e), "a second shot can add to an earlier wound");
        auto copy = of(kind);
        require(copy.restore_fields(kind, e.fields()) && copy == e, "projection");
        for (AnimalInjury bad : {AnimalInjury{0, 0, 0, false, 1}, {1, 10, 0, true, 1},
                                 {1, 10, 0, false, 2}, {2, 11, 0, false, 2}}) {
            copy.animal().injury = bad;
            require(entity_payload_fault(copy).has_value() && !e.restore_fields(kind, copy.fields()),
                    "conflicting, excessive or impossible wound");
        }
        WorldDump state;
        auto& wound = state.level(circuit::contracts::DimensionId::overworld).entities.emplace_back(e).animal().injury;
        const auto previous = digest(state);
        wound.arrow_damage = 1;
        require(previous != digest(state), "the retained loss participates in the digest");
    }
}

CIRCUIT_TEST("a stronger fatal shot retains the first hurt clock until it expires") {
    require(AnimalInjury{10, 7, 0, false, 6}.valid(EntityKind::cow) &&
            AnimalInjury{10, 0, 7, false, 6}.valid(EntityKind::cow), "an interrupted countdown");
    require(!AnimalInjury{10, 0, 0, false, 6}.valid(EntityKind::cow) &&
            !AnimalInjury{10, 9, 2, false, 6}.valid(EntityKind::cow) &&
            !AnimalInjury{10, 7, 0, true}.valid(EntityKind::cow), "impossible or non-arrow countdown");
}

CIRCUIT_TEST("a landing can remove one point or exhaust all health before the death clock starts") {
    static_assert(sizeof(AnimalInjury) == 4);
    for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig}) {
        auto e = of(kind);
        auto& p = e.animal();
        p.injury = {1, 10, 0, true};
        require(entity_payload_fault(e).has_value(), "not a stationary record");
        p.timers.no_ai = p.no_gravity = false;
        p.activity.origin = animal::BreedOrigin::born;
        require(!entity_payload_fault(e), "a healthy survivor can have an odd loss");
        const auto hp = static_cast<std::uint8_t>(AnimalInjury::maximum(kind));
        p.injury.damage = hp;
        require(!entity_payload_fault(e) && p.injury.dead(kind), "an impact starts at death time zero");
        auto copy = of(kind);
        require(copy.restore_fields(kind, e.fields()) && copy == e, "retain that boundary in projections");
        for (AnimalInjury bad : {AnimalInjury{0, 0, 0, true}, {1, 11, 0, true}, {1, 10, 1, true},
                                 {hp, 9, 0, true}, {hp, 10, 1, true}, {hp, 0, 20, true}, {hp, 10, 0}}) {
            copy.animal().injury = bad;
            require(entity_payload_fault(copy).has_value() && !e.restore_fields(kind, copy.fields()),
                    "reject a corrupt source or countdown before mutation");
        }
        WorldDump state;
        auto& wound = state.level(circuit::contracts::DimensionId::overworld).entities.emplace_back(e).animal().injury;
        wound = {4, 0, 0};
        const auto earlier = digest(state);
        wound.landed = true;
        require(!wound.dead(kind) && earlier != digest(state), "a four-point impact keeps its provenance");
    }
    require(!AnimalInjury{1, 10, 0, true}.valid(EntityKind::chicken), "flight does not store landing damage");
}

CIRCUIT_TEST("an item pickup recipient survives copies without changing other items or legacy inactive fields") {
    using namespace circuit::contracts;
    const PlayerKey first{11, 42}, next{23, 16};
    auto loose = of(EntityKind::item);
    auto held = loose;
    require(!loose.item_owner() && !held.set_item_owner(PlayerKey{}) && held == loose, "reject an empty UUID");
    require(held.set_item_owner(first) && held.item_owner() == first && held != loose, "restriction participates in equality");
    require(held.has_active_kind(portal_rules) && !held.has_active_kind(player_rules) && !held.has_active_kind(),
            "a prior ruleset cannot lose the recipient");
    auto copy = held;
    require(copy.set_item_owner(next) && copy.item_owner() == next && copy != held && held.item_owner() == first,
            "changes leave shared copies intact");
    auto fields = held.fields();
    fields.last_dy = -0.;
    fields.yaw = -0.f;
    require(copy.restore_fields(EntityKind::item, fields) && copy.item_owner() == first &&
            std::signbit(copy.saved_last_dy()) && std::signbit(copy.saved_yaw()), "round trip both extensions");
    require(copy.set_item_owner({}) && !copy.item_owner() && std::signbit(copy.saved_last_dy()) &&
            std::signbit(copy.saved_yaw()), "removing ownership retains signed zeros");
    const auto before = copy.fields();
    fields.item_owner = PlayerKey{};
    require(!copy.restore_fields(EntityKind::item, fields) && copy.fields() == before, "restore is atomic");
    auto snow = of(EntityKind::snowball);
    auto foreign = snow.fields();
    foreign.item_owner = first;
    require(!snow.set_item_owner(first) && !snow.restore_fields(EntityKind::snowball, foreign),
            "only dropped items carry the restriction");
    held.set_kind(EntityKind::snowball);
    require(!held.item_owner(), "changing kind clears retained data");
}

CIRCUIT_TEST("an End return is distinct from entry, cooldown and every legacy item state") {
    using circuit::contracts::DimensionId;
    constexpr auto end = DimensionId::the_end;
    constexpr auto surface = DimensionId::overworld;
    // Preserve the eight-byte legacy fields plus the optional contact.
    // Items must still fit the existing entity variant without growing it.
    static_assert(sizeof(ItemPortalState) == 8 + sizeof(std::optional<circuit::contracts::BlockPos>));
    static_assert(sizeof(ItemPayload) <= sizeof(AnimalPayload));
    auto item = of(EntityKind::item);
    item.item().portal = {false, 0, true};
    const auto& back = item.item().portal;
    require(back.valid() && back.waiting() && back.active() && back.accepts(end) && !back.accepts(surface) &&
            !back.accepts(DimensionId::the_nether) && !entity_payload_fault(item), "return contact belongs in the End");
    Entity copy;
    require(copy.restore_fields(EntityKind::item, item.fields()) && copy.item() == item.item(), "return survives projection");
    WorldDump state;
    state.level(end).entities.push_back(item);
    const auto key = digest(state);
    for (const auto& other : {ItemPortalState{}, ItemPortalState{true, 0}, ItemPortalState{false, INT32_MAX}}) {
        state.level(end).entities.front().item().portal = other;
        require(key != digest(state), "a different next turn has a different digest");
    }
    for (const auto& invalid : {ItemPortalState{true, 0, true}, {false, 1, true}, {false, -1, true}}) {
        auto bad = item.fields();
        bad.item_portal = invalid;
        require(!invalid.valid() && !copy.restore_fields(EntityKind::item, bad) && copy.item() == item.item(),
                "bad return fields leave the original intact");
    }
}

CIRCUIT_TEST("dropped item gravity is independent of its origin and portal state") {
    auto item = of(EntityKind::item);
    require(!item.gravity_free_item(), "ordinary stack");
    WorldDump initial;
    initial.level(circuit::contracts::DimensionId::overworld).entities.push_back(item);
    auto changed = initial;
    changed.level(circuit::contracts::DimensionId::overworld).entities.front().item().no_gravity = true;
    require(digest(initial) != digest(changed), "gravity changes future motion and the digest");
    for (bool summoned : {false, true}) {
        item.item().command_summon = summoned;
        item.item().no_gravity = true;
        for (auto visit : {ItemPortalState{}, ItemPortalState{true, 0}, ItemPortalState{false, 299}}) {
            item.item().portal = visit;
            const auto fields = item.fields();
            Entity restored;
            require(fields.item_no_gravity && restored.restore_fields(EntityKind::item, fields) &&
                    restored.gravity_free_item() && restored.item() == item.item(), "independent flags survive");
            auto foreign = of(EntityKind::arrow).fields();
            foreign.item_no_gravity = true;
            require(!restored.restore_fields(EntityKind::arrow, foreign) && restored.item() == item.item(),
                    "a foreign flag cannot erase the payload");
        }
    }
}

CIRCUIT_TEST("command-summoned items remain item-specific across field projections") {
    const ItemPayload direct{{items::stone, 1}, 3, 4, -1, 12, {3.5f, -2.0f}};
    require(!direct.command_summon && direct.rotation == ItemRotation{3.5f, -2.0f} && direct.pickup_delay == 12,
            "legacy argument order retains angles and ordinary origin");
    auto entity = of(EntityKind::item);
    entity.item().health = 0;
    entity.item().command_summon = true;
    auto fields = entity.fields();
    Entity restored;
    require(fields.command_summon && restored.restore_fields(EntityKind::item, fields) &&
            restored.item() == entity.item() && !entity_payload_fault(restored), "command flag survives field projection");
    fields = of(EntityKind::arrow).fields();
    fields.command_summon = true;
    require(!restored.restore_fields(EntityKind::arrow, fields) && restored.item() == entity.item(), "no foreign flag");
    restored.tick_count = 7;
    restored.item().fire = -1;
    require(!entity_payload_fault(restored), "active command items retain provenance");
    restored.velocity.z = std::numeric_limits<double>::quiet_NaN();
    require(entity_payload_fault(restored).has_value(), "invalid velocity");
}

CIRCUIT_TEST("portal state belongs to item records and invalid projections are atomic") {
    auto item = of(EntityKind::item);
    item.item() = {{items::stone, 1}, 6, 5, -1, 19, {2.5f, -0.0f}, true};
    require(!item.has_item_portal_state(), "the seven-argument constructor retains the old default");
    Entity restored;
    for (const auto state : {ItemPortalState{true, 0}, {false, 1}, {false, 299}, {false, 300}, {false, INT32_MAX}}) {
        item.item().portal = state;
        require(item.has_item_portal_state() && !entity_payload_fault(item), "valid portal item");
        require(restored.restore_fields(EntityKind::item, item.fields()) && restored.item() == item.item() &&
                restored.item().rotation.bits() == item.item().rotation.bits(), "other item fields survive projection");
    }
    const auto before = restored;
    for (const auto state : {ItemPortalState{true, 1}, {false, -1}, {true, INT32_MIN}}) {
        item.item().portal = state;
        require(entity_payload_fault(item) && !restored.restore_fields(EntityKind::item, item.fields()) &&
                restored == before, "invalid pair cannot replace the old payload");
    }
    auto foreign = of(EntityKind::arrow).fields();
    foreign.item_portal.pending = true;
    require(!restored.restore_fields(EntityKind::arrow, foreign) && restored == before, "no foreign action");
}

void expect(const Entity& e, std::optional<std::string_view> fault, std::string_view label) {
    const auto got = entity_payload_fault(e);
    require(got == fault, std::format("{}: {} instead of {}", label, got.value_or("none"), fault.value_or("none")));
}
} // namespace

CIRCUIT_TEST("the entity header holds what every kind has") {
    Entity e = of(EntityKind::arrow);
    e.position = {1.5, 2.0, 3.5};
    const EntityHeader& header = e;
    require(header.id == e.id && header.kind == EntityKind::arrow && header.position == e.position, "the header is the entity's");
    Entity other = e;
    other.arrow().life = 21;
    require(static_cast<const EntityHeader&>(other) == header && !(other == e), "kind fields are outside the header and still compared");
}

CIRCUIT_TEST("each kind's own fields are checked and the others must keep their defaults") {
    for (const auto kind : {EntityKind::item, EntityKind::falling_block, EntityKind::primed_tnt, EntityKind::arrow, EntityKind::snowball,
                            EntityKind::minecart, EntityKind::boat, EntityKind::experience_orb})
        expect(of(kind), std::nullopt, entity_kind_name(kind));
    auto e = of(EntityKind::item);
    e.item().stack.count = 0;
    expect(e, "entity stack", "an empty item");
    e = of(EntityKind::item);
    e.kind = EntityKind::primed_tnt;
    expect(e, "entity state of another kind", "an item with a fuse");
    e = of(EntityKind::primed_tnt);
    e.tnt().fuse = 40000;
    expect(e, "primed TNT fuse", "a fuse beyond a short");
    e = of(EntityKind::falling_block);
    e.falling().carried = blocks::air();
    expect(e, "falling block state", "a falling block of air");
    e = of(EntityKind::boat);
    e.boat().variant = 99;
    expect(e, "boat state", "an unknown boat");
    e = of(EntityKind::minecart);
    e.minecart().yaw = 400.0f;
    expect(e, "minecart yaw", "a yaw beyond a turn");
    e = of(EntityKind::experience_orb);
    e.orb().orbs = 0;
    expect(e, "experience orb state", "no orbs");
    e = of(EntityKind::snowball);
    e.kind = EntityKind::item;
    expect(e, "entity state of another kind", "a snowball with a stack");
}

CIRCUIT_TEST("thrown eggs have an independent identity and versioned one-item appearance") {
    static_assert(sizeof(EggPayload) == sizeof(SnowballPayload));
    namespace c = circuit::contracts;
    const auto& old = **c::BundleRegistry::select_for_replay("java-1.21.4", c::portal_rules);
    const auto& current = **c::BundleRegistry::select_for_replay("java-1.21.8", c::portal_rules);
    const auto& historical = **c::BundleRegistry::select_for_replay("java-1.21.8", c::player_rules);
    const auto original = of(EntityKind::egg);
    auto e = original;
    require(!entity_payload_fault(e) && !e.has_active_kind() && e.supports_egg(old) &&
            e.supports_egg(current) && !e.supports_egg(historical), "the new type cannot alias a legacy entity");
    const auto plain = e.fields();
    auto foreign = plain;
    foreign.player_snowball = foreign.player_egg;
    require(!e.restore_fields(EntityKind::snowball, plain) && !e.restore_fields(e.kind, foreign) && e == original,
            "a different payload or a second active field is rejected");
    const auto invalid = [&](auto edit) {
        auto fields = plain;
        edit(fields);
        require(!e.restore_fields(e.kind, fields) && e == original, "invalid throw rejected without partial assignment");
    };
    invalid([](auto& f) { f.player_egg.reset(); });
    invalid([](auto& f) { f.player_egg->owner = {}; });
    invalid([](auto& f) { f.player_egg->yaw = std::numeric_limits<float>::quiet_NaN(); });
    invalid([](auto& f) { f.player_egg->pitch = 91; });
    invalid([](auto& f) { f.player_egg->projectile = {items::snowball, 1}; });
    invalid([](auto& f) { f.player_egg->projectile = {items::egg, 1}; });
    invalid([](auto& f) { f.player_egg->projectile = {items::brown_egg, 2}; });
    invalid([](auto& f) { f.yaw = -0.f; });
    WorldDump state;
    auto& saved = state.level(c::DimensionId::overworld).entities.emplace_back(e);
    const auto initial = digest(state);
    for (auto item : {items::blue_egg, items::brown_egg}) {
        auto f = plain;
        f.player_egg->projectile = {item, 1};
        require(e.restore_fields(e.kind, f) && !e.supports_egg(old) && e.supports_egg(current), "later variants");
        saved = e;
        require(initial != digest(state), "item selection is part of the digest");
    }
    require(e.restore_fields(e.kind, plain) && e == original, "reset the stack");
}

CIRCUIT_TEST("a thrown experience bottle keeps its own item, shooter and replay stream") {
    static_assert(sizeof(ExperienceBottlePayload) <= sizeof(AnimalPayload));
    namespace c = circuit::contracts;
    const auto original = of(EntityKind::experience_bottle);
    auto e = original;
    require(!entity_payload_fault(e) && !e.has_active_kind(), "a distinct persisted kind");
    const auto plain = e.fields();
    const auto invalid = [&](auto edit) {
        auto fields = plain;
        edit(fields);
        require(!e.restore_fields(e.kind, fields) && e == original, "reject without damaging the valid record");
    };
    invalid([](auto& f) { f.player_egg = f.player_bottle; });
    invalid([](auto& f) { f.player_bottle.reset(); });
    invalid([](auto& f) { f.player_bottle->owner = {}; });
    invalid([](auto& f) { f.player_bottle->yaw = std::numeric_limits<float>::quiet_NaN(); });
    invalid([](auto& f) { f.player_bottle->pitch = 91; });
    invalid([](auto& f) { f.player_bottle->projectile = {items::egg, 1}; });
    invalid([](auto& f) { f.player_bottle->projectile = {items::experience_bottle, 1}; });
    invalid([](auto& f) { f.player_bottle->projectile = {items::experience_bottle, 2}; });
    invalid([](auto& f) { f.yaw = -0.f; });
    require(!e.restore_fields(EntityKind::egg, plain) && !e.restore_fields(EntityKind::snowball, plain),
            "other kinds cannot claim this shot");
    WorldDump dump;
    auto& actor = dump.level(c::DimensionId::overworld).entities.emplace_back(original);
    const auto hash = digest(dump);
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& live = **c::BundleRegistry::select_for_replay(version, c::portal_rules);
        const auto& old = **c::BundleRegistry::select_for_replay(version, c::player_rules);
        require(e.supports_bottle(live) && !e.supports_bottle(old), "only admitted by v15");
        const auto altered = [&](auto edit) {
            actor = original;
            edit(actor);
            require(!entity_payload_fault(actor) && digest(dump) != hash, "each field affects continuation");
        };
        altered([](auto& a) { a.experience_bottle().thrown->owner.lo++; });
        altered([](auto& a) { a.experience_bottle().thrown->yaw = -0.f; });
        altered([](auto& a) { a.experience_bottle().thrown->pitch = 7.f; });
        altered([](auto& a) { a.experience_bottle().thrown->left_owner = true; });
        altered([](auto& a) { a.experience_bottle().in_water = true; });
        altered([](auto& a) { a.own_random = 6809; });
    }
}

CIRCUIT_TEST("a pearl carries its own owner, item and water history") {
    static_assert(sizeof(EnderPearlPayload) <= sizeof(AnimalPayload));
    namespace c = circuit::contracts;
    const auto original = of(EntityKind::ender_pearl);
    auto e = original;
    require(!entity_payload_fault(e) && !e.has_active_kind(), "a versioned projectile");
    const auto plain = e.fields();
    const auto invalid = [&](auto edit) {
        auto fields = plain;
        edit(fields);
        require(!e.restore_fields(e.kind, fields) && e == original, "invalid fields leave the record intact");
    };
    invalid([](auto& f) { f.player_bottle = f.player_pearl; });
    invalid([](auto& f) { f.player_pearl.reset(); });
    invalid([](auto& f) { f.pearl_ticket_delay = 40; });
    invalid([](auto& f) { f.player_pearl->owner = {}; });
    invalid([](auto& f) { f.player_pearl->yaw = std::numeric_limits<float>::quiet_NaN(); });
    invalid([](auto& f) { f.player_pearl->pitch = 91; });
    invalid([](auto& f) { f.player_pearl->projectile = {items::experience_bottle, 1}; });
    invalid([](auto& f) { f.player_pearl->projectile = {items::ender_pearl, 1}; });
    invalid([](auto& f) { f.player_pearl->projectile = {items::ender_pearl, 2}; });
    invalid([](auto& f) { f.last_dy = -0.; });
    require(!e.restore_fields(EntityKind::egg, plain) && !e.restore_fields(EntityKind::experience_bottle, plain),
            "distinct kinds never share ownership records");
    WorldDump dump;
    auto& actor = dump.level(c::DimensionId::the_nether).entities.emplace_back(original);
    const auto hash = digest(dump);
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& live = **c::BundleRegistry::select_for_replay(version, c::portal_rules);
        const auto& old = **c::BundleRegistry::select_for_replay(version, c::player_rules);
        require(e.supports_pearl(live) && !e.supports_pearl(old), "only admitted by v15");
        const auto altered = [&](auto edit) {
            actor = original;
            edit(actor);
            require(!entity_payload_fault(actor) && digest(dump) != hash, "every field affects continuation");
        };
        altered([](auto& a) { a.ender_pearl().thrown->owner.lo++; });
        altered([](auto& a) { a.ender_pearl().thrown->yaw = -0.f; });
        altered([](auto& a) { a.ender_pearl().thrown->pitch = 7.f; });
        altered([](auto& a) { a.ender_pearl().thrown->left_owner = true; });
        altered([](auto& a) { a.ender_pearl().in_water = true; });
        altered([](auto& a) { a.ender_pearl().ticket_delay = 39; });
        altered([](auto& a) { a.own_random = 6809; });
    }
}

CIRCUIT_TEST("pearl tickets extend by host and keep exactly the center active for forty following turns") {
    namespace c = circuit::contracts;
    constexpr auto ow = c::DimensionId::overworld;
    constexpr auto nether = c::DimensionId::the_nether;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& limits = c::BundleRegistry::select_for_replay(version, c::portal_rules).value()->limits;
        TicketSet tickets;
        require(tickets.add({2, {60, 0}, 0, c::TicketType::portal, 30, 300}, ow, 0, limits).has_value(),
                "reserve a portal identity");
        require(tickets.hold_pearl({50, 0}, ow, 1, limits) && tickets.hold_pearl({50, 0}, nether, 1, limits),
                "identical coordinates can hold two independent tickets");
        const auto levels = tickets.levels(nether);
        require(levels.size() == 25 && levels.at({nether, {50, 0}}) == ChunkLevels{31, 31} &&
                levels.at({nether, {49, 0}}) == ChunkLevels{32, 32} &&
                levels.at({nether, {52, 2}}) == ChunkLevels{33, 33}, "concentric rings");
        const auto before = tickets.list();
        require(before.size() == 3 && before[1].id == 3 && before[1].expires == 42 && before[2].id == 4 &&
                before[2].type == c::TicketType::ender_pearl, "first activity");
        require(tickets.hold_pearl({50, 0}, ow, 40, limits) && tickets.hold_pearl({50, 0}, ow, 40, limits),
                "simultaneous renewal");
        require(tickets.list().size() == 3 && tickets.list()[1].expires == 81 && tickets.expire(41, nether).empty() &&
                tickets.expire(42, nether) == std::vector<std::uint32_t>{4} &&
                tickets.expire(80, ow).empty() && tickets.expire(81, ow) == std::vector<std::uint32_t>{3},
                "renewal leaves all other tickets untouched");
        require(!tickets.hold_pearl({c::world_border / 16 - 1, 0}, ow, 84, limits) &&
                !tickets.hold_pearl({60, 0}, ow, UINT64_MAX - 40, limits) &&
                !tickets.hold_pearl({50, 0}, static_cast<c::DimensionId>(200), 84, limits) &&
                tickets.list() == std::vector{before.front()}, "invalid range leaves no partial ticket");
    }
}

CIRCUIT_TEST("an offline pearl has a UUID and a flight level independent of its owner's level") {
    namespace c = circuit::contracts;
    const auto& bundle = **c::BundleRegistry::select_for_replay("java-1.21.8", c::portal_rules);
    const auto& prior = **c::BundleRegistry::select_for_replay("java-1.21.8", c::player_rules);
    WorldDump world;
    world.entity_namespace = circuit::entity::Uuid{8, 29};
    world.next_entity_id = 8;
    auto& player = world.players.emplace_back();
    player.player = {17, 23};
    player.avatar.emplace();
    auto old = of(EntityKind::ender_pearl);
    old.uuid = {5, 7};
    old.id = {7};
    old.position = {11.5, 65.25, -3.5};
    old.velocity = {.1, -.2, .6};
    old.ender_pearl().ticket_delay = 37;
    old.ender_pearl().in_water = true;
    old.ender_pearl().thrown->yaw = -0.f;
    old.ender_pearl().thrown->pitch = -3.125f;
    old.ender_pearl().thrown->left_owner = true;
    old.own_random = 0x12345678;
    const auto empty = digest(world);
    auto& stored = player.pearls.emplace_back(SavedPearl::save(old, c::DimensionId::the_end));
    require(world.has_saved_pearls() && world.valid_saved_pearls(bundle) && !world.valid_saved_pearls(prior) &&
            digest(world) != empty && stored.dimension == c::DimensionId::the_end, "independent host");
    const auto hash = digest(world);
    const auto original = stored;
    const auto altered = [&](auto edit) {
        edit(stored);
        require(digest(world) != hash, "a suspended field affects continuation");
        stored = original;
    };
    altered([](auto& p) { p.uuid.low++; });
    altered([](auto& p) { p.dimension = c::DimensionId::the_nether; });
    altered([](auto& p) { p.position.z++; });
    altered([](auto& p) { p.velocity.x *= -1; });
    altered([](auto& p) { p.pitch = 0; });
    altered([](auto& p) { p.yaw = 0; });
    altered([](auto& p) { p.left_owner = false; });
    altered([](auto& p) { p.own_random++; });
    const auto fresh = stored.resume(player.player, {8});
    require(fresh.uuid == old.uuid && fresh.id.value == 8 && fresh.position == old.position &&
            fresh.velocity == old.velocity && fresh.own_random == old.own_random && fresh.seeded &&
            fresh.ender_pearl().thrown == old.ender_pearl().thrown && !fresh.ender_pearl().ticket_delay &&
            !fresh.ender_pearl().in_water && !fresh.tick_count && !fresh.last_tick, "resume the original identity");
    auto& host = world.level(c::DimensionId::overworld);
    host.presences.push_back({player.player, {}});
    require(!world.valid_saved_pearls(bundle), "an online owner cannot have suspended pearls");
    host.presences.clear();
    host.entities.push_back(old);
    require(!world.valid_saved_pearls(bundle), "the same owner cannot have active and suspended pearls");
}


CIRCUIT_TEST("creature air pulses exactly at minus twenty and retains imported excess") {
    const auto check = [](std::int32_t air, bool wet, std::int32_t after, bool hurt = false) {
        const auto out = damage::breathe(air, wet);
        require(out.air == after && out.drowns == hurt, "signed air and one drowning threshold");
    };
    check(301, false, 301);
    check(301, true, 300);
    check(299, false, 300);
    check(-19, true, 0, true);
    check(-20, true, -21);
    check(-24, false, -20);
    check(-32768, true, -32769);
    check(INT32_MIN, true, INT32_MAX);
    check(INT32_MAX, false, INT32_MAX);
    check(INT32_MIN, false, INT32_MIN + 4);
}

CIRCUIT_TEST("creature air belongs to live payloads and reserves a distinct source for environmental damage") {
    namespace c = circuit::contracts;
    namespace hit = c::animal_arrow_event;
    using enum c::TraceKind;
    for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::chicken, EntityKind::sheep, EntityKind::endermite}) {
        WorldDump state;
        auto& actor = state.level(c::DimensionId::overworld).entities.emplace_back(of(kind));
        const auto original = actor;
        const auto plain = digest(state);
        for (auto value : {INT32_MIN, -32769, -20, -19, 0, 299, 301, 32767, INT32_MAX}) {
            actor.air = value;
            require(!entity_payload_fault(actor) && actor != original && digest(state) != plain &&
                    !actor.has_active_kind(c::player_rules), "the full signed tracked air value is part of identity");
        }
        actor.air = damage::max_air;
        require(actor == original && digest(state) == plain, "full air leaves the previous identity unchanged");
    }
    auto item = of(EntityKind::item);
    item.air = 299;
    require(entity_payload_fault(item).has_value() && !item.has_active_kind(c::portal_rules),
            "other kinds cannot silently acquire a creature clock");
    unsigned code = 0;
    for (const auto cause : {hit::Environment::drown, hit::Environment::in_wall, hit::Environment::cactus,
                             hit::Environment::hot_floor, hit::Environment::in_fire, hit::Environment::campfire,
                             hit::Environment::freeze, hit::Environment::sweet_berry_bush}) {
        const auto source = hit::environment_flags(cause);
        require(source == (++code << 14) && !(source & (hit::resisted | hit::wither | hit::instant_damage)),
                "new sources leave the original encodings and lower flags intact");
        const auto y = UINT64_C(0xfffffffe00000000);
        require(hit::environment(y | source) == cause && hit::valid_source(animal_environment_hurt, y | source) &&
                hit::valid_source(animal_environment_hurt, source | hit::resisted) &&
                !hit::valid_source(animal_environment_hurt, source | (1U << 18)) &&
                !hit::valid_source(animal_environment_hurt, source | hit::instant_damage) &&
                !hit::valid_source(animal_environment_hurt, source | hit::wither) &&
                !hit::valid_source(animal_environment_hurt, source | hit::resisted | 256) &&
                !hit::valid_source(animal_lava_hurt, source) && !hit::valid_source(animal_magic_hurt, source) &&
                !hit::valid_source(player_arrow_source, source), "the environment owns only its documented bits");
    }
    for (const auto wrong : {0U, 9U << 14, 15U << 14, 17U << 14, 1U << 31})
        require(!hit::valid_source(animal_environment_hurt, wrong), "unknown environmental source");
}

CIRCUIT_TEST("endermite traits preserve independent AI, gravity, persistence and exceptional lifetimes") {
    namespace c = circuit::contracts;
    WorldDump dump;
    auto& actor = dump.level(c::DimensionId::overworld).entities.emplace_back(of(EntityKind::endermite));
    auto& m = actor.endermite();
    const auto original = actor;
    const auto plain = digest(dump);
    const EndermiteTraits held{.no_ai = true, .no_gravity = true, .persistent = true, .left_handed = true,
                              .restored_hurt = 8, .follow_bonus = -0.};
    require(actor.set_endermite_traits(held) && actor.endermite_traits() == held && digest(dump) != plain,
            "a held animal may have no name");
    const auto minus = digest(dump);
    m.traits.follow_bonus = 0.;
    require(digest(dump) != minus && m.traits != held, "both signed bonus values survive");
    m.traits.follow_bonus.reset();
    const auto check = [&](std::int32_t value) {
        m.set_lifetime(value);
        const auto outside = value < 0 || value >= EndermitePayload::expires;
        require(m.saved_lifetime() == value && m.lifetime == (outside ? 0 : value) &&
                m.traits.extended_lifetime.has_value() == outside && !entity_payload_fault(actor),
                "only exceptional values use the extension");
        auto copy = original;
        require(copy.restore_fields(actor.kind, actor.fields()) && copy == actor, "the public record includes all traits");
    };
    for (auto value : {INT32_MIN, -2, -1, 0, 1, 2399, 2400, INT32_MAX}) check(value);
    const auto record = actor;
    const auto invalid = [&](auto edit) {
        auto fields = actor.fields();
        edit(*fields.endermite);
        require(!actor.restore_fields(actor.kind, fields) && actor == record, "no partial trait replacement");
    };
    invalid([](auto& body) { body.lifetime = 1; });
    invalid([](auto& body) { body.traits.extended_lifetime = 2399; });
    invalid([](auto& body) { body.traits.follow_bonus = std::numeric_limits<double>::infinity(); });
    invalid([](auto& body) { body.traits.restored_hurt = 11; });
    invalid([](auto& body) { body.hurt_time = 4; });
    invalid([](auto& body) { body.health = 0.f; });
    m.set_lifetime(original.endermite().saved_lifetime());
    require(!of(EntityKind::cow).set_endermite_traits(held) && actor.set_endermite_traits({}) &&
            actor == original && digest(dump) == plain, "the original state and identity are unchanged");
}

CIRCUIT_TEST("an endermite has an independent lifetime and rotation record") {
    static_assert(sizeof(EndermitePayload) <= sizeof(AnimalPayload));
    namespace c = circuit::contracts;
    auto e = of(EntityKind::endermite);
    auto& m = e.endermite();
    m.yaw = -127.f;
    m.pitch = 29.f;
    m.head_yaw = 115.f;
    m.lifetime = 2399;
    const auto* descriptor = entity_descriptor(e.kind);
    require(descriptor->width == .4f && descriptor->height == .3f && descriptor->wire_type == "minecraft:endermite" &&
            m.health == 8.f && !entity_payload_fault(e) && !e.has_active_kind(), "pearl-born monster");
    const auto original = e;
    const auto invalid = [&](auto edit) {
        auto fields = original.fields();
        edit(fields);
        require(!e.restore_fields(e.kind, fields) && e == original, "foreign or corrupt endermite record");
    };
    invalid([](auto& f) { f.endermite.reset(); });
    invalid([](auto& f) { f.player_pearl = SnowballThrow{{17, 20}}; });
    invalid([](auto& f) { f.animal.emplace(); });
    invalid([](auto& f) { f.endermite->health = -0.f; });
    invalid([](auto& f) { f.endermite->health = 8.01f; });
    invalid([](auto& f) { f.endermite->health = std::numeric_limits<float>::quiet_NaN(); });
    invalid([](auto& f) { f.endermite->yaw = std::numeric_limits<float>::infinity(); });
    invalid([](auto& f) { f.endermite->head_yaw = std::numeric_limits<float>::quiet_NaN(); });
    invalid([](auto& f) { f.endermite->pitch = 91; });
    invalid([](auto& f) { f.endermite->lifetime = 2400; });
    invalid([](auto& f) { f.endermite->death_time = 1; });
    invalid([](auto& f) { f.endermite->hurt_time = 11; });
    invalid([](auto& f) { f.endermite->health = 0; f.endermite->death_time = 20; });
    invalid([](auto& f) { f.endermite->activity.last_hit = 1; });
    invalid([](auto& f) { f.endermite->activity.last_hit = -0.f; });
    invalid([](auto& f) { f.endermite->activity.last_hit = std::numeric_limits<float>::quiet_NaN(); });
    invalid([](auto& f) { f.endermite->activity.unseen = 2; });
    invalid([](auto& f) { f.endermite->activity.waypoint = 2; });
    invalid([](auto& f) { f.endermite->activity.attack_delay = 21; });
    invalid([](auto& f) { f.endermite->activity.search_delay = 11; });
    invalid([](auto& f) { f.endermite->activity.idle_ticks = 602; });
    invalid([](auto& f) { f.endermite->activity.arrow_fire = 32768; });
    invalid([](auto& f) { f.last_dy = -0.; });
    require(!e.restore_fields(EntityKind::ender_pearl, original.fields()), "no projectile carrier");
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& live = **c::BundleRegistry::select_for_replay(version, c::portal_rules);
        const auto& old = **c::BundleRegistry::select_for_replay(version, c::player_rules);
        require(e.supports_endermite(live) && !e.supports_endermite(old), "requires v15");
    }
    WorldDump dump;
    auto& actor = dump.level(c::DimensionId::the_nether).entities.emplace_back(e);
    const auto hash = digest(dump);
    const auto altered = [&](auto edit) {
        edit(actor.endermite());
        require(digest(dump) != hash && actor != e, "each endermite field affects continuation");
        actor = e;
    };
    altered([](auto& p) { --p.lifetime; });
    altered([](auto& p) { ++p.yaw; });
    altered([](auto& p) { ++p.pitch; });
    altered([](auto& p) { ++p.head_yaw; });
    altered([](auto& p) { p.health = 4.f; });
    altered([](auto& p) { p.hurt_time = 10; });
    altered([](auto& p) { p.health = 0; p.death_time = 19; });
    altered([](auto& p) { p.activity.target.hi = 3; });
    altered([](auto& p) { p.activity.arrow_fire = 100; });
    altered([](auto& p) { p.activity.arrow_fire = 32767; });
    altered([](auto& p) { p.activity.target.lo = 4; });
    altered([](auto& p) { p.activity.search_delay = 7; });
    altered([](auto& p) { p.activity.idle_ticks = 601; });
    altered([](auto& p) { p.activity.attack_delay = 20; });
}
CIRCUIT_TEST("a splash potion requires one complete component-bearing stack independent of its owner") {
    static_assert(sizeof(SplashPayload) <= sizeof(AnimalPayload));
    namespace c = circuit::contracts;
    const auto original = of(EntityKind::splash);
    auto e = original;
    require(!entity_payload_fault(e) && !e.has_active_kind(), "a distinct persisted kind");
    const auto plain = e.fields();
    const auto invalid = [&](auto edit) {
        auto fields = plain;
        edit(fields);
        require(!e.restore_fields(e.kind, fields) && e == original, "invalid edit leaves the original intact");
    };
    invalid([](auto& f) { f.player_bottle = f.player_splash; });
    invalid([](auto& f) { f.player_splash.reset(); });
    invalid([](auto& f) { f.player_splash->owner = {}; });
    invalid([](auto& f) { f.player_splash->yaw = std::numeric_limits<float>::quiet_NaN(); });
    invalid([](auto& f) { f.player_splash->pitch = 91; });
    invalid([](auto& f) { f.player_splash->projectile = {}; });
    invalid([](auto& f) { f.player_splash->projectile = {items::potion, 1}; });
    invalid([](auto& f) { f.player_splash->projectile = {items::lingering_potion, 1}; });
    invalid([](auto& f) { f.player_splash->projectile.count = 2; });
    invalid([](auto& f) { f.player_splash->projectile.damage = 1; });
    invalid([](auto& f) { f.yaw = -0.f; });
    require(!e.restore_fields(EntityKind::experience_bottle, plain), "unrelated stack profile");
    WorldDump dump;
    auto& actor = dump.level(c::DimensionId::overworld).entities.emplace_back(original);
    const auto hash = digest(dump);
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& live = **c::BundleRegistry::select_for_replay(version, c::portal_rules);
        const auto& old = **c::BundleRegistry::select_for_replay(version, c::player_rules);
        require(original.supports_splash(live) && !original.supports_splash(old), "only admitted by v15");
        auto fields = plain;
        fields.player_splash->projectile.components = c::ComponentPatch::make(
            772, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        require(actor.restore_fields(original.kind, fields) && actor.fields() == fields && hash != digest(dump) &&
                actor.supports_splash(live) == (live.protocol == 772), "the component registry is release-specific");
        const auto altered = [&](auto edit) {
            actor = original;
            edit(actor);
            require(!entity_payload_fault(actor) && digest(dump) != hash, "each field affects continuation");
        };
        altered([](auto& a) { a.splash().thrown->owner.lo++; });
        altered([](auto& a) { a.splash().thrown->yaw = -0.f; });
        altered([](auto& a) { a.splash().thrown->pitch = 7.f; });
        altered([](auto& a) { a.splash().thrown->left_owner = true; });
        altered([](auto& a) { a.splash().in_water = true; });
        altered([](auto& a) { a.own_random = 6809; });
    }
}

CIRCUIT_TEST("entity descriptors cover all eight typed payloads and the flat checkpoint projection") {
    require(!entity_descriptor(EntityKind{}) && !entity_descriptor(static_cast<EntityKind>(entity_kind_count)), "invalid ids");
    for (std::uint8_t i = 1; i < entity_kind_count; ++i) {
        const auto k = static_cast<EntityKind>(i);
        const auto& d = *entity_descriptor(k);
        auto e = of(k);
        const auto version = k == EntityKind::item ? 8 : k == EntityKind::arrow ? 3 : k == EntityKind::snowball || k == EntityKind::endermite ? 2 :
                             k == EntityKind::cow ? 15 : k == EntityKind::chicken ? 17 :
                             k == EntityKind::sheep ? 20 : animal_species(k) ? 18 : 1;
        require(d.kind == k && d.payload_version == version && d.tick && d.width > 0 && d.height > 0 &&
                !d.wire_type.empty() && d.wire_type == entity_kind_name(k) && e.matches_kind(), "descriptor");
        Entity copy;
        copy.id = e.id;
        copy.seeded = e.seeded;
        copy.own_random = e.own_random;
        require(copy.restore_fields(k, e.fields()) && d.equal_payload(e, copy) && e == copy, "record round trip");
        const auto before = copy;
        auto foreign = e.fields();
        if (k == EntityKind::primed_tnt) foreign.orbs = 3;
        else foreign.fuse = 10;
        require(!copy.restore_fields(k, foreign) && copy == before, "foreign fields are rejected atomically");
    }
    require(entity_type_name(EntityKind::boat, 2) == boat_types[2], "wire variant");
}

CIRCUIT_TEST("item rotation belongs to the drop and preserves inactive legacy signs") {
    auto item = of(EntityKind::item);
    auto fields = item.fields();
    fields.yaw = -0.0f;
    fields.item_rotation = {335.652008056640625f, -0.0f};
    require(item.restore_fields(item.kind, fields) && item.item().rotation.bits() == 0x43a7d37580000000ULL &&
            std::signbit(item.saved_yaw()), "item and inactive minecart angles are separate");
    auto foreign = of(EntityKind::minecart);
    auto other = foreign.fields();
    other.item_rotation.pitch = -0.0f;
    require(!foreign.restore_fields(foreign.kind, other) && foreign.minecart().yaw == 90.0f, "foreign negative zero");
    for (float bad : {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        fields.item_rotation.yaw = bad;
        require(!item.restore_fields(item.kind, fields), "invalid projected angles");
        item.item().rotation.pitch = bad;
        expect(item, "item rotation", "nonfinite angle");
    }
    item.set_kind(EntityKind::item);
    require(!item.item().rotation.bits(), "new drop has positive zeros");
}

CIRCUIT_TEST("stationary animal records require a species-specific payload and seeded static state") {
    using Species = circuit::contracts::AnimalSpecies;
    require(!animal_kind(Species{}) && !animal_kind(static_cast<Species>(255)) && !animal_species(EntityKind::item),
            "no fallback species");
    for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::sheep}) {
        auto e = of(kind);
        expect(e, std::nullopt, "valid stationary timers");
        require(animal_kind(*animal_species(kind)) == kind && !e.has_active_kind(), "inactive typed record");
        auto invalid = [&](auto modify) {
            auto other = e;
            modify(other);
            expect(other, "stationary animal state", "reject invalid payload or header");
        };
        invalid([](Entity& v) { v.seeded = false; });
        invalid([](Entity& v) { v.own_random = std::uint64_t{1} << 48; });
        invalid([](Entity& v) { v.velocity.z = 0.01; });
        invalid([](Entity& v) { v.velocity.x = std::numeric_limits<double>::quiet_NaN(); });
        invalid([](Entity& v) { v.piston_push.y = -0.125; });
        invalid([](Entity& v) { v.fall_distance = 0.5; });
        invalid([](Entity& v) { v.animal().no_gravity = false; });
        invalid([](Entity& v) { v.animal().timers.no_ai = false; });
        invalid([](Entity& v) {
            auto& egg = v.animal().timers.egg_lay_time;
            if (egg) egg.reset();
            else egg = 0;
        });
        auto changed = e;
        changed.kind = kind == EntityKind::cow ? EntityKind::sheep : EntityKind::cow;
        require(!changed.matches_kind(), "shared timer schema retains the species slot");
        const auto original = e;
        auto f = e.fields();
        f.stack.damage = 1;
        require(!e.restore_fields(kind, f) && e == original, "no hidden stack for new kinds");
        f = e.fields();
        f.yaw = -0.0f;
        require(!e.restore_fields(kind, f) && e == original, "no inactive signed zero");
        f = e.fields();
        f.animal.reset();
        require(!e.restore_fields(kind, f) && e == original, "missing payload");
        f = e.fields();
        require(!e.restore_fields(EntityKind::snowball, f) && e == original, "animal data cannot hide in an older kind");
    }
}

namespace {
struct AnimalContext final : circuit::test::rules::RuleStub {
    using RuleStub::RuleStub;
    Entity saved;
    const Entity* peek_entity(EntityId id) override { return id == saved.id ? &saved : nullptr; }
    // The inherited mutable lookup throws on any touch.
    std::vector<EntityId> entities_in_cells(BlockPos low, BlockPos high) override {
        const auto cell = circuit::contracts::block_of(saved.position);
        if (cell.x < low.x || cell.y < low.y || cell.z < low.z || cell.x > high.x || cell.y > high.y || cell.z > high.z)
            return {};
        return {saved.id};
    }
};
} // namespace

CIRCUIT_TEST("stationary animal queries use float dimensions and reach two cells below the search") {
    using Species = circuit::contracts::AnimalSpecies;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        AnimalContext ctx(**circuit::contracts::BundleRegistry::select_for_simulation(id));
        for (auto species : {Species::chicken, Species::cow, Species::sheep}) {
            auto& e = ctx.saved;
            e = of(*animal_kind(species));
            e.position = {0, -0.125, 0};
            for (int age : {-1, 0, 1}) {
                e.animal().timers.age = age;
                const auto expected = *animal::dimensions(species, age);
                const auto box = detail::entity_box(e);
                require(box.min_x == -expected.width / 2.0 && box.max_x == expected.width / 2.0 &&
                        box.max_y == e.position.y + expected.height && box.min_y == e.position.y,
                        "exact widened width and height at maturity");
                const auto hits = detail::entities_intersecting(ctx, {-1, 1, -1, 1, 2, 1});
                require(hits.size() == (age >= 0 && species != Species::chicken ? 1u : 0u), "negative feet and upper slice");
                require(detail::entities_in_section_order(ctx, {e.id}).empty(), "exclude the animal from force responses");
                require(detail::entities_intersecting(ctx, {-1, box.max_y, -1, 1, 2, 1}).empty(), "touching faces");
            }
        }
        for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::sheep, EntityKind{}, static_cast<EntityKind>(255)}) {
            ctx.saved = of(EntityKind::chicken);
            if (animal_species(kind)) ctx.saved = of(kind);
            else ctx.saved.kind = kind;
            const auto original = ctx.saved;
            bool refused = false;
            try {
                run_entity(ctx, ctx.saved.id);
            } catch (const std::invalid_argument&) {
                refused = true;
            }
            require(refused && ctx.saved == original, "unavailable tick rejected before mutable access");
        }
    }
}

namespace {
struct TimerContext final : circuit::test::rules::RuleStub {
    using RuleStub::RuleStub;
    Entity animal;
    std::vector<Entity> drops;
    std::vector<TraceKind> events;
    Tick time{1};
    bool roof{}, full{};
    int touches{};

    Tick now() const override { return time; }
    const Entity* peek_entity(EntityId id) override { return id == animal.id ? &animal : nullptr; }
    Entity* entity(EntityId id) override {
        ++touches;
        return id == animal.id ? &animal : nullptr;
    }
    void relocate_entity(EntityId id, Vec3 position) override {
        require(id == animal.id, "only the animal changes height");
        animal.position = position;
    }
    BlockState load_block(BlockPos pos) override {
        return pos.y == 64 || (roof && pos.y == 67) ? blocks::stone() : blocks::air();
    }
    EntityId spawn_entity(const Entity& e) override {
        if (full) throw std::overflow_error("exhausted entity IDs");
        drops.push_back(e);
        return {1 + drops.size()};
    }
    std::uint32_t record(TraceKind kind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t) override {
        events.push_back(kind);
        return static_cast<std::uint32_t>(events.size());
    }
};
} // namespace

CIRCUIT_TEST("stationary animal maturity recenters the enlarged box within the available vertical gap") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **circuit::contracts::BundleRegistry::select_for_replay(id, circuit::contracts::player_rules);
        for (auto [kind, h] : {std::pair{EntityKind::chicken, 0.7F}, std::pair{EntityKind::cow, 1.4F}, std::pair{EntityKind::sheep, 1.3F}}) {
            const double d = h / 4.0;
            const auto check = [&](double y, bool roof, double expected) {
                TimerContext ctx(bundle);
                auto& e = ctx.animal;
                e = of(kind);
                e.position = {-0.5, y, 0.5};
                e.animal().timers.age = -1;
                if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 2000;
                ctx.roof = roof;
                run_entity(ctx, e.id);
                require(e.position == Vec3{-0.5, expected, 0.5} && e.velocity == Vec3{} && e.animal().timers.age == 0,
                        "adult feet preserve center within the floor and ceiling");
                ++ctx.time;
                run_entity(ctx, e.id);
                require(e.position.y == expected && e.tick_count == 2, "maturity only moves once");
            };
            for (double gap : {0., 1e-8, 1e-6, .001, .06, .125, d-1e-6, d-1e-8, d, d+1e-8, d+1e-6, d+.05, .4999, 1., 3., 7.})
                check(65 + gap, false, std::max(65., 65 + gap - d));
            for (double gap : {-.14, -.10, -.06, -.01, -1e-3, -1e-5, -1e-7, -1e-8, 0., 1e-8, 1e-7, 1e-5, 1e-3, .01, .06, .14}) {
                const double y = 67.0 - h + d + gap;
                check(y, true, std::min(67.0 - h, y - d));
            }
            check(-64, false, -64);
        }
    }
}

CIRCUIT_TEST("stationary animal renewal commits a single drop before updating its parent") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        TimerContext ctx(**circuit::contracts::BundleRegistry::select_for_replay(id, circuit::contracts::player_rules));
        auto& e = ctx.animal;
        e = of(EntityKind::chicken);
        e.position = {15.999999, 72, 3.5};
        e.animal().timers = {-1, 7, 1, true};
        e.own_random = 2026;
        const auto initial = e;
        const auto expected = animal::advance({*animal_species(e.kind), e.animal().timers, e.own_random}).value();
        ctx.full = true;
        bool failed = false;
        try { run_entity(ctx, e.id); } catch (const std::overflow_error&) { failed = true; }
        require(failed && e == initial && ctx.events.empty() && ctx.drops.empty(), "no timer or stream consumption on refusal");
        ctx.full = false;
        run_entity(ctx, e.id);
        const auto saved = e;
        run_entity(ctx, e.id);
        require(e == saved && e.last_tick == ctx.time && e.tick_count == 1 && e.animal().timers == expected.after.timers &&
                e.own_random == expected.after.random_state, "one successful active tick");
        require(ctx.drops.size() == 1 && ctx.events == std::vector{TraceKind::entity_spawned, TraceKind::entity_spawn_position,
                TraceKind::entity_spawn_velocity}, "one ordinary drop sequence");
        const auto& egg = ctx.drops.front();
        require(egg.position == e.position && egg.position.y == 72 - 0.7F / 4.0 && egg.item().stack == ItemStack{items::egg, 1} &&
                egg.item().pickup_delay == 10 && egg.item().age == 0 && egg.item().health == 5 && egg.tick_count == 0, "fresh egg");
        require(egg.item().fire == (ctx.bundle().game_version == "1.21.4" ? -1 : 0), "initial fire field");
        require(egg.velocity.y == 0.2 && std::abs(egg.velocity.x) <= 0.1 && std::abs(egg.velocity.z) <= 0.1 &&
                egg.item().rotation.yaw >= 0 && egg.item().rotation.yaw < 360 && !egg.item().rotation.pitch, "launch and yaw range");
        require(egg.seeded && egg.own_random != e.own_random && !entity_payload_fault(egg), "independent item stream");

        ++ctx.time;
        e.returns = ctx.time + 2;
        const auto waiting = e;
        run_entity(ctx, e.id);
        require(e == waiting, "pending return stays frozen");
        e.returns = 0;
        e.seeded = false;
        const int touches = ctx.touches;
        failed = false;
        try { run_entity(ctx, e.id); } catch (const std::invalid_argument&) { failed = true; }
        require(failed && ctx.touches == touches, "invalid header refused before mutable lookup");
    }
}

namespace {
CIRCUIT_TEST("zero loss protection belongs to a living animal and cannot alias an existing wound") {
    for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken}) {
        auto animal = of(kind);
        const auto plain = animal;
        auto& p = animal.animal();
        p.snow_contact = 10;
        require(!p.injury.active() && !entity_payload_fault(animal) &&
                !animal.has_active_kind(circuit::contracts::player_rules) &&
                animal.has_active_kind(circuit::contracts::portal_rules), "healthy and protected");
        auto copy = plain;
        require(copy.restore_fields(kind, animal.fields()) && copy == animal, "explicit impact");
        WorldDump before;
        const auto dim = circuit::contracts::DimensionId::overworld;
        before.level(dim).entities.push_back(copy);
        auto next = before;
        next.level(dim).entities.front().animal().snow_contact = 9;
        require(digest(next) != digest(before) && !first_difference(before, next).empty(), "hash the countdown");
        p.snow_contact = 11;
        require(entity_payload_fault(animal) && !copy.restore_fields(kind, animal.fields()), "invalid window");
        p.snow_contact = 0;
        require(entity_payload_fault(animal).has_value(), "an empty record cannot stand in for absence");
        animal.velocity.x = .4;
        require(!entity_payload_fault(animal), "fixed body carries motion after protection ends");
        p.injury = {1, 0, 0, false, 1};
        require(entity_payload_fault(animal).has_value(), "a wound already retains the motion");
        p.snow_contact = 10;
        require(!entity_payload_fault(animal), "a new impact after the old protection has ended");
        p.injury.hurt_time = 1;
        require(entity_payload_fault(animal).has_value(), "no overlapping clocks");
        p.injury.damage = static_cast<std::uint8_t>(AnimalInjury::maximum(kind));
        p.injury.hurt_time = 0;
        p.injury.death_time = 11;
        require(entity_payload_fault(animal).has_value(), "no contact during death");
    }
}

CIRCUIT_TEST("player snowballs retain the owner and separation state without retagging old throws") {
    static_assert(sizeof(SnowballPayload) <= sizeof(ArrowPayload));
    auto ball = of(EntityKind::snowball);
    const auto old = ball;
    require(!ball.fields().player_snowball && ball.has_active_kind(), "ordinary projectile");
    ball.snowball().thrown = SnowballThrow{{18, 4}, -175.5f, 24.75f, false};
    const auto fields = ball.fields();
    auto copy = old;
    require(!entity_payload_fault(ball) && ball.has_active_kind(circuit::contracts::portal_rules) &&
            !ball.has_active_kind(circuit::contracts::player_rules) && !ball.has_active_kind() &&
            !copy.restore_fields(EntityKind::arrow, fields) && copy == old &&
            copy.restore_fields(ball.kind, fields) && copy == ball, "typed, v15-only state");
    WorldDump baseline;
    const auto dim = circuit::contracts::DimensionId::overworld;
    baseline.level(dim).entities.push_back(ball);
    const auto vary = [&](auto edit) {
        auto changed = baseline;
        edit(*changed.level(dim).entities.front().snowball().thrown);
        require(changed != baseline && digest(changed) != digest(baseline) &&
                !first_difference(changed, baseline).empty(), "compare and hash every throw field");
    };
    vary([](auto& t) { t.owner.hi++; });
    vary([](auto& t) { t.owner.lo++; });
    vary([](auto& t) { t.left_owner = true; });
    vary([](auto& t) { t.yaw = 360.f; });
    vary([](auto& t) { t.pitch = -90.f; });
    const auto bad = [&](auto edit) {
        auto invalid = ball;
        edit(*invalid.snowball().thrown);
        require(entity_payload_fault(invalid) && !copy.restore_fields(ball.kind, invalid.fields()) &&
                copy == ball, "malformed throw refused without mutation");
    };
    bad([](auto& t) { t.owner = {}; });
    bad([](auto& t) { t.yaw = std::numeric_limits<float>::infinity(); });
    bad([](auto& t) { t.pitch = std::numeric_limits<float>::quiet_NaN(); });
    bad([](auto& t) { t.yaw = -361; });
    bad([](auto& t) { t.pitch = 91; });
    bad([](auto& t) { t.projectile = {items::snowball, 1}; });
    const auto patch = circuit::contracts::ComponentPatch::make(
        772, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
    const circuit::contracts::ItemStack custom{items::snowball, 1, 0, patch};
    vary([&](auto& t) { t.projectile = custom; });
    bad([&](auto& t) { t.projectile = custom; t.projectile.count = 2; });
    bad([&](auto& t) { t.projectile = custom; t.projectile.damage = 1; });
    bad([&](auto& t) { t.projectile = custom; t.projectile.item = items::arrow; });
    ball.snowball().thrown->projectile = custom;
    require(copy.restore_fields(ball.kind, ball.fields()) && copy == ball, "a retained custom stack");
    require(copy.restore_fields(ball.kind, old.fields()) && copy == old, "legacy state replaces a throw");
}

CIRCUIT_TEST("player arrows keep the shooter and rotation separate from legacy projectiles") {
    auto original = of(EntityKind::arrow);
    const auto legacy = original.fields();
    require(!legacy.player_arrow && original.has_active_kind(), "unowned projectile");
    original.arrow().shot = PlayerArrow{{1, 4}, true, false, 7, -160, 29, true, 4, 2};
    original.arrow().in_ground = true;
    auto copy = original;
    copy.set_kind(EntityKind::item);
    const auto fields = original.fields();
    require(!entity_payload_fault(original) && original.has_active_kind(circuit::contracts::portal_rules) &&
            !original.has_active_kind(circuit::contracts::player_rules) && !original.has_active_kind(), "v15 shot");
    require(!copy.restore_fields(EntityKind::snowball, fields) && copy.restore_fields(EntityKind::arrow, fields) && copy == original,
            "typed field restoration");
    WorldDump first;
    first.level(circuit::contracts::DimensionId::overworld).entities.push_back(original);
    auto second = first;
    second.level(circuit::contracts::DimensionId::overworld).entities[0].arrow().shot->owner.lo++;
    require(first != second && !first_difference(first, second).empty() && digest(first) != digest(second),
            "identity contributes to the state comparison");
    const auto bad = [&](auto alter) {
        auto e = original;
        alter(*e.arrow().shot);
        require(entity_payload_fault(e).has_value(), "malformed bow metadata");
    };
    bad([](auto& a) { a.owner = {}; });
    bad([](auto& a) { a.shake = 8; });
    bad([](auto& a) { a.yaw = std::numeric_limits<float>::quiet_NaN(); });
    bad([](auto& a) { a.pitch = -91; });
    bad([](auto& a) { a.projectile = {items::arrow, 1}; });
    bad([](auto& a) { a.projectile = {items::spectral_arrow, 2}; });
    bad([](auto& a) { a.projectile = {items::stick, 1}; });
    bad([](auto& a) { a.projectile = {items::tipped_arrow, 0}; });
    bad([](auto& a) { a.projectile = {items::spectral_arrow, 1, 1}; });
    for (auto item : {items::spectral_arrow, items::tipped_arrow}) {
        second = first;
        auto& arrow = second.level(circuit::contracts::DimensionId::overworld).entities[0];
        arrow.arrow().shot->projectile = {item, 1};
        require(!entity_payload_fault(arrow) && copy.restore_fields(EntityKind::arrow, arrow.fields()) &&
                copy == arrow && digest(first) != digest(second) && !first_difference(first, second).empty(),
                "carried ammunition belongs to the projectile");
    }
    require(copy.restore_fields(EntityKind::arrow, legacy) && !copy.arrow().shot, "legacy replacement clears the shooter");
}
} // namespace

namespace {
CIRCUIT_TEST("a bow prefers held arrows and refuses to substitute for a selected special arrow") {
    PlayerInventory inv;
    const ItemStack ordinary{items::arrow, 1}, bow{items::bow, 1};
    inv.avatar.emplace();
    inv.avatar->held = 6;
    inv.slots[42] = bow;
    inv.slots[5] = ordinary;
    require(!bow_ammunition(inv) && !can_draw_bow(inv, 42, false) && can_draw_bow(inv, 42, true),
            "no ammunition in armor or crafting slots");
    inv.slots[9] = ordinary;
    inv.slots[36] = ordinary;
    inv.slots[45] = {items::spectral_arrow, 1};
    require(bow_ammunition(inv) == 45 && !can_draw_bow(inv, 42, false), "off-hand arrow has priority");
    inv.slots[45] = {};
    require(bow_ammunition(inv) == 36 && can_draw_bow(inv, 42, false), "hotbar before backpack");
    inv.slots[45] = bow;
    inv.slots[42] = {items::tipped_arrow, 1};
    require(bow_ammunition(inv) == 42 && !can_draw_bow(inv, 45, false), "selected hand before earlier hotbar slots");
    inv.slots[42] = {};
    inv.slots[36] = {};
    require(bow_ammunition(inv) == 9 && can_draw_bow(inv, 45, false), "off-hand bow");
    require(!can_draw_bow(inv, 9, true) && !can_draw_bow(inv, 255, false), "invalid hands");
}

CIRCUIT_TEST("a player arrow uses the current pose and single precision bounds for pickup") {
    using circuit::gameplay::in_arrow_pickup_range;
    const auto within = [](int pose, double dx, double dy) {
        return in_arrow_pickup_range({-8.5, -60, 4.5}, pose, {-8.5 + dx, -60 + dy, 4.5});
    };
    require(within(0, 1.55000001, 0) && !within(0, 1.550000012, 0) &&
            within(0, 0, 2.29999995) && !within(0, 0, 2.29999996), "standing");
    require(within(5, 0, 1.99999999) && !within(5, 0, 2.0) &&
            within(3, 0, 1.1) && !within(3, 0, 1.1000001), "crouching and crawling");
    require(within(2, 1.350000001, 0.35) && !within(2, 1.350000002, 0.35), "in bed");
    require(within(0, 0, -0.999999) && !within(0, 0, -1), "touching the lower pickup face is not overlap");
}
CIRCUIT_TEST("animal effect copies are immutable values distinct from inactive stack and motion metadata") {
    static_assert(sizeof(AnimalInjury) == 4);
    const std::vector<effects::Effect> data{{0, {{2, 80}, {0, 100, true, false, false}}}};
    auto a = of(EntityKind::cow);
    require(!a.set_animal_effects(data), "no uninjured actor in this arrow profile");
    a.animal().injury = {2, 10, 0, false, 2};
    WorldDump state;
    auto& e = state.level(circuit::contracts::DimensionId::overworld).entities.emplace_back(a);
    const auto pristine = digest(state);
    require(e.set_animal_effects(data) && e != a && !e.has_active_kind(circuit::contracts::player_rules),
            "effectful entity equality and version");
    const auto affected = digest(state);
    auto copy = e;
    Entity independent = of(EntityKind::cow);
    require(independent.restore_fields(EntityKind::cow, e.fields()) && independent == copy && copy == e &&
            affected != pristine, "separate equal allocations compare by value");
    auto changed = data;
    changed.front().levels.back().icon = true;
    require(e.set_animal_effects(changed) && copy != e && copy.animal_effects() == data &&
            digest(state) != affected, "hidden flags survive shared snapshots");
    require(e.set_animal_effects({}) && digest(state) == pristine && a == e, "empty state restores legacy hash");
    auto illegal = copy.fields();
    illegal.last_dy = -0.0;
    require(!e.restore_fields(e.kind, illegal), "legacy negative zero cannot replace effects");
    for (auto bad : {effects::Level{2, 12}, effects::Level{-1, 40}, effects::Level{1, -2}}) {
        auto list = data;
        list.front().levels.back() = bad;
        require(!copy.set_animal_effects(list) && copy == independent, "invalid shadow leaves the record unchanged");
    }
    auto fake = data;
    fake.push_back(data.front());
    require(!copy.set_animal_effects(fake), "no duplicate effect IDs");
    auto snowball = of(EntityKind::snowball);
    auto flat = snowball.fields();
    flat.last_dy = -0.0;
    flat.yaw = -0.0f;
    flat.stack = {items::stone, 0};
    require(snowball.restore_fields(snowball.kind, flat), "historic inactive fields");
    auto other = snowball;
    flat.animal_effects = data;
    require(!other.restore_fields(other.kind, flat) && !other.set_animal_effects(data) &&
            other == snowball && std::signbit(other.saved_last_dy()) && std::signbit(other.saved_yaw()) &&
            other.saved_stack() == flat.stack, "nonanimals retain their original inactive values");
    other.set_kind(EntityKind::cow);
    copy.set_kind(EntityKind::snowball);
    require(copy.animal_effects().empty() && !std::signbit(other.saved_yaw()) && other.saved_stack() == circuit::contracts::ItemStack{},
            "retagging releases either form");
    const AnimalInjury recovered{0, 9, 0, false, 2, true};
    require(recovered.valid(EntityKind::cow) && !AnimalInjury{0, 9, 0, false, 2}.valid(EntityKind::cow) &&
            !AnimalInjury{2, 9, 0, false, 2, true}.valid(EntityKind::cow) &&
            !AnimalInjury{1, 9, 0, false, 5, true}.valid(EntityKind::chicken),
            "healing is explicit and cannot enlarge the last loss");
}

} // namespace
