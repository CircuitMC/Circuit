// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/gameplay/fish_spawn.hpp"
#include "../../src/gameplay/fish_swim.hpp"
#include "../../src/gameplay/internal.hpp"
#include "../../src/gameplay/zombie_loot.hpp"
#include "../../src/gameplay/creeper.hpp"
#include "../../src/gameplay/equipped_life.hpp"
#include "../../src/gameplay/mount.hpp"
#include "../../src/gameplay/leash.hpp"
#include "../../src/gameplay/firework.hpp"
#include "../../src/gameplay/root_boat.hpp"
#include "../../src/gameplay/stand.hpp"
#include "../../src/gameplay/gifts.hpp"
#include "../../src/gameplay/nether_mobs.hpp"
#include "../../src/gameplay/raiders.hpp"
#include "../../src/gameplay/raid_wave.hpp"
#include "../../src/gameplay/witch.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include "../../src/gameplay/spells.hpp"
#include <circuit/gameplay/game_data.hpp>
#include "../../src/gameplay/zombie_combat.hpp"
#include "../../src/gameplay/creature_firework.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/fish.hpp>
#include <circuit/gameplay/hut_resident.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/actor_action.hpp>
#include <circuit/gameplay/actor_items.hpp>
#include <circuit/gameplay/damage.hpp>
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
#include <set>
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
    case EntityKind::husk: case EntityKind::wither_skeleton:
    case EntityKind::zombie: case EntityKind::drowned: e.seeded = true; break;
    case EntityKind::cod: case EntityKind::salmon: case EntityKind::tropical_fish: case EntityKind::pufferfish:
        e.seeded = true;
        break;
    case EntityKind::fishing_bobber:
        e.seeded = true;
        e.fishing().owner = {1, 2};
        break;
    case EntityKind::eye_of_ender:
    case EntityKind::interaction: case EntityKind::marker: case EntityKind::item_display:
    case EntityKind::block_display: case EntityKind::text_display:
        e.seeded = true;
        break;
    case EntityKind::item_frame: case EntityKind::glow_item_frame: case EntityKind::painting:
        e.seeded = true;
        e.position = e.wall().object.center(kind == EntityKind::painting);
        break;
    case EntityKind::evoker_fangs: e.seeded = true; break;
    case EntityKind::ominous_item_spawner:
        e.seeded = true;
        e.ominous_item().item = {1, 3};
        e.ominous_item().after = 8;
        break;
    case EntityKind::area_effect_cloud:
        e.seeded = true;
        e.area_cloud().effects = {{0, {{1, 600}}}};
        break;
    case EntityKind::horse: case EntityKind::armor_stand: case EntityKind::camel:
    case EntityKind::allay: case EntityKind::hoglin: case EntityKind::piglin:
    case EntityKind::piglin_brute: case EntityKind::zoglin: case EntityKind::strider:
    case EntityKind::donkey: case EntityKind::mule: case EntityKind::skeleton_horse:
    case EntityKind::zombie_horse: case EntityKind::llama: case EntityKind::trader_llama:
    case EntityKind::happy_ghast:
    case EntityKind::giant: case EntityKind::creaking:
    case EntityKind::bat: case EntityKind::parrot: case EntityKind::wolf:
    case EntityKind::ocelot: case EntityKind::turtle: case EntityKind::squid:
    case EntityKind::glow_squid: case EntityKind::dolphin: case EntityKind::axolotl:
    case EntityKind::frog: case EntityKind::tadpole: case EntityKind::bee:
    case EntityKind::armadillo: case EntityKind::goat: case EntityKind::panda:
    case EntityKind::fox: case EntityKind::rabbit: case EntityKind::polar_bear:
    case EntityKind::mooshroom: case EntityKind::sniffer: case EntityKind::wandering_trader:
    case EntityKind::wither: case EntityKind::snow_golem: case EntityKind::shulker:
    case EntityKind::guardian: case EntityKind::elder_guardian: case EntityKind::phantom:
    case EntityKind::pillager: case EntityKind::vindicator: case EntityKind::evoker:
    case EntityKind::ravager: case EntityKind::vex: case EntityKind::illusioner:
    case EntityKind::villager: case EntityKind::zombie_villager:
    case EntityKind::breeze:
    case EntityKind::cat:
    case EntityKind::witch:
    case EntityKind::blaze: case EntityKind::ghast:
    case EntityKind::warden:
    case EntityKind::enderman:
    case EntityKind::silverfish: case EntityKind::iron_golem:
    case EntityKind::slime: case EntityKind::magma_cube:
    case EntityKind::spider: case EntityKind::cave_spider:
    case EntityKind::creeper: e.seeded = true; break;
    case EntityKind::wind_charge: case EntityKind::breeze_wind_charge: case EntityKind::llama_spit:
    case EntityKind::wither_skull: case EntityKind::shulker_bullet:
    case EntityKind::dragon_fireball: case EntityKind::small_fireball: case EntityKind::fireball:
        e.seeded = true;
        break;
    case EntityKind::ender_dragon:
        e.seeded = true;
        e.dragon().phase = DragonPhase::circle;
        e.dragon().remember(128);
        break;
    case EntityKind::end_crystal:
        e.seeded = true;
        e.crystal() = {BlockPos{-34, 62, 53}, 17.5f, 0, false, true};
        break;
    case EntityKind::lightning_bolt: case EntityKind::zombified_piglin:
    case EntityKind::skeleton: case EntityKind::stray: case EntityKind::bogged: e.seeded = true; break;
    case EntityKind::trident:
        e.seeded = true;
        e.trident().owner = {17, 23};
        e.trident().projectile = {items::trident, 1};
        e.trident().pickup = 1;
        break;
    case EntityKind::firework_rocket:
        e.seeded = true;
        e.rocket().projectile = {items::firework_rocket, 1};
        e.rocket().lifetime = 20;
        break;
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

CIRCUIT_TEST("a fishing line has one owner, at most one target and one bite timer") {
    static_assert(static_cast<unsigned>(EntityKind::fishing_bobber) == 33);
    auto body = of(EntityKind::fishing_bobber);
    auto& f = body.fishing();
    require(!entity_payload_fault(body), "new cast");
    f.state = FishingState::hooked;
    require(!f.valid(), "missing target");
    f.target_player = f.owner;
    require(!f.valid(), "cannot hook caster");
    f.target_player = {2, 3};
    require(f.valid(), "target player");
    f.target = {3};
    require(!f.valid(), "ambiguous target");
    f.target_player = {};
    require(f.valid(), "target entity");
    f.target = body.id;
    require(entity_payload_fault(body).has_value(), "cannot hook itself");
    f.target = {};
    f.state = FishingState::bobbing;
    f.approach = 44;
    require(f.valid(), "approach");
    f.nibble = 25;
    require(!f.valid(), "overlapping timers");
    f.approach = 0;
    require(f.valid(), "bite");
    f.owner = {};
    require(!f.valid(), "orphan line");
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
        for (AnimalInjury bad : {AnimalInjury{0, 10, 0}, {1, 1, 1}, {hp, 0, 0}, {hp, 10, 1}, {hp, 9, 2},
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
                    e == copy && !read_animal_health(encode_animal_health(bad == limit + 1 ? 1025.f : bad)),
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

CIRCUIT_TEST("a fixed animal keeps finite motion, with or without a wound, in the new rule set only") {
    for (auto kind : {EntityKind::cow, EntityKind::chicken, EntityKind::sheep, EntityKind::pig}) {
        for (bool ai : {false, true}) {
            auto e = of(kind);
            auto& p = e.animal();
            if (ai) {
                p.activity.origin = animal::BreedOrigin::controlled;
                p.timers.no_ai = false;
            }
            e.velocity.x = 0.4f;
            // Boats and slime blocks set one moving that has no wound (push_slime_a, own_kinds_stop_carts).
            require(!entity_payload_fault(e) && !e.has_active_kind(circuit::contracts::player_rules) &&
                    !e.has_active_kind() && (ai || e.has_active_kind(circuit::contracts::portal_rules)),
                    "velocity on an uninjured fixed animal needs v15");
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
            require(!entity_payload_fault(e) && !e.has_active_kind(circuit::contracts::player_rules), "nor does fire stop it");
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

CIRCUIT_TEST("a thrower belongs to the item without changing permissions or the inactive payload") {
    using namespace circuit::contracts;
    const circuit::entity::Uuid source{21, 1}, other{1, 2};
    auto original = of(EntityKind::item);
    auto e = original;
    require(!e.set_item_thrower(circuit::entity::Uuid{}) && e == original, "reject null source");
    require(e.set_item_thrower(source) && e != original && e.has_active_kind(portal_rules) &&
            !e.has_active_kind(player_rules) && !e.item_owner(), "independent v15 source");
    auto copy = e;
    const PlayerKey owner{11, 22};
    require(copy.set_item_owner(owner) && copy.set_item_thrower(other) &&
            copy.item_owner() == owner && copy.item_thrower() == other && e.item_thrower() == source &&
            !e.item_owner(), "independent changes on the copy");
    auto fields = copy.fields();
    fields.last_dy = -0.;
    fields.yaw = -0.f;
    require(copy.restore_fields(EntityKind::item, fields) && copy.fields() == fields &&
            copy.set_item_owner({}) && copy.item_thrower() == other && copy.set_item_thrower({}) &&
            std::signbit(copy.saved_last_dy()) && std::signbit(copy.saved_yaw()), "preserve inactive signs");
    fields.item_thrower = circuit::entity::Uuid{};
    require(!e.restore_fields(EntityKind::item, fields) && e.item_thrower() == source, "reject null without mutation");
    e.set_kind(EntityKind::snowball);
    fields = e.fields();
    fields.item_thrower = source;
    require(!e.item_thrower() && !e.set_item_thrower(source) && !e.restore_fields(EntityKind::snowball, fields),
            "only items carry a thrower");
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
    // Only the snowball can have a snow golem as its caster.
    static_assert(sizeof(EggPayload) == sizeof(std::optional<SnowballThrow>));
    static_assert(sizeof(SnowballPayload) == sizeof(EggPayload) + sizeof(circuit::entity::Uuid));
    static_assert(std::same_as<decltype(EggPayload::thrown), decltype(SnowballPayload::thrown)>);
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
    invalid([](auto& f) { f.pearl_ticket_delay = 41; });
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

CIRCUIT_TEST("creature air and frost counters wrap only at their exact signed boundaries") {
    for (int ticks = -140; ticks <= 300; ++ticks) {
        require(damage::frost(ticks, true) == std::min(ticks + 1, 140), "ordinary accumulation is unchanged");
        require(damage::frost(ticks, false) == std::max(ticks - 2, 0), "ordinary thawing is unchanged");
    }
    require(damage::frost(INT32_MAX, true) == INT32_MIN && damage::frost(INT32_MAX - 1, true) == 140 &&
            damage::frost(INT32_MIN, true) == INT32_MIN + 1, "increment wraps before applying the upper bound");
    require(damage::frost(INT32_MIN, false) == INT32_MAX - 1 &&
            damage::frost(INT32_MIN + 1, false) == INT32_MAX &&
            damage::frost(INT32_MIN + 2, false) == 0 && damage::frost(INT32_MAX, false) == INT32_MAX - 2,
            "subtraction wraps before applying the lower bound");
}

CIRCUIT_TEST("creature air and contact keep the next move distinct from the signed freeze count") {
    namespace c = circuit::contracts;
    for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::chicken, EntityKind::sheep, EntityKind::endermite}) {
        WorldDump state;
        auto& actor = state.level(c::DimensionId::overworld).entities.emplace_back(of(kind));
        const auto original = actor;
        const auto plain = digest(state);
        for (auto drag : {CreatureDrag::sweet_berry_bush, CreatureDrag::powder_snow, CreatureDrag::cobweb}) {
            actor.contact = {drag, false};
            const auto stuck = digest(state);
            require(!entity_payload_fault(actor) && actor != original && stuck != plain &&
                    !actor.has_active_kind(c::player_rules), "one pending motion belongs to v15");
            actor.frozen_ticks = 137;
            const auto unsupported = digest(state);
            actor.contact.frost_modifier = true;
            require(!entity_payload_fault(actor) && digest(state) != unsupported && digest(state) != stuck,
                    "the applied speed attribute depends on the support during the previous step");
            actor.frozen_ticks = 0;
            require(entity_payload_fault(actor).has_value(), "a thawed body cannot have a frost modifier");
        }
        actor.contact = {static_cast<CreatureDrag>(4), false};
        require(entity_payload_fault(actor).has_value(), "unallocated contact");
        actor.contact = {};
        require(actor == original && digest(state) == plain, "a cleared contact restores the original identity");
    }
    auto item = of(EntityKind::item);
    item.contact.drag = CreatureDrag::cobweb;
    require(entity_payload_fault(item).has_value() && !item.has_active_kind(c::portal_rules),
            "unsupported entities cannot acquire a creature contact");
}

CIRCUIT_TEST("creature air and frozen time preserve distinct signed values and keep old states unchanged") {
    namespace c = circuit::contracts;
    for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::chicken, EntityKind::sheep, EntityKind::endermite}) {
        WorldDump state;
        auto& actor = state.level(c::DimensionId::overworld).entities.emplace_back(of(kind));
        const auto original = actor;
        const auto plain = digest(state);
        for (auto value : {INT32_MIN, -32769, -1, 1, 139, 140, 141, 32768, INT32_MAX}) {
            actor.frozen_ticks = value;
            const auto cold = digest(state);
            require(!entity_payload_fault(actor) && actor != original && cold != plain &&
                    !actor.has_active_kind(c::player_rules), "a signed tracked freeze count belongs to v15");
            actor.frozen_ticks = 0;
            actor.air = value;
            require(digest(state) != cold, "air and frozen time have independent identities");
            actor.air = damage::max_air;
        }
        require(actor == original && digest(state) == plain, "thawing restores the original identity");
    }
    auto item = of(EntityKind::item);
    item.frozen_ticks = 1;
    require(entity_payload_fault(item).has_value() && !item.has_active_kind(c::portal_rules),
            "unsupported entities cannot acquire frozen time");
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
                             hit::Environment::freeze, hit::Environment::sweet_berry_bush,
                             hit::Environment::lightning_bolt}) {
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
    for (const auto wrong : {0U, 10U << 14, 15U << 14, 17U << 14, 1U << 31})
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

namespace {
struct CreatureBurst final : circuit::test::rules::RuleStub {
    using RuleStub::RuleStub;
    std::optional<int> water;
    BlockState load_block(BlockPos p) override {
        return water && p == BlockPos{5, *water, 0} ? blocks::water_source() : blocks::air();
    }
    Entity target;
    PlayerInventory shooter;
    std::vector<circuit::contracts::TraceRecord> observed;
    std::optional<Presence> presence_of(circuit::contracts::PlayerKey owner) override {
        if (owner == circuit::contracts::PlayerKey{}) return {};
        return Presence{owner, {}, true};
    }
    PlayerInventory& player(circuit::contracts::PlayerKey owner) override {
        require(owner == circuit::contracts::PlayerKey{41, 23}, "only the present shooter gains statistics");
        shooter.player = owner;
        return shooter;
    }
    const Entity* peek_entity(EntityId id) override { return id == target.id ? &target : nullptr; }
    Entity* entity(EntityId id) override { return id == target.id ? &target : nullptr; }
    std::int32_t game_rule(std::string_view rule) override {
        require(rule == "doMobLoot", "loot rule");
        return 0;
    }
    std::uint32_t record(TraceKind kind, BlockPos cell, std::uint64_t a, std::uint64_t b, std::uint64_t c) override {
        observed.push_back({{}, kind, cell, a, b, c, dimension()});
        return static_cast<std::uint32_t>(observed.size() - 1);
    }
};
} // namespace

CIRCUIT_TEST("drowned hurt feedback samples the body at impact independently of source, age and death") {
    using namespace circuit::contracts;
    for (const auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::zombie, EntityKind::drowned})
            for (bool baby : {false, true}) for (int y = 63; y <= 66; ++y) for (bool lethal : {false, true}) {
                CreatureBurst ctx(**BundleRegistry::select_for_replay(game, portal_rules));
                ctx.water = y;
                auto& body = ctx.target = of(kind);
                body.position = {5.5, 64, .5};
                body.zombie().baby = baby;
                auto rocket = of(EntityKind::firework_rocket);
                rocket.id = {13};
                rocket.rocket().explosions = 1;
                rocket.rocket().owner = {41, 23};
                rocket.position = {4.5, 64., .5};
                require(detail::hit_creature_firework(ctx, body, rocket, lethal ? 32.f : 2.f), "ordinary impact");
                require(ctx.shooter.statistics.empty() == !lethal, "one kill counts for the shooter");
                ctx.water.reset();
                const auto& sound = ctx.observed.at(0);
                const bool wet = kind == EntityKind::drowned && (y == 64 || (y == 65 && !baby));
                require(sound.kind == TraceKind::animal_arrow_sound && bool(sound.c & 256U) == lethal &&
                        bool(sound.c & 512U) == baby && bool(sound.c & animal_arrow_event::submerged) == wet &&
                        animal_arrow_event::valid_source(ctx.observed.at(1).kind, sound.c) &&
                        ctx.observed.at(2).kind == TraceKind::hostile_projectile_hurt, "the captured water flag survives");
            }
}

CIRCUIT_TEST("firework creature hits use the burst center, exact fractional loss and the original protection window") {
    using namespace circuit::contracts;
    for (const auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken,
                          EntityKind::endermite, EntityKind::zombie, EntityKind::drowned}) {
            CreatureBurst ctx(**BundleRegistry::select_for_replay(game, portal_rules));
            auto& target = ctx.target = of(kind);
            target.position = {5.5, 64, .5};
            auto rocket = of(EntityKind::firework_rocket);
            rocket.id = {13};
            rocket.rocket().explosions = 1;
            rocket.rocket().owner = {41, 23};
            rocket.position = {.5, 64, .5};
            rocket.velocity = {0, 0, -1};
            const bool mite = kind == EntityKind::endermite;
            const bool zombie = target.zombie_family();
            const auto health = [&] {
                return zombie ? target.zombie().health : mite ? target.endermite().health : target.animal_health();
            };
            const float before = health();
            require(detail::hit_creature_firework(ctx, target, rocket, 0.f) && health() == before &&
                    target.velocity == Vec3{.4f, 0, 0} && !entity_payload_fault(target), "contact at five blocks");
            const auto& first = ctx.observed;
            require(first.size() == 3 && first[0].kind == TraceKind::animal_arrow_sound &&
                    bool(first[0].c & animal_arrow_event::drowned) == (kind == EntityKind::drowned) &&
                    first[1].kind == TraceKind::firework_damage_source && first[1].a == 41 && first[1].b == 23 &&
                    first[1].c == 13 && first[1].pos == block_of(rocket.position) &&
                    first[2].kind == (zombie ? TraceKind::hostile_projectile_hurt :
                                      mite ? TraceKind::endermite_projectile_hurt : TraceKind::animal_arrow_hurt) &&
                    first[2].b == first[2].c, "zero point contact still has both sources");
            const auto impulse = target.velocity;
            rocket.position = {5.5, 64, -1.5};
            const auto adjusted = [zombie](float amount) { return zombie ? damage::after_armor(amount, 2, 0) : amount; };
            require(detail::hit_creature_firework(ctx, target, rocket, 1.25f) && health() == before - adjusted(1.25f) &&
                    target.velocity == impulse && ctx.observed.size() == 6 && (ctx.observed[3].c & 1024),
                    "no second push on a stronger rocket");
            const auto protected_hit = target;
            for (auto amount : {1.25f, 1.f, 0.f, -1.f, std::numeric_limits<float>::quiet_NaN(),
                                std::numeric_limits<float>::infinity()})
                require(!detail::hit_creature_firework(ctx, target, rocket, amount) && target == protected_hit &&
                        ctx.observed.size() == 6, "invalid or weaker hit is inert");
            const auto mid = health();
            require(detail::hit_creature_firework(ctx, target, rocket, 2.f) && health() == mid - adjusted(.75f) &&
                    !entity_payload_fault(target), "only the additional raw loss reaches armor");
            target = of(kind);
            target.position = {5.5, 64, .5};
            rocket.rocket().owner = {};
            require(detail::hit_creature_firework(ctx, target, rocket, 30.f) && !health() &&
                    ctx.observed.size() == 12 && !ctx.observed[10].a && !ctx.observed[10].b &&
                    ctx.observed[10].c == 13 && !entity_payload_fault(target), "lethal dispenser burst");
        }
}

CIRCUIT_TEST("firework creature push at coincident centers consumes a saved local bearing exactly once") {
    using namespace circuit::contracts;
    for (const auto game : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::cow, EntityKind::endermite, EntityKind::zombie, EntityKind::drowned}) {
            const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
            CreatureBurst ctx(bundle), restored(bundle);
            auto& target = ctx.target = of(kind);
            target.own_random = 79;
            target.position = {5.5, 64, .5};
            static_cast<EntityHeader&>(restored.target) = static_cast<const EntityHeader&>(target);
            require(restored.target.restore_fields(kind, target.fields()), "same pre-impact record");
            auto rocket = of(EntityKind::firework_rocket);
            rocket.id = {7};
            rocket.rocket().explosions = 1;
            rocket.position = target.position;
            require(detail::hit_creature_firework(ctx, target, rocket, 1.f) &&
                    detail::hit_creature_firework(restored, restored.target, rocket, 1.f) &&
                    restored.target == target && target.own_random != 79 &&
                    std::abs(std::hypot(target.velocity.x, target.velocity.z) - .4f) < 1.e-12 &&
                    !entity_payload_fault(target), "the same bearing and speed after restoration");
            const auto saved = target.own_random;
            require(detail::hit_creature_firework(ctx, target, rocket, 2.f) && target.own_random == saved,
                    "protected damage has no extra push or random draw");
        }
}

CIRCUIT_TEST("firework creature push uses squared horizontal distance near the burst center") {
    using namespace circuit::contracts;
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (const auto offset : {Vec3{.00316227, 0, 0}, Vec3{.00316228, 0, 0},
                                  Vec3{.00223, 0, .00223}, Vec3{.00224, 0, .00224}}) {
            CreatureBurst ctx(bundle);
            auto& target = ctx.target = of(EntityKind::cow);
            auto rocket = of(EntityKind::firework_rocket);
            rocket.id = {7};
            rocket.rocket().explosions = 1;
            rocket.position = offset;
            require(detail::hit_creature_firework(ctx, target, rocket, 7.f), "nearby blast");
            const bool random = offset.x == .00316227 || offset.x == .00223;
            require(bool(target.own_random) == random &&
                    std::abs(std::hypot(target.velocity.x, target.velocity.z) - .4f) < 1.e-12,
                    "one bearing inside the threshold, radial outside it");
            if (!random) require(target.velocity.x < 0 && target.velocity.z == (offset.z ? target.velocity.x : 0.),
                                 "the outside points move directly away from the blast");
        }
    }
}

CIRCUIT_TEST("trident and skeleton owner lookup checks UUID, residency and species on the current ID") {
    struct Lookup final : circuit::test::rules::RuleStub {
        using RuleStub::RuleStub;
        EntityId candidate{31};
        bool loaded{true};
        unsigned queries{};
        Entity actor{EntityKind::drowned};
        EntityId shooter_id(circuit::entity::Uuid) override {
            ++queries;
            return candidate;
        }
        const Entity* peek_entity(EntityId id) override {
            return loaded && actor.id == id ? &actor : nullptr;
        }
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Lookup ctx(**circuit::contracts::BundleRegistry::select_for_replay(game, circuit::contracts::portal_rules));
        const circuit::entity::Uuid owner{17, 45};
        ctx.actor.uuid = owner;
        ctx.actor.assign_spawn_id(ctx.candidate);
        require(!ctx.find_drowned({}) && !ctx.queries && ctx.find_drowned(owner) == &ctx.actor, "one candidate");
        ctx.loaded = false;
        require(!ctx.find_drowned(owner), "unloaded column");
        ctx.loaded = true;
        ctx.actor.assign_spawn_id({52});
        require(!ctx.find_drowned(owner), "prior ID no longer resolves");
        ctx.candidate = ctx.actor.id;
        require(ctx.find_drowned(owner) == &ctx.actor, "rekeyed owner");
        ctx.actor.returns = 1;
        require(!ctx.find_drowned(owner), "pending reactivation");
        ctx.actor.returns = 0;
        require(!ctx.find_drowned({17, 46}), "a different UUID cannot claim this throw");
        ctx.actor.set_kind(EntityKind::zombie);
        require(!ctx.find_drowned(owner), "a foreign kind cannot claim this throw");
        require(!ctx.find_skeleton(owner), "ordinary zombie has no shots");
        ctx.actor.set_kind(EntityKind::piglin);
        require(projectile_shooter(ctx.actor) && ctx.find_archer(owner) == &ctx.actor &&
                !ctx.find_skeleton(owner), "piglin arrow owner without skeleton-specific drops");
        require(!ctx.find_witch(owner), "a witch potion cannot credit a zombie");
        ctx.actor.set_kind(EntityKind::witch);
        require(projectile_shooter(ctx.actor) && ctx.find_witch(owner) == &ctx.actor &&
                !ctx.find_drowned(owner) && !ctx.find_skeleton(owner), "the current caster");
        ctx.actor.returns = 1;
        require(!ctx.find_witch(owner), "an unloaded caster cannot claim damage");
        ctx.actor.returns = 0;
        require(!ctx.find_witch({17, 78}), "the slot cannot override the caster UUID");
        for (auto kind : {EntityKind::skeleton, EntityKind::stray, EntityKind::bogged}) {
            ctx.actor.set_kind(kind);
            require(!ctx.find_drowned(owner) && ctx.find_skeleton(owner) == &ctx.actor,
                    "the same index distinguishes skeleton arrows from tridents");
            const auto previous_queries = ctx.queries;
            require(!ctx.find_skeleton({}) && ctx.queries == previous_queries, "no lookup without a mob UUID");
            ctx.loaded = false;
            require(!ctx.find_skeleton(owner), "unavailable shooter still has a persistent identity");
            ctx.loaded = true;
            ctx.actor.returns = 1;
            require(!ctx.find_skeleton(owner), "the ID is stale during reactivation");
            ctx.actor.returns = 0;
            require(!ctx.find_skeleton({17, 46}), "same runtime ID with another UUID");
        }
    }
}

CIRCUIT_TEST("trident records retain the full legal component stack without accepting a foreign release") {
    using namespace circuit::contracts;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& version = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto& foreign = **BundleRegistry::select_for_replay(version.protocol == 769 ? "java-1.21.8" : "java-1.21.4",
                                                                 portal_rules);
        ComponentPatch::Typed typed{};
        typed.max_stack_size = 5;
        const auto patch = ComponentPatch::make(version.protocol, {{1, {std::byte{5}}}}, {2, 3}, typed);
        auto body = of(EntityKind::trident);
        auto& item = body.trident().projectile;
        item = {items::trident, 3, 0, patch};
        auto copy = of(EntityKind::arrow);
        copy.seeded = body.seeded;
        require(!entity_payload_fault(body) && body.supports_trident(version) && !body.supports_trident(foreign) &&
                copy.restore_fields(body.kind, body.fields()) && copy == body, "retained stack");
        for (const auto count : {0, 6}) {
            item.count = static_cast<std::uint8_t>(count);
            require(entity_payload_fault(body) && !copy.restore_fields(body.kind, body.fields()) &&
                    copy.trident().projectile.count == 3, "no partial restore on empty or oversized stack");
        }
    }
}

CIRCUIT_TEST("trident records separate the local contact clock from lifetime and damage") {
    auto e = of(EntityKind::trident);
    auto& t = e.trident();
    t.launched = t.in_ground = true;
    t.life = 249;
    t.embedded_ticks = 5;
    auto copy = of(EntityKind::arrow);
    copy.seeded = e.seeded;
    require(copy.restore_fields(e.kind, e.fields()) && copy == e, "fifth resting turn");
    auto fields = e.fields();
    fields.trident->embedded_ticks = 6;
    require(!copy.restore_fields(e.kind, fields) && copy == e, "saturated counter");
    fields.trident->embedded_ticks = 1;
    fields.trident->in_ground = false;
    require(!copy.restore_fields(e.kind, fields) && copy == e, "airborne clock");
    fields.trident->embedded_ticks = 0;
    require(copy.restore_fields(e.kind, fields), "free of the block");
}

CIRCUIT_TEST("trident records retain mutually exclusive owners, weapon components and flight history") {
    using namespace circuit::contracts;
    static_assert(std::to_underlying(EntityKind::trident) == 21);
    auto e = of(EntityKind::trident);
    require(entity_kind_name(e.kind) == "minecraft:trident" && !entity_payload_fault(e), "player launch");
    require(e.has_active_kind(portal_rules) && !e.has_active_kind(), "v15 trident");
    e.seeded = false;
    require(!e.has_active_kind(portal_rules), "no implicit projectile stream");
    e.seeded = true;
    auto& t = e.trident();
    t.owner = {};
    t.mob_owner = {31, 47};
    t.projectile.damage = 7;
    t.pickup = 0;
    t.launched = t.dealt_damage = t.in_ground = true;
    t.last_impact = blocks::stone();
    t.life = 6;
    t.fire = -1;
    t.shake = 2;
    t.yaw = 351.27573f;
    t.pitch = -39.55269f;
    auto copy = of(EntityKind::arrow);
    copy.seeded = e.seeded;
    const auto fields = e.fields();
    require(fields.trident && copy.restore_fields(e.kind, fields) && copy == e &&
            copy.trident().mob_owner == t.mob_owner, "separate typed payload");
    for (const auto rules : {identity_rules, player_rules})
        require(!e.has_active_kind(rules), "older rules cannot load a trident");
    for (int i = 0; i < 14; ++i) {
        auto invalid = fields;
        auto& shot = *invalid.trident;
        if (i == 0) shot.owner = {1, 2};
        if (i == 1) shot.mob_owner = {};
        if (i == 2) shot.projectile.item = items::arrow;
        if (i == 3) shot.projectile.count = 2;
        if (i == 4) shot.pickup = 1;
        if (i == 5) shot.pickup = 2;
        if (i == 6) shot.life = 32768;
        if (i == 7) shot.shake = 8;
        if (i == 8) shot.fire = -32769;
        if (i == 9) shot.launched = false;
        if (i == 10) shot.yaw = std::numeric_limits<float>::infinity();
        if (i == 11) shot.pitch = std::numeric_limits<float>::quiet_NaN();
        if (i == 12) invalid.stack = {items::stone, 1};
        if (i == 13) invalid.trident.reset();
        require(!copy.restore_fields(e.kind, invalid) && copy == e, "atomic rejection of foreign or inconsistent data");
    }
    t.returning = true;
    require(copy.restore_fields(e.kind, e.fields()) && copy == e && !copy.trident().pickup,
            "mob-owned return does not make the spear available to players");
    t.dealt_damage = false;
    require(entity_payload_fault(e).has_value(), "mob loyalty also waits for contact");
    t.dealt_damage = true;
    t.owner = {31, 47};
    t.mob_owner = {};
    t.pickup = 2;
    t.in_ground = false;
    t.returning = true;
    require(!entity_payload_fault(e), "a player trident can return after dealing damage");
    t.dealt_damage = false;
    require(entity_payload_fault(e).has_value(), "no premature return");
}

CIRCUIT_TEST("drowned records share zombie equipment without admitting a foreign kind or a second conversion") {
    using namespace circuit::contracts;
    static_assert(std::to_underlying(EntityKind::drowned) == 20);
    auto body = of(EntityKind::drowned);
    auto& z = body.drowned();
    z.baby = z.no_gravity = z.persistent = true;
    z.activity.target = {11, 22};
    z.activity.attack_delay = 5;
    ZombieProfile profile;
    profile.equipment[0] = {items::iron_sword, 1, 9};
    profile.drop_chances[0] = 2;
    require(z.loadout.set(profile) && body.zombie_family() && body.zombie().baby &&
            entity_kind_name(body.kind) == "minecraft:drowned" && !entity_payload_fault(body), "typed payload");
    auto copy = of(EntityKind::zombie);
    const auto fields = body.fields();
    require(fields.drowned && fields.zombie && !copy.restore_fields(EntityKind::zombie, fields) &&
            copy.restore_fields(EntityKind::drowned, fields) && body == copy, "kind round trip");
    for (const auto rule : {identity_rules, player_rules})
        require(!copy.has_active_kind(rule), "no old-rule drowned");
    for (int i = 0; i < 4; ++i) {
        auto invalid = fields;
        if (i == 0) invalid.zombie.reset();
        if (i == 1) invalid.drowned = false;
        if (i == 2) invalid.zombie->conversion_time = 0;
        if (i == 3) invalid.zombie->in_water_time = 600;
        require(!copy.restore_fields(body.kind, invalid) && body == copy, "no partial restore");
    }
    copy.kind = EntityKind::zombie;
    require(!copy.matches_kind(), "sharing a field layout never erases the species");
}

CIRCUIT_TEST("drowned loot matches the 192 deaths on both releases without advancing the zombie sequence") {
    // Seed zero after resetting minecraft:entities/drowned. The first
    // three groups use player damage. The last group uses generic damage.
    constexpr std::string_view flesh =
        "211210212102111121122112101212201002020021201121"
        "120122020212111021110122201100021122110012000110"
        "102122222222011011222020121101122022211121211121"
        "102011002212122112210102212021021012212001020000";
    static_assert(flesh.size() == 192);
    constexpr unsigned copper[] = {4, 9, 11, 15, 27, 35, 68, 73, 76, 78, 80, 82, 87, 88, 109, 114, 115, 122, 143};
    auto body = of(EntityKind::drowned);
    auto stream = RandomSequence::create(0, detail::drowned_hash, {});
    for (unsigned i = 0; i < flesh.size(); ++i) {
        body.drowned().baby = (i / 48) % 2;
        body.own_random = i + 1;
        const auto drop = detail::zombie_drops(body, stream, i < 144);
        const auto count = static_cast<unsigned>(flesh[i] - '0');
        const bool rare = std::ranges::find(copper, i) != std::end(copper);
        require(drop.kind == EntityKind::drowned && drop.count == unsigned(count != 0) + unsigned(rare), "one result per pool");
        if (count) require(drop.stacks[0].item == items::rotten_flesh && drop.stacks[0].count == count,
                           "exact flesh count");
        if (rare) require(drop.stacks[drop.count - 1] == ItemStack{items::copper_ingot, 1}, "one copper ingot");
        require(drop.experience == (i >= 144 ? 0 : body.drowned().baby ? 12 : 5), "age and player credit");
        stream = drop.sequence;
    }
    require(stream == RandomSequence{0xae558ef5bc275f4eULL, 0x7c8197d215439b19ULL}, "state after all rolls");
}

CIRCUIT_TEST("husk and wither skeleton loot follow distinct player and environmental sequences") {
    // Both releases reset each named table at seed zero. A separate
    // generic death series has no player-only rare-item roll.
    for (const bool player : {false, true}) {
        const std::string_view flesh = player ? "10121100021222220112200110011011" : "120112221011";
        const std::string_view bones = player ? "11000102122101120222210221100012" : "100022022001";
        const std::string_view coal = player ? "00010110010010000100010100000001" : "000000010101";
        auto husk = of(EntityKind::husk);
        auto wither = of(EntityKind::wither_skeleton);
        auto desert = RandomSequence::create(0, detail::husk_hash, {});
        auto fortress = RandomSequence::create(0, detail::wither_skeleton_hash, {});
        for (unsigned i = 0; i < flesh.size(); ++i) {
            const auto food = detail::zombie_drops(husk, desert, player);
            const auto fuel = detail::zombie_drops(wither, fortress, player);
            desert = food.sequence;
            fortress = fuel.sequence;
            unsigned a{}, b{};
            if (flesh[i] != '0')
                require(food.stacks[a++] == ItemStack{items::rotten_flesh, static_cast<std::uint8_t>(flesh[i] - '0')},
                        "flesh count");
            if (player && i == 19) require(food.stacks[a++] == ItemStack{items::iron_ingot, 1}, "rare iron");
            if (coal[i] == '1') require(fuel.stacks[b++] == ItemStack{items::coal, 1}, "positive coal roll");
            if (bones[i] != '0')
                require(fuel.stacks[b++] == ItemStack{items::bone, static_cast<std::uint8_t>(bones[i] - '0')},
                        "bone count");
            if (player && i == 3)
                require(fuel.stacks[b++] == ItemStack{items::wither_skeleton_skull, 1}, "rare skull");
            require(a == food.count && b == fuel.count && food.experience == (player ? 5 : 0) &&
                    fuel.experience == food.experience, "no other stacks or experience");
        }
    }
}

CIRCUIT_TEST("zombie loot matches both releases across a complete 136-kill sequence") {
    // Seed zero, no Looting. Each character counts flesh at the exact
    // feet of the corresponding death. XP and gear use other streams.
    constexpr std::string_view flesh =
        "00122202121222121112111221210102222200111021021001211011002020210120"
        "10112002021101001010002122110112122022001221200221110002021110212020";
    static_assert(flesh.size() == 136);
    auto actor = of(EntityKind::zombie);
    auto sequence = RandomSequence::create(0, detail::zombie_hash, {});
    for (unsigned i = 0; i < flesh.size(); ++i) {
        actor.own_random = i + 1;
        actor.zombie().baby = i % 2;
        const auto sample = detail::zombie_drops(actor, sequence, true);
        const auto count = static_cast<unsigned>(flesh[i] - '0');
        const auto rare = i == 92 ? items::potato : i == 114 ? items::iron_ingot : i == 128 ? items::carrot : 0;
        require(sample.count == unsigned(count != 0) + unsigned(rare != 0), "number of nonempty pools");
        if (count) require(sample.stacks[0].item == items::rotten_flesh && sample.stacks[0].count == count,
                           "flesh roll");
        if (rare) require(sample.stacks[sample.count - 1].item == rare, "rare pool order");
        require(sample.experience == (actor.zombie().baby ? 12 : 5) &&
                sample.reserve() == sample.count + (actor.zombie().baby ? 4 : 3), "reserve exact worst-case orb count");
        sequence = sample.sequence;
    }
    require(sequence == RandomSequence{0x957e5c74afd439dfULL, 0x61a26badaeb94c2cULL}, "state after the last roll");
}

CIRCUIT_TEST("zombie loot previews preserve gear, classify extra experience and never change the input stream") {
    auto actor = of(EntityKind::zombie);
    ZombieProfile p;
    p.equipment.fill({items::iron_helmet, 1, 16});
    p.drop_chances.fill(2.f);
    require(actor.zombie().loadout.set(p), "guaranteed gear");
    const auto original = actor;
    const auto rng = RandomSequence::create(0, detail::zombie_hash, {});
    const auto guaranteed = detail::zombie_drops(actor, rng, true);
    require(guaranteed.experience == 5 && guaranteed.count == 6 && actor == original, "no gear XP for guaranteed drops");
    for (unsigned i = 0; i < 6; ++i) require(guaranteed.stacks[i] == p.equipment[i], "exact item and wear");
    p.drop_chances.fill(1.f);
    require(actor.zombie().loadout.set(p), "ordinary gear");
    const auto normal = detail::zombie_drops(actor, rng, true);
    require(normal.count == 6 && normal.experience >= 11 && normal.experience <= 23 &&
            normal.sequence == guaranteed.sequence, "gear does not consume the named loot sequence");
    for (unsigned i = 0; i < 6; ++i)
        require(normal.stacks[i].item == items::iron_helmet && normal.stacks[i].damage > 0 &&
                normal.stacks[i].damage < items::max_damage(normal.stacks[i]), "wear leaves a usable item");
    const auto no_player = detail::zombie_drops(actor, rng, false);
    require(!no_player.count && !no_player.experience, "no ordinary gear or XP without a qualifying player");
}

CIRCUIT_TEST("zombie loot without player credit consumes only the flesh pool for 64 deaths") {
    constexpr std::string_view flesh = "0201102120200120112112212021122112121021121012212112201101120121";
    auto actor = of(EntityKind::zombie);
    ZombieProfile p;
    p.equipment[0] = {items::iron_sword, 1, 7};
    p.drop_chances[0] = 2.f;
    require(actor.zombie().loadout.set(p), "one guaranteed item");
    auto sequence = RandomSequence::create(0, detail::zombie_hash, {});
    for (const auto n : flesh) {
        const auto sample = detail::zombie_drops(actor, sequence, false);
        const auto count = static_cast<unsigned>(n - '0');
        require(!sample.experience && sample.count == 1U + unsigned(count != 0) &&
                sample.stacks[sample.count - 1] == p.equipment[0], "one exact sword and no experience");
        if (count) require(sample.stacks[0].item == items::rotten_flesh && sample.stacks[0].count == count,
                           "environment roll");
        sequence = sample.sequence;
    }
    require(sequence == RandomSequence{0xabe4e51237a2d49dULL, 0x51fcfe8ff1c4e7fcULL}, "state without player credit");
}

CIRCUIT_TEST("undead tags survive equipment changes and do not mutate a frozen actor") {
    for (auto kind : {EntityKind::zombie, EntityKind::skeleton}) {
        auto actor = of(kind);
        auto& gear = actor.undead().loadout;
        const auto tags = EntityTags::make({"guard", "town"}).value();
        gear.set_tags(tags);
        const auto tagged = actor;
        gear.set_arrival(51);
        UndeadProfile profile;
        profile.equipment[0] = {items::iron_sword, 1};
        require(gear.set(profile) && gear.present() && gear.tags() == tags, "loadout keeps tags");
        require(gear.set({}) && !gear.present() && gear.arrival() == 51 && gear.tags() == tags,
                "clearing gear preserves both independent fields");
        gear.set_arrival(0);
        require(actor == tagged, "tag-only projection after clearing rank");
        auto restored = of(kind);
        require(restored.restore_fields(kind, actor.fields()) && restored == actor, "tagged payload");
        gear.set_tags({});
        require(actor == of(kind) && tagged.undead().loadout.tags() == tags && restored == tagged,
                "clearing tags detaches only the live copy");
    }
}

CIRCUIT_TEST("zombie armor and weapons apply after the first turn and use the correct slots") {
    auto body = of(EntityKind::zombie);
    ZombieProfile p;
    p.equipment = {{{items::iron_sword, 1}, {items::shield, 1}, {items::iron_boots, 1}, {items::iron_leggings, 1},
                    {items::iron_chestplate, 1}, {items::iron_helmet, 1}}};
    require(body.zombie().loadout.set(p), "six pieces");
    require(detail::zombie_combat(body).armor == 2 && detail::zombie_combat(body).damage == 3, "birth modifiers");
    const std::array<float, 8> attacks{1, 2, 3, 4, 6, 7, 9, 10};
    const std::array<float, 8> bare{19.06f, 18.08f, 17.06f, 16.064f, 14.096f, 13.1119995f, 11.144f, 10.16f};
    const std::array<float, 8> iron{19.66f, 19.28f, 18.86f, 18.4f, 17.36f, 16.78f, 15.5f, 14.8f};
    for (std::size_t i = 0; i < attacks.size(); ++i) {
        auto fresh = body;
        auto equipped = body;
        equipped.tick_count = 1;
        require(detail::wound_zombie(fresh, attacks[i], true, true) && fresh.zombie().health == bare[i],
                "base two armor");
        require(detail::wound_zombie(equipped, attacks[i], true, true) && equipped.zombie().health == iron[i] &&
                equipped.zombie().loadout.get() == p, "iron pieces reduce the loss without durability wear");
    }
    body.tick_count = 1;
    require(detail::zombie_combat(body).armor == 17 && detail::zombie_combat(body).damage == 8, "full iron and sword");
    p.equipment[0] = {items::iron_shovel, 1};
    std::swap(p.equipment[2], p.equipment[3]);
    require(body.zombie().loadout.set(p) && detail::zombie_combat(body).armor == 10 &&
            detail::zombie_combat(body).damage == 6.5f, "slot mismatch and shovel");
}

CIRCUIT_TEST("zombie protection compares raw incoming damage before armor and keeps player credit") {
    auto body = of(EntityKind::zombie);
    auto& z = body.zombie();
    z.restored_hurt = 4;
    z.activity.idle_ticks = 600;
    require(detail::wound_zombie(body, 0, true, true) && z.health == 20.f && !z.activity.idle_ticks &&
            z.hurt_time == 10 && !z.restored_hurt && z.player_credit == 100, "thrown contact");
    z.hurt_time = 6;
    z.activity.idle_ticks = 4;
    require(detail::wound_zombie(body, 6, true, false) && z.health == 14.096f && z.hurt_time == 6 && !z.activity.idle_ticks &&
            z.player_credit == 100, "only the first impact starts protection");
    z.activity.idle_ticks = 2;
    const auto before = body;
    for (const auto invalid : {-1.f, 0.f, 6.f, std::numeric_limits<float>::infinity()})
        require(!detail::wound_zombie(body, invalid, true, false) && body == before, "no partial wound");
    require(z.activity.idle_ticks == 2, "rejected hits keep their idle clock");
    require(detail::wound_zombie(body, 7, false, false) && z.health == 13.096f, "one unarmored point");
    z.activity.arrow_fire = 151;
    z.aggressive = true;
    require(detail::wound_zombie(body, 49, false, false) && !z.health && !z.aggressive && !z.player_credit &&
            z.activity.arrow_fire == 151 && z.activity.last_hit == 20 && !entity_payload_fault(body),
            "death clears combat and preserves fire");
    require(!detail::wound_zombie(body, 99, false, true), "no second fatal hit");
}

CIRCUIT_TEST("zombie equipment is sparse and keeps each spawn modifier and release independent") {
    namespace c = circuit::contracts;
    WorldDump world;
    auto& actor = world.level(c::DimensionId::overworld).entities.emplace_back(of(EntityKind::zombie));
    auto& gear = actor.zombie().loadout;
    const auto plain = digest(world);
    require(!gear.present(), "empty equipment needs no allocation");
    ZombieProfile p;
    p.equipment[0] = {items::iron_sword, 1, 3};
    p.equipment[5] = {items::iron_helmet, 1};
    p.drop_chances = {.085f, 0.f, 1.f, .75f, 0.f, 2.f};
    p.follow_bonus = -0.;
    p.knockback_bonus = .02;
    p.reinforcements = .075;
    require(gear.set(p) && gear.get() == p && digest(world) != plain, "stored by value");
    const auto before = actor;
    const auto expected = digest(world);
    p.follow_bonus = 0.;
    require(gear.set(p) && actor != before && digest(world) != expected &&
            std::signbit(*before.zombie().loadout.get().follow_bonus), "the previous snapshot retains negative zero");
    const auto rejects = [&](auto change) {
        const auto held = actor;
        auto edited = p;
        change(edited);
        require(!gear.set(edited) && actor == held, "a rejected update cannot partially replace any slot");
    };
    rejects([](auto& x) { x.equipment[2].damage = 1; });
    rejects([](auto& x) { x.equipment[5].count = 2; });
    rejects([](auto& x) { x.drop_chances[4] = -0.f; });
    rejects([](auto& x) { x.drop_chances[4] = 2.01f; });
    rejects([](auto& x) { x.follow_bonus = std::numeric_limits<double>::infinity(); });
    rejects([](auto& x) { x.knockback_bonus = std::numeric_limits<double>::quiet_NaN(); });
    rejects([](auto& x) { x.reinforcements = -1.; });
    for (int release : {769, 772}) {
        p.equipment[5].components = c::ComponentPatch::make(release, {}, {1}, {});
        require(gear.set(p), "same release");
        auto copy = of(EntityKind::zombie);
        require(copy.restore_fields(actor.kind, actor.fields()) && copy == actor, "flat state retains equipment");
        for (auto id : {"java-1.21.4", "java-1.21.8"}) {
            const auto& bundle = **c::BundleRegistry::select_for_replay(id, c::portal_rules);
            require(actor.supports_zombie(bundle) == (bundle.protocol == release), "the profile fixes the component protocol");
            require(!actor.supports_zombie(**c::BundleRegistry::select_for_replay(id, c::player_rules)), "v15 only");
        }
        rejects([&](auto& x) { x.equipment[0].components = c::ComponentPatch::make(release == 769 ? 772 : 769, {}, {1}, {}); });
    }
    require(gear.set({}) && !gear.present() && digest(world) == plain, "removing the last state restores the original");
}

CIRCUIT_TEST("zombie records share hostile clocks but have separate rotation, health and water state") {
    namespace c = circuit::contracts;
    static_assert(sizeof(ZombiePayload) <= 112);
    static_assert(static_cast<unsigned>(EntityKind::zombie) == 18);
    WorldDump world;
    auto& actor = world.level(c::DimensionId::overworld).entities.emplace_back(of(EntityKind::zombie));
    const auto& descriptor = *entity_descriptor(actor.kind);
    auto& z = actor.zombie();
    const auto box = detail::entity_box(actor);
    require(descriptor.wire_type == "minecraft:zombie" && box.max_x == .3f && box.max_y == 1.95f &&
            z.eyes() == 1.74f && z.speed() == .23f && z.health == 20.f && z.in_water_time == -1 &&
            z.conversion_time == -1 && !actor.has_active_kind() && !animal_species(actor.kind),
            "an adult hostile uses the release dimensions and independent water counters");
    const auto plain = digest(world);
    z.baby = true;
    const auto baby = detail::entity_box(actor);
    require(baby.max_x == .15f && baby.max_y == .975f && z.eyes() == .93f &&
            z.speed() == static_cast<double>(.23f) * 1.5 && plain != digest(world), "baby bounds and speed");
    z.yaw = -179.f;
    z.pitch = 90.f;
    z.head_yaw = 241.f;
    z.health = 13.25f;
    z.in_water_time = 600;
    z.conversion_time = 299;
    z.hurt_time = 7;
    z.player_credit = 87;
    z.persistent = z.left_handed = z.can_pick_up_loot = z.can_break_doors = z.aggressive = true;
    z.activity = {{5, 9}, 9.5f, 600, 20, 60, 10, 9, 32767};
    const auto held = actor;
    auto copy = of(EntityKind::zombie);
    require(copy.restore_fields(actor.kind, actor.fields()) && copy == held && !entity_payload_fault(actor),
            "injury and target round trip");
    const auto changed = digest(world);
    z.activity.target.lo = 10;
    require(actor != held && changed != digest(world), "targets are persistent identities");
    actor = held;
    const auto invalid = [&](auto edit) {
        auto fields = held.fields();
        edit(fields);
        require(!actor.restore_fields(held.kind, fields) && actor == held, "atomic rejection of invalid zombie state");
    };
    invalid([](auto& f) { f.zombie.reset(); });
    invalid([](auto& f) { f.endermite.emplace(); });
    invalid([](auto& f) { f.animal.emplace(); });
    invalid([](auto& f) { f.stack = {items::stone, 1}; });
    invalid([](auto& f) { f.yaw = -0.f; });
    invalid([](auto& f) { f.zombie->health = -0.f; });
    invalid([](auto& f) { f.zombie->health = 20.01f; });
    invalid([](auto& f) { f.zombie->health = std::numeric_limits<float>::quiet_NaN(); });
    invalid([](auto& f) { f.zombie->head_yaw = std::numeric_limits<float>::infinity(); });
    invalid([](auto& f) { f.zombie->pitch = 91; });
    invalid([](auto& f) { f.zombie->player_credit = 101; });
    invalid([](auto& f) { f.zombie->restored_hurt = 1; });
    invalid([](auto& f) { f.zombie->death_time = 1; });
    invalid([](auto& f) { f.zombie->hurt_time = 0; });
    invalid([](auto& f) { f.zombie->in_water_time = -2; });
    invalid([](auto& f) { f.zombie->conversion_time = -2; });
    invalid([](auto& f) { f.zombie->activity.target = {}; });
    invalid([](auto& f) { f.zombie->activity.arrow_fire = 32768; });
    invalid([](auto& f) { f.zombie->activity.attack_delay = 21; });
    invalid([](auto& f) { f.zombie->activity.last_hit = 20.01f; });
    invalid([](auto& f) { f.zombie->activity.last_hit = -0.f; });
}

CIRCUIT_TEST("an endermite has an independent lifetime and rotation record") {
    static_assert(sizeof(EndermitePayload) <= 104);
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



CIRCUIT_TEST("zombified piglin drops match both releases over six groups of 64 kills") {
    // Seed zero after a reset of minecraft:entities/zombified_piglin.
    // Each digit packs rotten flesh (4), nugget (2), and ingot (1).
    // The fifth group used generic damage. The sixth used babies.
    constexpr std::string_view expected =
        "6444222040646266221622604464202404400642446264066404604242244606"
        "6646442206024206040263464624622466240620444464047602200620202262"
        "6426020022426040224406602644464242704446446604224622222062640642"
        "4662622656000442446406664442226202024636066604666220602424062664"
        "6022240222464046222246004266000406604662644066462662040660242206"
        "4042042236402602246004425204742626644626627604422222427602004464";
    auto body = of(EntityKind::zombified_piglin);
    auto sequence = RandomSequence::create(0, detail::piglin_hash, {});
    for (unsigned i = 0; i < expected.size(); ++i) {
        body.zombie().baby = i >= 320;
        const auto drop = detail::zombie_drops(body, sequence, i < 256 || i >= 320);
        require(drop.experience == (i < 256 ? 5 : i < 320 ? 0 : 12), "credit and age");
        unsigned code{};
        for (unsigned j = 0; j < drop.count; ++j) {
            const auto& item = drop.stacks[j];
            require(item.count == 1, "one drop from each pool");
            if (item.item == items::rotten_flesh) code += 4;
            else if (item.item == items::gold_nugget) code += 2;
            else {
                require(item.item == items::gold_ingot, "only the expected rare drop");
                ++code;
            }
        }
        require(code == static_cast<unsigned>(expected[i] - '0'), "ordered count in the official sequence");
        sequence = drop.sequence;
    }
    require(expected.size() == 384 && sequence.low() == 0x99f11057f41f5a24ULL &&
            sequence.high() == 0xb65b2a4d99fc3bffULL, "the next roll starts after the last credited baby");
}

CIRCUIT_TEST("skeleton drops match 192 release kills per table with and without player credit") {
    // Reset each named sequence in a seed-zero world. The first three
    // groups of 48 were credited and the fourth used generic damage.
    // Each byte is A plus ordinary arrows, three times bones and
    // nine times the number of special arrows.
    const auto check = [](EntityKind kind, SequenceIdHash key, std::string_view expected) {
        auto body = of(kind);
        auto sequence = RandomSequence::create(0, key, {});
        const ItemStack tipped{items::tipped_arrow, 1};
        require(expected.size() == 192, "all four groups captured");
        for (unsigned i = 0; i < expected.size(); ++i) {
            const auto drop = detail::zombie_drops(body, sequence, i < 144, tipped);
            require(drop.kind == kind && drop.experience == (i < 144 ? 5 : 0), "credit and named table");
            unsigned code{};
            for (unsigned j = 0; j < drop.count; ++j) {
                const auto& item = drop.stacks[j];
                if (item.item == items::arrow) code += item.count;
                else if (item.item == items::bone) code += 3 * item.count;
                else {
                    require(item == tipped, "only the expected tipped arrow");
                    code += 9;
                }
            }
            require(code == static_cast<unsigned>(expected[i] - 'A'), "release item counts");
            sequence = drop.sequence;
        }
    };
    check(EntityKind::skeleton, detail::skeleton_hash,
        "ACCEECBAHIHEAHEABEHBIDEABAIGIFEBADCCBEDFICHFCDGH"
        "CGFADDFHDBIBIFEIEDDHCABHIEGHHICDEDAGBCGECBAIGDIG"
        "BAFIDGHDAICAHFIAHIIDGHCDIABFAEIIDACDEIHDFEBBBBBB"
        "FEDGDDGBFGFDGABIGFBFFCCGBEIFCHDCECBABBIAIEIEIAGE");
    check(EntityKind::stray, detail::stray_hash,
        "CIRKQOEBQOGKIBOENCMNAAKBRMIQCRADGAKNFMDMJJBHAIIK"
        "QGEKEHHRLONCIMCACRAHDIIKHMAAECQPLHRQMEPNEPBJKDEO"
        "MJREFCHDQAAKBOGCFMNBACJCRHEBJJICCRLKBILQABDHAERP"
        "FBHFIBAIAAGBAIADEGGHEFHDEBEGBBIBFDABAEIHFHBEHDII");
    check(EntityKind::bogged, detail::bogged_hash,
        "AIJOMRHNEONLKOOAAKDJHAAQRIPKMQNRELROLCMLLBQLMCCB"
        "AJJKDFKIIMPJFLHKHAALOEFPRJMBQOMEKFGMOEQROOAHDQCC"
        "CCRNQCAIFAFRDCOMCDLHQRPQIDRQKEDKRIKKPIQAPOANMLMI"
        "AECCGIBFBCHGBDFABBHDHCFCBEGBGIEAEFHDGBFABBAEIBCE");
}

CIRCUIT_TEST("ground summon admission precedes seeding and never admits a foreign or mismatched body") {
    using namespace circuit::contracts;
    for (auto kind : {EntityKind::creeper, EntityKind::spider, EntityKind::cave_spider,
                      EntityKind::silverfish, EntityKind::iron_golem, EntityKind::slime,
                      EntityKind::magma_cube, EntityKind::enderman, EntityKind::warden,
                      EntityKind::blaze, EntityKind::ghast, EntityKind::witch, EntityKind::cat, EntityKind::breeze}) {
        Entity fresh{kind};
        require(!fresh.has_active_kind(portal_rules) && fresh.may_spawn_ground(portal_rules) &&
                !fresh.may_spawn_ground(player_rules), "only the intended release can start this species");
        fresh.assign_spawn_id({41});
        require(fresh.has_active_kind(portal_rules) && !fresh.has_active_kind(player_rules),
                "runtime still requires a species-specific record and stream");
        fresh.kind = kind == EntityKind::ghast ? EntityKind::blaze : EntityKind::ghast;
        require(!fresh.may_spawn_ground(portal_rules) && !fresh.has_active_kind(portal_rules),
                "a mismatched body is invalid even with a stream");
    }
    for (auto kind : {EntityKind::cow, EntityKind::ender_dragon, EntityKind::fireball, EntityKind::arrow,
                      EntityKind::zombie, EntityKind::item})
        require(!Entity{kind}.may_spawn_ground(portal_rules), "other families use their own admission");
}

CIRCUIT_TEST("breezes retain finite memories and reject ambiguous attribute order") {
    using namespace circuit::contracts;
    static_assert(spawn_egg_kind(items::breeze_spawn_egg) == EntityKind::breeze);
    Entity e{EntityKind::breeze};
    auto& body = e.mob();
    require(body.health == 30.f && body.valid(e.kind), "base health and brain");
    auto& b = body.edit_breeze();
    b.reversed_attributes = true;
    require(!body.valid(e.kind), "can't reverse an empty list");
    b.speed_attribute = true;
    require(!body.valid(e.kind), "can't reverse a single attribute");
    body.follow_bonus = .023;
    b.landing = BlockPos{3, 45, -2};
    b.inhaling = 1;
    require(body.valid(e.kind), "the final inhale turn includes a target");
    auto copy = e;
    copy.mob().edit_breeze().landing.reset();
    require(!copy.mob().valid(copy.kind) && e.mob().valid(e.kind), "destination required without aliasing");
    copy = e;
    copy.mob().edit_breeze().sliding = 1;
    require(!copy.mob().valid(copy.kind), "slide and jump cannot coincide");
    b.charging = b.recovering = 1;
    require(!body.valid(e.kind), "cannot start and finish a shot simultaneously");
}

CIRCUIT_TEST("wind charges have separate identities and no fireball item or explosion power") {
    using namespace circuit::contracts;
    for (auto kind : {EntityKind::wind_charge, EntityKind::breeze_wind_charge}) {
        auto shot = of(kind);
        require(shot.directional_projectile() && shot.wind_charge() && !shot.fireball_family() &&
                shot.has_active_kind(portal_rules) && !shot.has_active_kind(player_rules) &&
                !entity_payload_fault(shot), "enabled for the portal rule set");
        shot.fireball().power = 1;
        require(entity_payload_fault(shot).has_value(), "wind charges cannot carry fireball power");
        shot.fireball().power = 0;
        shot.fireball().item = {items::fire_charge, 1};
        require(entity_payload_fault(shot).has_value(), "wind charges have no Item tag");
    }
}

CIRCUIT_TEST("swamp hut residents acquire stable streams and persistent species before receiving identities") {
    using namespace circuit::contracts;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        LevelRandom a(5978), b(5978);
        const auto witch = hut_resident(EntityKind::witch, {1.5, 67., 1.5}, a, bundle);
        auto cat = hut_resident(EntityKind::cat, {2.5, 67., 1.5}, a, bundle);
        require(witch == hut_resident(EntityKind::witch, witch.position, b, bundle) &&
                cat == hut_resident(EntityKind::cat, cat.position, b, bundle), "repeatable column order");
        require(witch.seeded && cat.seeded && !witch.id.value && !cat.id.value && a.draws() == 4 &&
                witch.own_random != cat.own_random && !entity_payload_fault(witch) && !entity_payload_fault(cat),
                "per-actor streams and no provisional IDs");
        require(witch.mob().persistent && witch.mob().witch().can_join_raid && witch.mob().follow_bonus &&
                cat.mob().persistent && cat.mob().cat().profile.variant == CatVariant::all_black &&
                !cat.mob().cat().profile.owner && cat.mob().follow_bonus, "hut defaults");
        require(cat.mob().cat().cooled == (bundle.protocol == 769) &&
                witch.mob().witch().cooled == cat.mob().cat().cooled, "pre-tick fire in the structure");
        LevelRandom sample(821);
        for (int i = 0; i < 64; ++i) {
            const auto other = hut_resident(EntityKind::cat, cat.position, sample, bundle, false, 96002);
            require(other.mob().cat().profile.variant != CatVariant::all_black, "untagged at new moon");
        }
        const auto saved = cat.own_random;
        cat.assign_spawn_id(EntityId{123});
        require(cat.own_random == saved, "installation does not replace the resident stream");
        bool rejected = false;
        try { (void)hut_resident(EntityKind::ghast, witch.position, a, bundle); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected && a.state() == b.state(), "invalid residents do not advance a structure stream");
    }
}

CIRCUIT_TEST("cat records distinguish owner identity, growth, courtship and ordered sitting") {
    static_assert(spawn_egg_kind(items::cat_spawn_egg) == EntityKind::cat);
    static_assert(spawn_egg_kind(items::witch_spawn_egg) == EntityKind::witch);
    Entity body{EntityKind::cat};
    auto& m = body.mob();
    auto& c = m.edit_cat();
    require(m.health == 10.f && !c.profile.owner && c.profile.variant == circuit::contracts::CatVariant::black,
            "explicit empty tag");
    c.profile.owner.emplace();
    c.profile.sitting = true;
    c.profile.in_love = 600;
    c.courtship = 59;
    require(!m.valid(body.kind), "courtship has an identity");
    c.mate.low = 1;
    require(m.valid(body.kind) && !c.sitting_pose, "a sitting order can precede the posture");
    const auto copy = body;
    c.profile.collar = 16;
    require(!m.valid(body.kind) && copy.mob().cat().profile.collar == 14, "isolated dye and range");
    m.edit_witch().can_join_raid = true;
    require(!m.valid(body.kind), "species role is exclusive");
}

CIRCUIT_TEST("a witch splash names a persistent caster and cannot masquerade as another origin") {
    auto e = of(EntityKind::splash);
    auto& shot = *e.splash().thrown;
    e.splash().set_mob_owner({15, 10});
    require(entity_payload_fault(e).has_value(), "no player and mob overlap");
    shot.owner = {};
    require(!entity_payload_fault(e), "launch in progress");
    const auto saved = e.fields();
    Entity restored;
    require(restored.restore_fields(e.kind, saved) &&
            restored.splash() == e.splash(), "creator UUID survives sparse field transport");
    require(!restored.restore_fields(EntityKind::egg, saved), "no witch eggs");
    shot.extinguished = true;
    require(entity_payload_fault(e).has_value(), "legacy fire timer cannot precede launch");
    shot.launched = true;
    require(!entity_payload_fault(e) && !shot.valid_origin(), "creature history differs from older player records");
    shot.ownerless = true;
    require(entity_payload_fault(e).has_value(), "not an unowned summon");
    shot.ownerless = false;
    e.uuid = e.splash().mob_owner();
    require(entity_payload_fault(e).has_value(), "a projectile cannot be its own shooter");
}

CIRCUIT_TEST("breeze launch heights and shifted wind charge contact box") {
    const auto* d = entity_descriptor(EntityKind::breeze);
    require(d && d->width == .6f && d->height == 1.77f, "breeze dimensions");
    for (auto kind : {EntityKind::wind_charge, EntityKind::breeze_wind_charge}) {
        Entity shot{kind};
        const auto box = entity_bounds(shot);
        require(box.min_y == -.15 && box.max_y == -.15 + .3125f, "origin is above the contact base");
    }
}

CIRCUIT_TEST("wind charges share directional motion while excluding item and burn payloads") {
    for (const auto kind : {EntityKind::wind_charge, EntityKind::breeze_wind_charge}) {
        Entity e{kind};
        auto& f = e.fireball();
        require(e.directional_projectile() && !e.fireball_family() && f.valid(kind) && !f.acceleration,
                "launched charges have zero acceleration");
        f.acceleration = .1;
        require(f.valid(kind), "command acceleration");
        f.item = {items::fire_charge, 1};
        require(!f.valid(kind), "no embedded item");
        f.item = {};
        f.power = 1;
        require(!f.valid(kind), "no fireball yield");
        f.power = 0;
        f.launched = f.in_water = true;
        require(!f.valid(kind), "water cannot initiate fireball drag");
    }
}

CIRCUIT_TEST("breeze memories distinguish the final turn from an absent clock") {
    static_assert(sizeof(GroundMobPayload) <= 176);
    Entity actor{EntityKind::breeze};
    auto& m = actor.mob();
    auto& a = m.edit_breeze();
    a.inhaling = 1;
    require(!m.valid(actor.kind), "no destination");
    a.landing = {1, 2, 3};
    require(m.health == 30.f && m.valid(actor.kind), "last visible turn");
    auto copy = actor;
    a.inhaling = 12;
    require(!m.valid(actor.kind) && copy.mob().breeze().inhaling == 1, "bounded independent memory");
    copy.mob().edit_cat();
    require(!copy.mob().valid(actor.kind), "wrong role");
}

CIRCUIT_TEST("witch drinking and airborne attacks cannot occupy the same role") {
    static_assert(sizeof(GroundMobPayload) <= 176);
    Entity caster{EntityKind::witch};
    auto& m = caster.mob();
    auto& w = m.edit_witch();
    w.can_join_raid = true;
    w.drink = WitchDrink::healing;
    w.remaining = 32;
    require(m.health == 26.f && m.valid(caster.kind), "first sip");
    const auto copy = caster;
    ++w.remaining;
    require(!m.valid(caster.kind) && copy.mob().witch().remaining == 32, "bounded duration and independent copies");
    w.remaining = 1;
    w.drink = WitchDrink::none;
    require(!m.valid(caster.kind), "an item is required throughout the action");
    m.edit_airborne().power = 1;
    require(!m.valid(caster.kind) && copy.mob().valid(caster.kind), "wrong role");
}

CIRCUIT_TEST("blaze and ghast records isolate aim, volley progress and acceleration") {
    static_assert(sizeof(GroundMobPayload) <= 176);
    Entity blaze{EntityKind::blaze};
    auto& a = blaze.mob().edit_airborne();
    a.volley = 1;
    a.next_shot = 60;
    require(blaze.mob().valid(blaze.kind), "first charge");
    const auto saved = blaze;
    a.volley = 3;
    require(saved.mob().airborne().volley == 1 && !blaze.mob().valid(blaze.kind), "later bursts wait six");
    a.next_shot = 6;
    require(blaze.mob().valid(blaze.kind) && !blaze.mob().valid(EntityKind::silverfish), "isolated state");
    Entity ghost{EntityKind::ghast};
    auto& g = ghost.mob().edit_airborne();
    g.destination = Vec3{1., -56., 2.};
    g.charge = 19;
    require(ghost.mob().valid(ghost.kind) && g.charging() && g.power == 1, "ready to discharge");
    ++g.charge;
    require(!ghost.mob().valid(ghost.kind), "unspent shot");
}

CIRCUIT_TEST("directional projectiles preserve ownership and reject foreign power and item fields") {
    static_assert(sizeof(FireballPayload) <= sizeof(ArrowPayload));
    for (auto kind : {EntityKind::dragon_fireball, EntityKind::small_fireball, EntityKind::fireball}) {
        auto shot = of(kind);
        auto& f = shot.fireball();
        f.owner = {7, 8};
        f.acceleration = -.1;
        f.launched = f.left_owner = f.in_water = true;
        f.yaw = 324;
        f.pitch = -18.f;
        f.fire = -1;
        f.silent = true;
        f.tags = EntityTags::make({"hot"}).value();
        Entity copy;
        require(copy.restore_fields(kind, shot.fields()) && copy.fireball() == f &&
                shot.projectile_tags() == f.tags, "lossless typed state");
        f.power = 9;
        require(!copy.restore_fields(kind, shot.fields()), "unbounded explosion");
        f.power = 1;
        require(f.valid(kind) == (kind == EntityKind::fireball), "only a large fireball explodes");
        f.power = 0;
        f.item = {};
        require(f.valid(kind) == (kind == EntityKind::dragon_fireball), "only the dragon has no item");
        f.acceleration = 4.;
        require(!f.valid(kind), "unsafe acceleration");
    }
}

CIRCUIT_TEST("dragon clouds retain their exact mode without changing creeper cloud validation") {
    static_assert(sizeof(AreaCloudPayload) <= sizeof(ArrowPayload));
    AreaCloudPayload cloud{.radius = 3.f, .dragon_mode = DragonCloud::impact};
    require(cloud.valid() && cloud.lifetime() == 620 && !cloud.waiting(), "unowned projectile impact");
    cloud.age = 19;
    require(cloud.waiting(), "last waiting turn");
    cloud.age = 20;
    cloud.radius += 4.f / 600.f;
    cloud.victims = {{0, 1, 40, false}, {2, 3, 40, true}};
    require(cloud.valid() && !cloud.waiting(), "first damage pulse");
    cloud.victims.push_back(cloud.victims.back());
    require(!cloud.valid(), "duplicate victim");
    cloud.victims.clear();
    cloud.dragon_mode = DragonCloud::perched;
    cloud.radius = 5.f;
    require(!cloud.valid(), "a perch has an owner");
    cloud.dragon_owner = {1, 2};
    cloud.age = 219;
    require(cloud.valid() && cloud.lifetime() == 220, "perch lifetime");
    ++cloud.age;
    require(!cloud.valid(), "expired perch");
    cloud.dragon_mode = DragonCloud::none;
    require(!cloud.valid(), "no foreign owner on a creeper cloud");
}

CIRCUIT_TEST("warden ownership isolates suspicion lists and in-flight signals from shared ground records") {
    static_assert(static_cast<unsigned>(EntityKind::warden) == 44);
    static_assert(sizeof(GroundMobPayload) <= 176);
    auto mob = of(EntityKind::warden);
    require(mob.has_active_kind(circuit::contracts::portal_rules) && !mob.has_active_kind(), "seeded versioned entry");
    mob.seeded = false;
    require(!mob.has_active_kind(circuit::contracts::portal_rules), "no empty random stream");
    mob.seeded = true;
    require(mob.mob().health == 500.f && !entity_payload_fault(mob), "full health");
    auto& state = mob.mob().warden.edit();
    state.dig_cooldown = 1200;
    state.suspects.push_back({{2, 3}, 80});
    state.pending = vibration::Pending{{vibration::Event::step, {.5, -60., 1.5}, {9, 10}}, 3.25f, 11, 0};
    Entity copy;
    require(copy.restore_fields(mob.kind, mob.fields()) && copy.mob() == mob.mob(), "full listener");
    auto& other = copy.mob().warden.edit();
    other.suspects[0].anger = 15;
    require(state.suspects.front().anger == 80 && copy.mob() != mob.mob(), "independent copy");
    other.suspects.push_back(other.suspects.front());
    require(!copy.mob().valid(copy.kind), "duplicate uuid");
    other.suspects.pop_back();
    other.pending->delay = 2;
    require(!copy.mob().valid(copy.kind), "selection and travel conflict");
    other.pending.reset();
    other.action = WardenAction::dig;
    other.action_ticks = WardenState::duration(WardenAction::dig);
    require(copy.mob().valid(copy.kind), "opening pose is part of the dig countdown");
    ++other.action_ticks;
    require(!copy.mob().valid(copy.kind), "digging duration");
    require(!mob.mob().valid(EntityKind::iron_golem), "foreign clocks");
}

CIRCUIT_TEST("enderman fields keep the carried state and pending stare separate from a golem") {
    static_assert(static_cast<unsigned>(EntityKind::enderman) == 42);
    auto mob = of(EntityKind::enderman);
    auto& m = mob.mob();
    require(m.health == 40.f && !entity_payload_fault(mob), "full health and a distinct payload");
    mob.seeded = true;
    require(mob.has_active_kind(circuit::contracts::portal_rules) &&
            !mob.has_active_kind(circuit::contracts::player_rules), "endermen only enter the activated rules");
    m.enderman.restored_hurt = 10;
    require(m.valid(mob.kind), "a cold wound without a damage guard");
    m.hurt_time = 1;
    require(!m.valid(mob.kind), "a live damage guard cannot overlap a cold clock");
    m.hurt_time = m.enderman.restored_hurt = 0;
    m.enderman.carried = blocks::stone();
    m.enderman.stared = true;
    m.enderman.gaze_ticks = 3;
    m.activity.target = {9, 19};
    Entity copy;
    require(copy.restore_fields(EntityKind::enderman, mob.fields()) && copy.mob() == m,
            "full block identity and pending gaze");
    require(!copy.restore_fields(EntityKind::iron_golem, mob.fields()), "wrong ground identity");
    m.enderman.aggressive = true;
    require(!m.valid(mob.kind), "a pending stare has not attacked");
    m.enderman.aggressive = false;
    m.enderman.carried = BlockState::unloaded_sentinel();
    require(!m.valid(mob.kind), "an unloaded sentinel is never carried");
}

CIRCUIT_TEST("husk and wither skeleton restore retain their own undead species") {
    static_assert(static_cast<unsigned>(EntityKind::husk) == 40 && static_cast<unsigned>(EntityKind::wither_skeleton) == 41);
    const auto husk = of(EntityKind::husk), wither = of(EntityKind::wither_skeleton);
    require(husk.zombie_family() && wither.skeleton_family() && husk.fields().husk &&
            wither.fields().skeleton_type == circuit::contracts::SkeletonSpecies::wither_skeleton,
            "distinct descriptors and typed fields");
    Entity copy;
    require(copy.restore_fields(EntityKind::husk, husk.fields()) && copy.zombie() == husk.zombie() &&
            !copy.restore_fields(EntityKind::zombie, husk.fields()) &&
            !copy.restore_fields(EntityKind::husk, of(EntityKind::zombie).fields()), "no cross-species zombies");
    require(copy.restore_fields(EntityKind::wither_skeleton, wither.fields()) && copy.skeleton() == wither.skeleton() &&
            !copy.restore_fields(EntityKind::skeleton, wither.fields()) &&
            !copy.restore_fields(EntityKind::wither_skeleton, of(EntityKind::stray).fields()), "no cross-species archers");
    auto bad = wither.fields();
    bad.skeleton->conversion_time = 3;
    require(!copy.restore_fields(EntityKind::wither_skeleton, bad), "only skeletons can convert to strays");
}

CIRCUIT_TEST("slime dimensions and landing memory remain distinct from fixed ground bodies") {
    static_assert(static_cast<unsigned>(EntityKind::slime) == 38 && static_cast<unsigned>(EntityKind::magma_cube) == 39);
    for (const auto kind : {EntityKind::slime, EntityKind::magma_cube}) {
        WorldDump world;
        auto& e = world.level(circuit::contracts::DimensionId::overworld).entities.emplace_back(of(kind));
        require(e.slime_family() && e.mob().health == 1.f && e.mob().slime.size == 1, "one block multiplier");
        require(e.has_active_kind(circuit::contracts::portal_rules) &&
                !e.has_active_kind(circuit::contracts::player_rules) && !e.has_active_kind(),
                "only v15 may advance slimes");
        e.mob().slime = {127, 29, 99, true};
        e.mob().health = 1024.f;
        const auto profile = ground_body(e);
        require(profile.width == .52f * 127 && profile.height == profile.width &&
                profile.eyes == .325f * 127 && profile.health == 1024.f, "physical and health caps");
        Entity copy;
        require(copy.restore_fields(kind, e.fields()) && copy.mob() == e.mob(), "state preserved");
        const auto before = digest(world);
        e.mob().slime.was_on_ground = false;
        require(before != digest(world), "landing edge is durable");
        for (const auto invalid : {SlimeState{}, SlimeState{128}, SlimeState{43, 117}, SlimeState{40, 20, 100}}) {
            auto f = e.fields();
            f.mob->slime = invalid;
            require(!copy.restore_fields(kind, f), "invalid jump state");
        }
        auto other = of(EntityKind::iron_golem).fields();
        other.mob->slime.size = 1;
        require(!copy.restore_fields(EntityKind::iron_golem, other), "foreign size");
    }
}

CIRCUIT_TEST("silverfish and iron golem fields preserve targets, timers and independent payload slots") {
    using namespace circuit::contracts;
    static_assert(static_cast<unsigned>(EntityKind::silverfish) == 36 && static_cast<unsigned>(EntityKind::iron_golem) == 37);
    static_assert(sizeof(GroundMobPayload) <= 176);
    for (const auto kind : {EntityKind::silverfish, EntityKind::iron_golem}) {
        const bool iron = kind == EntityKind::iron_golem;
        WorldDump world;
        auto& e = world.level(DimensionId::overworld).entities.emplace_back(of(kind));
        auto& m = e.mob();
        require(e.has_ground_body() && !e.spider_or_creeper() && !e.has_active_kind() &&
                !e.has_active_kind(player_rules) && !entity_payload_fault(e) &&
                m.health == (iron ? 100.f : 8.f), "species defaults and old rules");
        require(e.has_active_kind(portal_rules), "both ground mobs run with the seeded v15 rules");
        auto unseeded = e;
        unseeded.seeded = false;
        require(!unseeded.has_active_kind(portal_rules), "unseeded ground mob");
        const auto original = digest(world);
        if (iron) m.player_created = true;
        else m.wake_ticks = 20;
        require(digest(world) != original, "behavior fields are visible in digests");
        m.tags = *EntityTags::make({"below", "village"});
        m.follow_bonus = -.02;
        m.victim = {7, 8};
        m.health -= .25f;
        m.hurt_time = 10;
        m.activity.last_hit = 3.f;
        m.activity.attack_delay = 20;
        m.player_credit = 100;
        Entity copy = of(EntityKind::item);
        copy.seeded = true;
        require(copy.restore_fields(kind, e.fields()) && copy.mob() == m && !entity_payload_fault(copy),
                "fully populated species");
        const auto before = copy;
        auto reject = [&](auto change) {
            auto fields = e.fields();
            change(*fields.mob);
            require(!copy.restore_fields(kind, fields) && copy == before, "rejected without modifying original");
        };
        reject([&](auto& bad) { bad.health = iron ? 100.01f : 8.01f; });
        reject([](auto& bad) { bad.no_ai = true; });
        reject([](auto& bad) { bad.wake_ticks = 21; });
        reject([](auto& bad) { bad.activity.target = {42, 1}; });
        reject([](auto& bad) { bad.angry_at = {42, 1}; bad.anger_time = 700; });
        require(!copy.restore_fields(iron ? EntityKind::silverfish : EntityKind::iron_golem, e.fields()) &&
                !copy.restore_fields(EntityKind::creeper, e.fields()) && copy == before, "retagging forbidden");
        if (iron) {
            m.victim = {};
            m.player_created = false;
            m.angry_at = m.activity.target = {3, 4};
            m.anger_time = 780;
            require(!entity_payload_fault(e), "naturally hostile after provocation");
            m.activity.target = {5, 4};
            require(entity_payload_fault(e).has_value(), "anger cannot select an unrelated player");
        }
    }
}

CIRCUIT_TEST("spiders retain separate species, climbing, targeting and injury records") {
    using namespace circuit::contracts;
    static_assert(static_cast<unsigned>(EntityKind::spider) == 34 && static_cast<unsigned>(EntityKind::cave_spider) == 35);
    static_assert(sizeof(SpiderPayload) <= sizeof(ArrowPayload));
    for (const auto kind : {EntityKind::spider, EntityKind::cave_spider}) {
        WorldDump world;
        auto& e = world.level(DimensionId::overworld).entities.emplace_back(of(kind));
        auto& m = e.spider();
        const bool cave = kind == EntityKind::cave_spider;
        require(!e.has_active_kind() && !e.has_active_kind(player_rules) && !entity_payload_fault(e) &&
                m.health == (cave ? 12.f : 16.f), "distinct bounded health and old release refusal");
        const auto original = digest(world);
        m.climbing = true;
        require(digest(world) != original, "wall contact survives into the following turn");
        m.tags = *EntityTags::make({"wall", "web"});
        m.follow_bonus = -.02;
        m.head_yaw = 40.f;
        m.health = 8.5f;
        m.hurt_time = 10;
        m.activity.last_hit = 6.f;
        m.activity.target = {17, 41};
        m.activity.attack_delay = 11;
        m.activity.unseen = 12;
        m.activity.waypoint = 2;
        m.player_credit = 90;
        Entity copy = of(EntityKind::item);
        copy.seeded = true;
        require(copy.restore_fields(kind, e.fields()) && copy.spider() == m && !entity_payload_fault(copy),
                "spider fields survive together");
        const auto before = copy;
        const auto other = cave ? EntityKind::spider : EntityKind::cave_spider;
        require(!copy.restore_fields(other, e.fields()) && copy == before, "overlapping values cannot change species");
        const auto reject = [&](auto change) {
            auto value = e.fields();
            change(*value.spider);
            require(!copy.restore_fields(kind, value) && copy == before, "malformed spider fields fail atomically");
        };
        reject([&](auto& v) { v.health = cave ? 12.25f : 16.25f; });
        reject([](auto& v) { v.health = -0.f; });
        reject([](auto& v) { v.hurt_time = 0; });
        reject([](auto& v) { v.no_ai = true; });
        reject([](auto& v) { v.activity.attack_delay = 21; });
        reject([](auto& v) { v.activity.target = {}; });
        reject([](auto& v) { v.follow_bonus = std::numeric_limits<double>::infinity(); });
    }
}

CIRCUIT_TEST("creeper records keep the fuse and both directions of a live countdown") {
    using namespace circuit::contracts;
    static_assert(static_cast<unsigned>(EntityKind::creeper) == 31 && static_cast<unsigned>(EntityKind::ominous_item_spawner) == 55 &&
                  static_cast<unsigned>(EntityKind::happy_ghast) == 75 &&
                  static_cast<unsigned>(EntityKind::illusioner) == 81 &&
                  static_cast<unsigned>(EntityKind::evoker_fangs) == 82 &&
                  static_cast<unsigned>(EntityKind::phantom) == 88 && static_cast<unsigned>(EntityKind::wither_skull) == 89 &&
                  static_cast<unsigned>(EntityKind::shulker_bullet) == 90 &&
                  static_cast<unsigned>(EntityKind::bat) == 91 &&
                  static_cast<unsigned>(EntityKind::wandering_trader) == 111 &&
                  static_cast<unsigned>(EntityKind::item_frame) == 112 &&
                  static_cast<unsigned>(EntityKind::glow_item_frame) == 113 &&
                  static_cast<unsigned>(EntityKind::painting) == 114 &&
                  static_cast<unsigned>(EntityKind::interaction) == 115 &&
                  static_cast<unsigned>(EntityKind::marker) == 116 &&
                  static_cast<unsigned>(EntityKind::item_display) == 117 &&
                  static_cast<unsigned>(EntityKind::block_display) == 118 &&
                  static_cast<unsigned>(EntityKind::text_display) == 119 &&
                  static_cast<unsigned>(EntityKind::giant) == 120 &&
                  static_cast<unsigned>(EntityKind::creaking) == 121 &&
                  static_cast<unsigned>(EntityKind::eye_of_ender) == 122 && entity_kind_count == 123);
    static_assert(sizeof(CreeperPayload) <= sizeof(ArrowPayload));
    WorldDump world;
    auto& e = world.level(DimensionId::overworld).entities.emplace_back(of(EntityKind::creeper));
    require(!entity_payload_fault(e) && !e.has_active_kind(player_rules) && !e.undead_family(),
            "a living hostile requires v15");
    auto& m = e.creeper();
    require(m.fuse == 30 && m.explosion_radius == 3 && m.swell_dir == -1 && !m.swell &&
            !m.powered && !m.ignited && m.health == 20.f, "ordinary spawn defaults");
    m.tags = *EntityTags::make({"a", "b"});
    m.follow_bonus = -.045;
    m.yaw = 178.5f;
    m.head_yaw = -59.f;
    m.pitch = 2.f;
    m.health = 17.f;
    m.hurt_time = 3;
    m.activity.last_hit = 3.f;
    m.activity.target = {17, 41};
    m.activity.arrow_fire = 100;
    m.activity.unseen = 12;
    m.activity.waypoint = 2;
    m.player_credit = 90;
    m.swell = 29;
    m.powered = true;
    const auto original = digest(world);
    m.swell_dir = 1;
    require(digest(world) != original, "a reversal changes the next turn");
    m.ignited = true;
    Entity copy = of(EntityKind::item);
    copy.seeded = true;
    require(copy.restore_fields(e.kind, e.fields()) && copy.creeper() == m && !entity_payload_fault(copy),
            "the targeting and ignition records survive together");
    const auto before = copy;
    const auto reject = [&](auto change) {
        auto value = e.fields();
        change(*value.creeper);
        require(!copy.restore_fields(e.kind, value) && copy == before, "malformed fields fail atomically");
    };
    reject([](auto& c) { c.no_ai = true; });
    reject([](auto& c) { c.swell = 30; });
    reject([](auto& c) { c.swell_dir = 0; });
    reject([](auto& c) { c.explosion_radius = 9; });
    reject([](auto& c) { c.health = -0.f; });
    reject([](auto& c) { c.health = 20.01f; });
    reject([](auto& c) { c.hurt_time = 0; });
    reject([](auto& c) { c.activity.arrow_fire = 32768; });
    reject([](auto& c) { c.follow_bonus = std::numeric_limits<double>::quiet_NaN(); });
    require(!copy.restore_fields(EntityKind::zombie, e.fields()) && copy == before,
            "a hostile cannot be relabeled as an undead attacker");
    m.fuse = std::numeric_limits<std::int16_t>::min();
    m.swell = 0;
    require(!entity_payload_fault(e), "a signed short fuse can be waiting for its first turn");
}

CIRCUIT_TEST("fish forms retain unknown 769 patterns but require canonical 772 data") {
    using namespace circuit::contracts;
    static_assert(normalized_tropical_variant(0x0f0f0501) == 0x0f0f0501);
    static_assert(normalized_tropical_variant(0x0f0f0601) == 0x0f0f0000);
    static_assert(normalized_tropical_variant(0x00010102) == 0x00010000);
    static_assert(normalized_tropical_variant(0x00100001) == 1);
    static_assert(normalized_tropical_variant(0x10010500) == 0x00010500);
    static_assert(normalized_tropical_variant(-1) == 0);
    const auto& old = **BundleRegistry::select_for_replay("java-1.21.4", portal_rules);
    const auto& now = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    const auto& earlier = **BundleRegistry::select_for_replay("java-1.21.4", player_rules);
    static_assert(fish_bucket_kind(items::cod_bucket) == EntityKind::cod);
    static_assert(fish_bucket_kind(items::salmon_bucket) == EntityKind::salmon);
    static_assert(fish_bucket_kind(items::tropical_fish_bucket) == EntityKind::tropical_fish);
    static_assert(fish_bucket_kind(items::pufferfish_bucket) == EntityKind::pufferfish);
    static_assert(!fish_bucket_kind(items::water_bucket) &&
                  fish_bucket_kind(items::axolotl_bucket) == EntityKind::axolotl &&
                  fish_bucket_kind(items::tadpole_bucket) == EntityKind::tadpole);
    auto f = of(EntityKind::tropical_fish);
    f.fish().fire = -1;
    require(f.supports_fish(old) && !f.supports_fish(now), "the 769 water reset is release-specific");
    f.fish().fire = 0;
    f.fish().variant = -1;
    require(f.supports_fish(old) && !f.supports_fish(now) && !f.supports_fish(earlier), "old raw variant");
    f.fish().variant = 0x0f0f0501;
    require(f.supports_fish(old) && f.supports_fish(now) && !f.supports_fish(earlier), "last common form");
}


CIRCUIT_TEST("enderman loot uses a separate named draw and does not reroll cargo") {
    const auto body = [] {
        auto e = of(EntityKind::enderman);
        e.mob().enderman.carried = blocks::stone();
        return e;
    }();
    constexpr std::string_view pearls = "01011001111";
    for (std::size_t i = 0; i < pearls.size(); ++i) {
        const auto seed = RandomSequence::create(0, circuit::gameplay::detail::enderman_hash, {.salt = static_cast<int>(i)});
        for (bool credit : {false, true}) {
            const auto result = circuit::gameplay::detail::ground_drops(body, seed, credit);
            const bool pearl = pearls[i] == '1';
            require(result.count == (pearl ? 2U : 1U) && result.stacks[pearl].item == items::stone &&
                    (!pearl || result.stacks[0].item == items::ender_pearl) &&
                    result.experience == (credit ? 5 : 0), "named drop stream, cargo and experience");
        }
    }
}
CIRCUIT_TEST("slime loot separates size gates, named sequences and experience") {
    using namespace circuit::gameplay::detail;
    static_assert(creature_pool(EntityKind::slime) == 15 && creature_pool(EntityKind::magma_cube) == 16);
    for (bool hot : {false, true}) {
        Entity mob{hot ? EntityKind::magma_cube : EntityKind::slime};
        mob.seeded = true;
        const auto item = hot ? items::magma_cream : items::slime_ball;
        auto sequence = RandomSequence::create(0, hot ? magma_cube_hash : slime_hash, {});
        const std::string_view counts = hot ? "010100010100000" : "120011111211020";
        for (const char digit : counts) {
            mob.mob().slime.size = hot ? 1 : 2;
            const auto denied = ground_drops(mob, sequence, true);
            require(!denied.count && denied.sequence == sequence && denied.experience == (hot ? 1 : 2),
                    "skipping an ineligible drop must not consume a draw");
            mob.mob().slime.size = hot ? 3 : 1;
            const auto roll = ground_drops(mob, sequence, true);
            const auto uncredited = ground_drops(mob, sequence, false);
            const auto count = static_cast<std::uint8_t>(digit - '0');
            require(roll.experience == (hot ? 3 : 1) && roll.count == unsigned(count > 0) &&
                    (!count || roll.stacks.front() == circuit::contracts::ItemStack{item, count}),
                    "seed zero size-gated item sequence");
            require(!uncredited.experience && uncredited.sequence == roll.sequence &&
                    uncredited.stacks == roll.stacks && uncredited.count == roll.count,
                    "an uncredited death uses the same item draw");
            sequence = roll.sequence;
        }
        mob.mob().slime.size = 127;
        const auto limit = ground_drops(mob, sequence, true);
        require(limit.experience == 127 && limit.reserve() == limit.count + 3,
                "reserve exactly 73, 37 and 17 points");
    }
}

CIRCUIT_TEST("wither star and ocean rewards distinguish a player kill from an uncredited death") {
    using namespace circuit::gameplay::detail;
    namespace item = circuit::gameplay::items;
    for (auto kind : {EntityKind::wither, EntityKind::snow_golem, EntityKind::guardian, EntityKind::elder_guardian,
                      EntityKind::shulker, EntityKind::phantom}) {
        Entity mob{kind};
        mob.seeded = true;
        const auto index = creature_pool(kind) - creature_pool(EntityKind::horse);
        auto sequence = RandomSequence::create(0, equipment_hashes.at(index), {});
        for (int i = 0; i < 64; ++i) {
            const auto paid = ground_drops(mob, sequence, true);
            const auto free = ground_drops(mob, sequence, false);
            const auto off = equipment_drops(mob, {}, true, false, false);
            require(!off.count && !off.experience && !free.experience, "gates for loot and credit");
            const auto expected = kind == EntityKind::wither ? 50 : kind == EntityKind::snow_golem ? 0 :
                kind == EntityKind::guardian || kind == EntityKind::elder_guardian ? 10 : 5;
            require(paid.experience == expected, "species experience value");
            if (kind == EntityKind::wither)
                require(free.count == 1 && free.stacks[0].item == item::nether_star &&
                        free.stacks == paid.stacks && !paid.named, "star independent of credit");
            if (kind == EntityKind::snow_golem)
                require(paid.count <= 1 && (!paid.count || (paid.stacks[0].item == item::snowball &&
                        paid.stacks[0].count <= 15)), "snowball count");
            if (kind == EntityKind::elder_guardian)
                require(std::ranges::count(paid.stacks, item::wet_sponge, &circuit::contracts::ItemStack::item) == 1 &&
                        !std::ranges::count(free.stacks, item::wet_sponge, &circuit::contracts::ItemStack::item),
                        "wet sponge only on credited deaths");
            if (kind == EntityKind::phantom) require(!free.count, "membrane needs credit");
            sequence = paid.sequence;
        }
    }
}

CIRCUIT_TEST("ground mob drops use the golem sequence and keep silverfish experience separate") {
    using namespace circuit::gameplay::detail;
    static_assert(creature_pool(EntityKind::iron_golem) == 13 && creature_pool(EntityKind::silverfish) == 14);
    Entity golem{EntityKind::iron_golem}, insect{EntityKind::silverfish};
    golem.seeded = insect.seeded = true;
    constexpr std::string_view poppies{"1101020211101020"}, ingots{"4443354353553453"};
    auto sequence = RandomSequence::create(0, iron_golem_hash, {});
    for (std::size_t i = 0; i < ingots.size(); ++i) {
        for (bool credited : {false, true}) {
            const auto fish = ground_drops(insect, sequence, credited);
            require(!fish.count && fish.sequence == sequence && fish.experience == (credited ? 5 : 0) &&
                    fish.reserve() == (credited ? 3u : 0u), "three, one and one point after a credited kill");
        }
        golem.mob().player_created = i % 2;
        const auto sample = ground_drops(golem, sequence, i % 3 != 0);
        const auto flowers = static_cast<std::uint8_t>(poppies[i] - '0');
        const auto metal = static_cast<std::uint8_t>(ingots[i] - '0');
        require(!sample.experience && sample.count == (flowers ? 2u : 1u) &&
                sample.stacks[sample.count - 1] == circuit::contracts::ItemStack{items::iron_ingot, metal},
                "iron regardless of attacker");
        if (flowers)
            require(sample.stacks.front() == circuit::contracts::ItemStack{items::poppy, flowers}, "flowers precede iron");
        sequence = sample.sequence;
    }
}

CIRCUIT_TEST("spider drops keep the two species and the player-only eye draw independent") {
    using namespace circuit::gameplay::detail;
    static_assert(creature_pool(EntityKind::spider) == 11 && creature_pool(EntityKind::cave_spider) == 12);
    for (bool cave : {false, true}) {
        Entity body{cave ? EntityKind::cave_spider : EntityKind::spider};
        body.seeded = true;
        const auto hash = cave ? cave_spider_hash : spider_hash;
        const auto strings = std::string_view(cave ? "21101" : "01202");
        const auto eyes = std::string_view(cave ? "00110" : "10100");
        auto seq = RandomSequence::create(0, hash, {});
        for (unsigned i = 0; i < strings.size(); ++i) {
            const auto without = spider_drops(body, seq, false);
            const auto drops = spider_drops(body, seq, true);
            const auto count = static_cast<std::uint8_t>(strings[i] - '0');
            const auto eye = eyes[i] == '1';
            if (count)
                require(drops.stacks[0] == circuit::contracts::ItemStack{items::string, count} &&
                        without.stacks[0] == drops.stacks[0], "same string roll");
            if (eye)
                require(drops.stacks[count ? 1 : 0] == circuit::contracts::ItemStack{items::spider_eye, 1},
                        "the eye follows string");
            require(drops.kind == body.kind && drops.experience == 5 && without.experience == 0 &&
                    without.count == unsigned(count != 0) && drops.count == without.count + eye,
                    "five experience and optional eye require credit");
            static_cast<void>(seq.next_int(3));
            require(without.sequence == seq, "environmental death skips the second draw");
            seq = drops.sequence;
        }
    }
}

CIRCUIT_TEST("breeze rods and ten experience require credit and use an independent sequence") {
    using namespace circuit::gameplay::detail;
    static_assert(creature_pool(EntityKind::breeze) == 25);
    Entity body{EntityKind::breeze};
    auto sequence = RandomSequence::create(0, breeze_hash, {});
    bool single{}, pair{};
    for (int i = 0; i < 32; ++i) {
        const auto uncredited = ground_drops(body, sequence, false);
        require(!uncredited.count && !uncredited.experience && uncredited.sequence == sequence,
                "uncredited death skips both rewards and rolls");
        const auto drops = ground_drops(body, sequence, true);
        require(drops.count == 1 && drops.stacks[0].item == items::breeze_rod && drops.experience == 10,
                "credited breeze kill");
        single |= drops.stacks[0].count == 1;
        pair |= drops.stacks[0].count == 2;
        sequence = drops.sequence;
    }
    require(single && pair, "both stack sizes occur");
}

CIRCUIT_TEST("hut residents reserve separate sequences and a kitten consumes no loot rolls") {
    using namespace circuit::gameplay::detail;
    static_assert(creature_pool(EntityKind::witch) == 23 && creature_pool(EntityKind::cat) == 24);
    for (auto kind : {EntityKind::witch, EntityKind::cat}) {
        const bool pet = kind == EntityKind::cat;
        Entity body{kind};
        body.seeded = true;
        auto sequence = RandomSequence::create(0, pet ? cat_hash : witch_hash, {});
        for (int i = 0; i < 64; ++i) {
            const auto lost = ground_drops(body, sequence, false);
            const auto kill = ground_drops(body, sequence, true);
            require(!lost.experience && lost.stacks == kill.stacks && lost.sequence == kill.sequence,
                    "player credit gates experience independently of the item table");
            if (pet) {
                require(kill.experience >= 1 && kill.experience <= 3 && kill.count <= 1 &&
                        (!kill.count || (kill.stacks[0].item == items::string && kill.stacks[0].count <= 2)),
                        "adult cat string");
                body.mob().edit_cat().profile.age = -1;
                const auto baby = ground_drops(body, sequence, true);
                require(!baby.count && !baby.experience && baby.sequence == sequence, "no kitten loot");
                body.mob().edit_cat().profile.age = 0;
            } else {
                // The table rolls one to three ingredients before the redstone pool
                // (observation IY, both releases).
                require(kill.experience == 5 && kill.count >= 1 && kill.count <= 4, "one stack per ingredient");
                const auto& dust = kill.stacks[kill.count - 1U];
                require(dust.item == items::redstone && dust.count >= 4 && dust.count <= 8,
                        "independent redstone drop");
                for (std::size_t n = 0; n + 1 < kill.count; ++n)
                    require(!kill.stacks[n].empty() && kill.stacks[n].count >= 1 && kill.stacks[n].count <= 2,
                            "zero to two of each ingredient");
            }
            sequence = kill.sequence;
        }
    }
}

CIRCUIT_TEST("airborne mob drops reserve their own sequences and gate rods and experience on player credit") {
    using namespace circuit::gameplay::detail;
    static_assert(creature_pool(EntityKind::blaze) == 21 && creature_pool(EntityKind::ghast) == 22);
    for (auto kind : {EntityKind::blaze, EntityKind::ghast}) {
        const bool blaze = kind == EntityKind::blaze;
        Entity body{kind};
        body.seeded = true;
        auto stream = RandomSequence::create(0, blaze ? blaze_hash : ghast_hash, {});
        for (int i = 0; i < 64; ++i) {
            const auto lost = ground_drops(body, stream, false);
            const auto kill = ground_drops(body, stream, true);
            require(!lost.experience && kill.experience == (blaze ? 10 : 5), "credited reward");
            if (blaze) {
                require(!lost.count && lost.sequence == stream && kill.count <= 1 &&
                        (!kill.count || kill.stacks[0] == ItemStack{items::blaze_rod, 1}), "rod condition");
            } else {
                require(lost.sequence == kill.sequence && lost.count == kill.count &&
                        lost.stacks == kill.stacks && kill.count <= 2, "unconditional tear and powder rolls");
            }
            stream = kill.sequence;
        }
    }
}

CIRCUIT_TEST("creeper loot draws a disc only after the gunpowder roll on a skeleton kill") {
    using namespace circuit::gameplay::detail;
    constexpr std::string_view plain = "222100121120";
    constexpr std::string_view powder = "2201122101201200022011010110011222101222212022221012211101020022";
    constexpr std::string_view order = "b42b6350097451906548991058842970a7791a3879852774591bbb5591405159";
    constexpr std::array discs{items::music_disc_13, items::music_disc_cat, items::music_disc_blocks,
                               items::music_disc_chirp, items::music_disc_far, items::music_disc_mall,
                               items::music_disc_mellohi, items::music_disc_stal, items::music_disc_strad,
                               items::music_disc_ward, items::music_disc_11, items::music_disc_wait};
    static_assert(creature_pool(EntityKind::creeper) == 10 && creature_pool(EntityKind::enderman) == 19 &&
                  creature_pool(EntityKind::warden) == 20 && creature_pool(EntityKind::zombie_villager) == 26 &&
                  creature_pool(EntityKind::happy_ghast) == 42 && creature_pool(EntityKind::pillager) == 43 &&
                  creature_pool(EntityKind::illusioner) == 48 && creature_pool(EntityKind::wither) == 49 &&
                  creature_pool(EntityKind::phantom) == 54 && creature_pool(EntityKind::bat) == 55 &&
                  creature_pool(EntityKind::wandering_trader) == 75 && creature_pool(EntityKind::giant) == 76 &&
                  creature_pool(EntityKind::creaking) == 77 && creature_pool_count == 78);
    static_assert(creature_pool(EntityKind::husk) == 17 && creature_pool(EntityKind::wither_skeleton) == 18);
    Entity body{EntityKind::creeper};
    body.seeded = true;
    for (bool archer : {false, true}) {
        const auto slots = archer ? powder : plain;
        for (bool player : {false, true}) {
            auto seq = RandomSequence::create(0, creeper_hash, {});
            for (unsigned i = 0; i < slots.size(); ++i) {
                body.own_random = i * 91371;
                const auto drops = creeper_drops(body, seq, player, archer);
                seq = drops.sequence;
                const auto n = static_cast<std::uint8_t>(slots[i] - '0');
                const unsigned stacks = n ? 1 : 0;
                require(drops.count == stacks + archer && drops.kind == body.kind &&
                        (!n || drops.stacks[0] == circuit::contracts::ItemStack{items::gunpowder, n}),
                        "one independently sampled count");
                if (archer) {
                    const auto index = std::string_view{"0123456789ab"}.find(order[i]);
                    require(drops.stacks[stacks] == circuit::contracts::ItemStack{discs.at(index), 1},
                            "paired seed-zero record selection");
                }
                require(drops.experience == (player ? 5 : 0) && drops.reserve() == drops.count + (player ? 3 : 0),
                        "only player credit awards experience");
            }
        }
    }
}

CIRCUIT_TEST("fish loot keeps every seed-zero sequence independent of burning and attribution") {
    using namespace circuit::gameplay::detail;
    static_assert(creature_pool(EntityKind::zombie) == 0 && creature_pool(EntityKind::drowned) == 1 &&
                  creature_pool(EntityKind::skeleton) == 2 && creature_pool(EntityKind::stray) == 3 &&
                  creature_pool(EntityKind::bogged) == 4 && creature_pool(EntityKind::zombified_piglin) == 5);
    const auto verify = [&](EntityKind kind, std::uint16_t ordinary, std::uint16_t cooked,
                            std::string_view rolls, std::uint64_t low, std::uint64_t high) {
        Entity fish{kind};
        fish.seeded = true;
        const auto index = creature_pool(kind) - 6;
        auto seq = RandomSequence::create(0, fish_hashes.at(index), {});
        require(rolls.size() == 192, "six groups of 32 in each release");
        for (unsigned i = 0; i < rolls.size(); ++i) {
            const unsigned group = i / 32;
            const bool credit = group < 3 || group == 5;
            const bool fire = group == 2 || group == 4;
            fish.own_random = i * 61941;
            fish.fish().fire = fire ? 120 : -1;
            const auto drop = fish_drops(fish, seq, credit);
            seq = drop.sequence;
            const bool meal = rolls[i] == '1';
            require(drop.kind == kind && drop.count == (meal ? 2u : 1u) &&
                    drop.stacks[0] == circuit::contracts::ItemStack{fire ? cooked : ordinary, 1} &&
                    (!meal || drop.stacks[1] == circuit::contracts::ItemStack{items::bone_meal, 1}),
                    "one fish and the observed optional bone meal");
            const auto xp = drop.experience;
            require((credit ? xp >= 1 && xp <= 3 : xp == 0) &&
                    drop.reserve() == drop.count + (xp == 2 ? 2u : xp ? 1u : 0u),
                    "uncredited kills pay no experience and every split has space");
        }
        require(seq.low() == low && seq.high() == high, "no extra draw at a branch");
    };
    verify(EntityKind::cod, items::cod, items::cooked_cod,
           "0000000000000000000000000000000000000000000000000000010000000000"
           "0001000000100000000100000000000100000000000000000000000000000000"
           "0000100000000000000000000100000000000000000000000000000000000000",
           0x5b994416d2bff1bcULL, 0x8567197e08a9473fULL);
    verify(EntityKind::salmon, items::salmon, items::cooked_salmon,
           "0000000000000000000000001100000000000000000100000000000000010000"
           "0001000000000000000000000000000000000000000000000000010000000001"
           "0000000000000000000000001000000000000000000000000000010010000000",
           0x29aeb75ac11473d6ULL, 0x00122f898444017bULL);
    verify(EntityKind::tropical_fish, items::tropical_fish, items::tropical_fish,
           "0001000000000000000000000001000000000000000100000000000000000000"
           "0000000000000000000000000000000000010000000000000000000000000000"
           "0000000100001000000000000011000000000000000000000000000000000000",
           0xaa539b3067c4b6ecULL, 0xc26f0d27e938f25eULL);
    verify(EntityKind::pufferfish, items::pufferfish, items::pufferfish,
           "0000000000000000000010001100000000000010000000000000000001000000"
           "0001000000000000000000000000000000000001000000000000000000000000"
           "0000000000010000000000000000000000000000000000000000000000001000",
           0x03edfe6496b9fa6cULL, 0xf7ec50e2552644d5ULL);
}

CIRCUIT_TEST("fish prepared variants respect explicit components in either release") {
    using circuit::contracts::normalized_tropical_variant;
    LevelRandom a(721), b(721);
    const auto sample = detail::sample_fish_variant;
    require(sample(EntityKind::tropical_fish, -1, 0, a) == -1 &&
            sample(EntityKind::salmon, 1, 0, a) == 1 && a.state() == b.state(), "specified fields never draw");
    std::array<int, 3> count{};
    int unusual = 0;
    for (int i = 0; i < 4096; ++i) {
        ++count.at(sample(EntityKind::salmon, 0, UINT32_MAX, a));
        const auto all = sample(EntityKind::tropical_fish, 0, UINT32_MAX, a);
        require(all == normalized_tropical_variant(all), "every prepared form fits both releases");
        if (((all >> 16) & 255) == 15) ++unusual;
        const auto missing = sample(EntityKind::tropical_fish, 0x0e000501, 0x00ff0000, a);
        require((missing & 0xff00ffff) == 0x0e000501 &&
                normalized_tropical_variant(missing) == missing, "only the absent pigment varies");
    }
    require(count[1] > count[0] && count[0] > count[2] && count[2] > 0 && unusual > 0, "all size and pigment paths");
}

CIRCUIT_TEST("fish sizes scale salmon and pufferfish from the observed full bodies") {
    const auto check = [](EntityKind kind, int variant, std::uint8_t puff, double width, double height, double eyes) {
        auto body = of(kind);
        body.position = {.5, -59., .5};
        body.fish().variant = variant;
        body.fish().puff = puff;
        const auto box = entity_bounds(body);
        require(box.min_x == .5 - width / 2 && box.min_z == .5 - width / 2 &&
                box.max_x == .5 + width / 2 && box.max_z == .5 + width / 2 &&
                box.min_y == -59. && box.max_y == -59. + height &&
                fish::dimensions(kind, body.fish()).eyes == eyes, "box faces and eye anchor");
    };
    check(EntityKind::cod, 0, 0, .5f, .3f, .19499999284744263);
    check(EntityKind::salmon, 0, 0, .35f, .2f, .12999999523162842);
    check(EntityKind::salmon, 1, 0, .7f, .4f, .25999999046325684);
    check(EntityKind::salmon, 2, 0, 1.05f, .6f, .38999998569488525);
    check(EntityKind::tropical_fish, 0x0f0f0501, 0, .5f, .4f, .25999999046325684);
    check(EntityKind::pufferfish, 0, 0, .35f, .35f, .22750000655651093);
    check(EntityKind::pufferfish, 0, 1, .4899999797344208, .4899999797344208, .31850001215934753);
    check(EntityKind::pufferfish, 0, 2, .7f, .7f, .45500001311302185);
}

CIRCUIT_TEST("fish activity resolves the measured avoidance inputs on both releases") {
    for (const int protocol : {769, 772}) {
        for (const auto kind : {EntityKind::cod, EntityKind::salmon, EntityKind::tropical_fish, EntityKind::pufferfish}) {
            for (const auto goal_speed : {1.4, 1.6}) {
                auto e = of(kind);
                e.position = {1031.5, -60., 1040.5};
                auto& f = e.fish();
                f.activity.goal = FishGoal::flee;
                f.activity.waypoint = {1033, -60, 1040};
                f.activity.path_ticks = 1;
                Vec3 v{0, .005, 0};
                detail::steer_swimmer(e, v, protocol, goal_speed);
                const auto expected = protocol == 769
                    ? (goal_speed == 1.4 ? .0010804500263828774 : .0012347999535173182)
                    : (goal_speed == 1.4 ? .0011024999968148764 : .0012599999772012233);
                require(v.x * .9 == expected && v.z == 0 && v.y == .005 &&
                        f.yaw == 270.f && f.head_yaw == f.yaw && !f.pitch, "an axis-aligned first step");
                f.activity.waypoint = {1031, -59, 1040};
                f.activity.speed = f.yaw = 0;
                v = {0, .005, 0};
                detail::steer_swimmer(e, v, protocol, 1.4);
                require(v.y * .9 - .005 == .010525000214576724 && v.x == 0 &&
                        v.z * .9 == (protocol == 769 ? .0010804500263828774 : .0011024999968148764),
                        "vertical steering still has forward input");
            }
        }
    }
}

CIRCUIT_TEST("fish activity separates schooling, idle and pursuit without growing the actor variant") {
    using namespace circuit::contracts;
    static_assert(sizeof(FishPayload) <= sizeof(ArrowPayload));
    WorldDump world;
    auto& e = world.level(DimensionId::overworld).entities.emplace_back(of(EntityKind::salmon));
    e.id = EntityId{5};
    auto& f = e.fish();
    auto& m = f.activity;
    const auto empty = digest(world);
    require(!m.present() && !entity_payload_fault(e), "no path by default");
    m.leader = EntityId{2};
    const auto follower = digest(world);
    require(m.present() && !entity_payload_fault(e) && follower != empty, "leader retained between paths");
    m.goal = FishGoal::follow;
    m.target = {22, 55, -32};
    m.waypoint = {21, 54, -31};
    m.path_ticks = 80;
    m.repath_ticks = 10;
    m.speed = .125f;
    require(!entity_payload_fault(e) && follower != digest(world), "an active path is distinct");
    const auto valid = m;
    const auto reject = [&](auto change) {
        m = valid;
        change(m);
        require(bool(entity_payload_fault(e)), "invalid fish activity");
    };
    reject([](auto& path) { path.leader = {}; });
    reject([](auto& path) { path.leader = EntityId{5}; });
    reject([](auto& path) { path.leader = EntityId{6}; });
    reject([](auto& path) { path.path_ticks = 0; });
    reject([](auto& path) { path.path_ticks = 121; });
    reject([](auto& path) { path.repath_ticks = 11; });
    reject([](auto& path) { path.school_delay = 1; });
    reject([](auto& path) { path.goal = FishGoal::idle; });
    reject([](auto& path) { path.goal = static_cast<FishGoal>(255); });
    reject([](auto& path) { path.speed = -0.f; });
    reject([](auto& path) { path.speed = std::numeric_limits<float>::quiet_NaN(); });
    reject([](auto& path) { path.target.x = INT32_MAX; });
    reject([](auto& path) { path.waypoint.y = INT32_MIN; });
    m = valid;
    f.no_ai = true;
    require(bool(entity_payload_fault(e)), "NoAI cannot steer");
    f.no_ai = false;
    f.health = 0;
    require(bool(entity_payload_fault(e)), "death ends navigation");
    auto puffer = of(EntityKind::pufferfish);
    puffer.fish().activity.school_delay = 1;
    require(bool(entity_payload_fault(puffer)), "pufferfish remain solitary");
}

CIRCUIT_TEST("fish records preserve independent variants, clocks and common bucket flags") {
    using namespace circuit::contracts;
    static_assert(static_cast<unsigned>(EntityKind::cod) == 27 && static_cast<unsigned>(EntityKind::pufferfish) == 30);
    static_assert(sizeof(FishPayload) <= sizeof(ArrowPayload));
    for (const auto kind : {EntityKind::cod, EntityKind::salmon, EntityKind::tropical_fish, EntityKind::pufferfish}) {
        WorldDump world;
        auto& e = world.level(DimensionId::overworld).entities.emplace_back(of(kind));
        require(e.fish_family() && fish_kind(fish_species(kind)) == kind && !entity_payload_fault(e) &&
                !e.has_active_kind(player_rules) && e.has_active_kind(portal_rules), "four typed records enabled for v15");
        auto& f = e.fish();
        require(f.variant == (kind == EntityKind::salmon ? 1 : 0) && f.health == 3.f, "explicit summon defaults");
        f.from_bucket = f.no_gravity = f.persistent = f.silent = f.left_handed = true;
        f.invulnerable = f.glowing = true;
        f.yaw = -81.5f;
        f.head_yaw = 95.f;
        f.pitch = -5.5f;
        f.health = 1.75f;
        f.follow_bonus = -.033;
        f.player_credit = 97;
        f.hurt_time = 9;
        f.last_hit = 1.25f;
        f.fire = 11;
        if (kind == EntityKind::tropical_fish) f.variant = -1;
        if (kind == EntityKind::salmon) f.variant = 2;
        if (kind == EntityKind::pufferfish) {
            f.puff = 1;
            f.inflate_ticks = 17;
        }
        const auto plain = digest(world);
        f.tags = EntityTags::make({"shoal"}).value();
        const auto tagged = digest(world);
        f.speed_attribute = true;
        const auto speedy = digest(world);
        f.zero_chances = true;
        require(plain != tagged && speedy != tagged && digest(world) != speedy, "distinct fish profiles");
        const auto original = digest(world);
        f.silent = false;
        require(digest(world) != original, "release flags matter to replay");
        f.silent = true;
        Entity copy = of(EntityKind::item);
        copy.seeded = true;
        require(copy.restore_fields(kind, e.fields()) && copy.fish() == f && !entity_payload_fault(copy), "fish record round trip");
        const auto before = copy;
        const auto reject = [&](auto mutation) {
            auto fields = e.fields();
            mutation(*fields.fish);
            require(!copy.restore_fields(kind, fields) && copy == before, "atomic fish validation");
        };
        reject([](auto& fish) { fish.health = -0.f; });
        reject([](auto& fish) { fish.health = 3.01f; });
        reject([](auto& fish) { fish.follow_bonus = std::numeric_limits<double>::infinity(); });
        reject([](auto& fish) { fish.hurt_time = 11; });
        reject([](auto& fish) { fish.restored_hurt = 1; });
        reject([](auto& fish) { fish.follow_bonus.reset(); });
        reject([](auto& fish) { fish.fire = -2; });
        reject([](auto& fish) { fish.deflate_ticks = 102; });
        if (kind == EntityKind::pufferfish) {
            auto fading = f;
            fading.inflate_ticks = 0;
            fading.deflate_ticks = 101;
            require(fading.valid(FishSpecies::pufferfish), "final retained deflation tick");
            fading.puff = 2;
            require(!fading.valid(FishSpecies::pufferfish), "the full stage would already have ended");
        }
        reject([](auto& fish) { fish.puff = 3; });
        if (kind != EntityKind::tropical_fish) reject([](auto& fish) { fish.variant = 3; });
        else require(f.variant == -1, "all signed tropical variants round trip");
        if (kind != EntityKind::pufferfish) reject([](auto& fish) { fish.puff = 1; });
        const auto other = kind == EntityKind::cod ? EntityKind::tropical_fish : EntityKind::cod;
        require(!copy.restore_fields(other, e.fields()) && copy == before, "cannot relabel a compatible fish payload");
    }
}

CIRCUIT_TEST("zombified piglin records keep anger separate from water, equipment and pursuit clocks") {
    namespace c = circuit::contracts;
    constexpr auto kind = EntityKind::zombified_piglin;
    static_assert(std::to_underlying(kind) == 26);
    static_assert(sizeof(ZombifiedPiglinPayload) <= sizeof(ArrowPayload));
    WorldDump world;
    auto& mob = world.level(c::DimensionId::overworld).entities.emplace_back(of(kind));
    mob.seeded = true;
    require(mob.has_active_kind(c::portal_rules) && !mob.has_active_kind(c::player_rules), "only v15");
    mob.seeded = false;
    require(!mob.has_active_kind(c::portal_rules), "no implicit piglin stream");
    mob.seeded = true;
    require(mob.undead_family() && mob.zombie_family() && !mob.skeleton_family() && !entity_payload_fault(mob),
            "ordinary undead equipment and an empty anger record");
    const auto calm = digest(world);
    auto& anger = mob.piglin();
    anger.angry_at = {17, 3};
    anger.pending = true;
    require(digest(world) != calm && !entity_payload_fault(mob), "remember a hit before the first AI turn");
    anger.pending = false;
    anger.anger_time = 605;
    anger.sound_delay = 11;
    anger.alert_delay = 83;
    const auto upset = digest(world);
    anger.angry_speed = true;
    require(digest(world) != upset, "the movement bonus changes after the first anger update");
    anger.angry_speed = false;
    require(upset != calm && !entity_payload_fault(mob), "anger can outlive an absent player");
    ++anger.alert_delay;
    require(digest(world) != upset, "the next alert belongs to replay");
    Entity copy;
    require(copy.restore_fields(kind, mob.fields()) && copy.piglin() == anger, "separate shared and mob-specific state");
    const auto before = copy;
    for (int i = 0; i < 8; ++i) {
        auto fields = mob.fields();
        switch (i) {
        case 0: fields.piglin.reset(); break;
        case 1: fields.piglin->anger_time = -1; break;
        case 2: fields.piglin->angry_at = {}; break;
        case 3: fields.piglin->sound_delay = 21; break;
        case 4: fields.piglin->alert_delay = 161; break;
        case 5: fields.zombie->in_water_time = 0; break;
        case 6: fields.zombie->throw_delay = 1; break;
        case 7: fields.drowned = true; break;
        }
        require(!copy.restore_fields(kind, fields) && copy == before, "reject malformed records atomically");
    }
    require(!copy.restore_fields(EntityKind::zombie, mob.fields()) && copy == before, "ordinary zombies reject anger");
}

CIRCUIT_TEST("skeleton records isolate bow use, bogged shearing and ordinary snow conversion") {
    namespace c = circuit::contracts;
    static_assert(std::to_underlying(EntityKind::skeleton) == 22 && std::to_underlying(EntityKind::bogged) == 24);
    static_assert(sizeof(SkeletonPayload) <= 112);
    for (const auto kind : {EntityKind::skeleton, EntityKind::stray, EntityKind::bogged}) {
        WorldDump world;
        auto& body = world.level(c::DimensionId::overworld).entities.emplace_back(of(kind));
        auto& s = body.skeleton();
        require(body.undead_family() && !body.zombie_family() && body.skeleton_family() &&
                !animal_species(kind) && !body.has_active_kind() &&
                s.health == (kind == EntityKind::bogged ? 16.f : 20.f) && !entity_payload_fault(body),
                "distinct skeleton body");
        body.seeded = true;
        require(body.has_active_kind(c::portal_rules) && !body.has_active_kind(c::player_rules),
                "skeleton activity requires its own stream and v15");
        body.seeded = false;
        require(!body.has_active_kind(c::portal_rules), "no implicit archer stream");
        body.seeded = true;
        const auto first = digest(world);
        UndeadProfile equipment;
        equipment.equipment[0] = {items::bow, 1};
        equipment.drop_chances[0] = .085f;
        require(s.loadout.set(equipment) && first != digest(world), "equipment participates in the digest");
        s.activity.target = {90, 95};
        s.sight_ticks = 12;
        s.draw = 8;
        s.aggressive = true;
        if (kind == EntityKind::bogged) s.sheared = true;
        if (kind == EntityKind::skeleton) s.in_snow_time = 67;
        const auto fields = body.fields();
        const auto before = digest(world);
        ++s.draw;
        require(before != digest(world), "the draw affects continuation");
        --s.draw;
        auto copy = of(kind);
        require(copy.restore_fields(kind, fields) && copy == body, "flat projection restores all fields");
        auto bad = fields;
        bad.skeleton->shot_delay = 1;
        require(!copy.restore_fields(kind, bad) && copy == body, "a bow cannot draw while cooling down");
        bad = fields;
        bad.skeleton_type = c::SkeletonSpecies::none;
        require(!copy.restore_fields(kind, bad) && copy == body, "no ambiguous body identity");
        bad = fields;
        if (kind == EntityKind::skeleton) bad.skeleton->sheared = true;
        else bad.skeleton->in_snow_time = 0;
        require(!copy.restore_fields(kind, bad) && copy == body, "reject foreign subtype data");
        bad = fields;
        bad.skeleton->health = kind == EntityKind::bogged ? 16.01f : 20.01f;
        require(!copy.restore_fields(kind, bad) && copy == body, "per-species health bound");
    }
}

namespace {
struct EquipmentScene : circuit::test::rules::RuleStub {
    using RuleStub::RuleStub;
    Entity actor{EntityKind::armor_stand};
    std::vector<Entity> added;
    std::vector<circuit::contracts::TraceRecord> log;
    bool removed{}, tiles{true};
    RandomSequence barter{0, 4608};
    std::uint8_t difficulty() override { return 2; }
    std::optional<circuit::contracts::Generation> chunk_generation(ChunkPos) override {
        return circuit::contracts::Generation{1};
    }
    RandomSequence& random_sequence(const std::string& name, const SequenceIdHash&) override {
        require(name == "minecraft:gameplay/piglin_bartering", "dedicated sequence");
        return barter;
    }
    std::optional<RandomSequence> preview_random_sequence(const std::string& name, const SequenceIdHash&) const override {
        require(name == "minecraft:gameplay/piglin_bartering", "preview the same sequence");
        return barter;
    }
    std::optional<Presence> presence_of(circuit::contracts::PlayerKey id) override {
        require(id == inv.player, "recipient");
        return Presence{id, {.5, -60., .5}};
    }
    circuit::gameplay::player::Stance player_pose(circuit::contracts::PlayerKey) const override { return 0; }
    std::optional<Presence> nearest_player(Vec3, double) override { return presence_of(inv.player); }
    unsigned capacity{12};
    PlayerInventory inv{};
    PlayerInventory& player(circuit::contracts::PlayerKey who) override {
        require(who == inv.player, "correct player inventory");
        return inv;
    }
    LevelRandom random{123};
    LevelRandom& level_random() override { return random; }
    std::int32_t game_rule(std::string_view name) override {
        require(name == "doTileDrops", "stand checks the block loot rule");
        return tiles;
    }
    Entity* entity(EntityId id) override { return !removed && actor.id == id ? &actor : nullptr; }
    const Entity* peek_entity(EntityId id) override { return entity(id); }
    bool can_spawn_linked(unsigned n) const override { return n && n <= capacity; }
    EntityId spawn_entity(const Entity& e) override {
        require(added.size() < capacity, "preflight all replacements");
        added.push_back(e);
        return added.back().id = EntityId{10 + added.size()};
    }
    void remove_entity(EntityId id) override {
        require(entity(id), "remove the original only once");
        removed = true;
    }
    std::uint32_t record(TraceKind k, BlockPos pos, std::uint64_t a, std::uint64_t b, std::uint64_t c) override {
        log.push_back({{}, k, pos, a, b, c, dimension()});
        return static_cast<std::uint32_t>(log.size() - 1);
    }
};
} // namespace

CIRCUIT_TEST("piglin gold protection yields to a remembered attacker and never pacifies a brute") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    auto e = of(EntityKind::piglin);
    PlayerInventory player{};
    player.player = {3, 8};
    require(nether::hostile(e, player), "unprotected survival player");
    player.slots[hotbar_first] = {items::golden_sword, 1};
    require(nether::hostile(e, player), "a gold weapon is not armor");
    player.slots[5] = {items::golden_helmet, 1};
    require(!nether::hostile(e, player) && nether::hostile(of(EntityKind::piglin_brute), player), "armor exception");
    nether::anger(e, player.player);
    for (unsigned i = 0; i < 600; ++i) nether::cool(e);
    require(nether::hostile(e, player), "the zero-ttl anger memory remains present");
    nether::cool(e);
    require(!nether::hostile(e, player) && e.mob().valid(e.kind), "expiry restores neutrality");
    auto prey = of(EntityKind::hoglin);
    prey.uuid = {13, 4};
    require(nether::prey(e, prey), "adults can hunt");
    auto& p = prey.mob().edit_equipped().profile;
    std::get<NetherData>(p.data).cannot_hunt = true;
    require(!nether::prey(e, prey), "protected hoglin");
    std::get<NetherData>(p.data).cannot_hunt = false;
    p.age = -24000;
    require(!nether::prey(e, prey), "piglins do not hunt piglets");
    auto z = of(EntityKind::zoglin);
    require(nether::prey(z, prey) && !nether::prey(z, of(EntityKind::creeper)) &&
            !nether::prey(z, z), "zoglin target exclusions");
}

namespace {
struct SaddleScene final : EquipmentScene {
    using EquipmentScene::EquipmentScene;
    using Key = circuit::contracts::PlayerKey;
    PlayerInventory guest{};
    std::optional<Entity> mate{};
    bool wall{};
    void start(EntityKind kind) {
        actor = of(kind);
        actor.position = {.5, -60., 2.5};
        actor.uuid = {1, 15};
        actor.on_ground = true;
        inv.player = {1, 2};
        guest.player = {3, 4};
        for (auto* owner : {&inv, &guest}) {
            auto& a = owner->avatar.emplace();
            a.game_mode = 0;
            a.position = {.5, -60., .5};
        }
    }
    BlockState load_block(BlockPos p) override {
        return p.y == -61 || (wall && p.x == 3) ? blocks::stone() : blocks::air();
    }
    Entity* entity(EntityId id) override {
        return mate && mate->id == id ? &*mate : EquipmentScene::entity(id);
    }
    std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override {
        return mate ? std::vector{actor.id, mate->id} : std::vector{actor.id};
    }
    void relocate_entity(EntityId id, Vec3 to) override { entity(id)->position = to; }
    PlayerInventory& player(Key who) override { return who == guest.player ? guest : EquipmentScene::player(who); }
    const PlayerInventory* peek_player(Key key) override { return &player(key); }
    std::vector<Presence> presences() override { return {*presence_of(inv.player), *presence_of(guest.player)}; }
    std::optional<Presence> presence_of(Key key) override { return Presence{key, player(key).avatar->position}; }
    std::int32_t game_rule(std::string_view name) override {
        if (name == "fallDamage") return true;
        require(name == "doMobLoot", "only the orb roll needs a loot rule");
        return 0;
    }
    auto hand(std::uint16_t item, bool shift = false, bool creative = false) {
        using namespace circuit::contracts;
        auto& stack = inv.slots[hotbar_first];
        stack = item ? ItemStack{item, 1} : ItemStack{};
        PlayerUseAnimal use{inv.player, actor.id, 0, true};
        use.sneaking = shift;
        return circuit::gameplay::detail::mounts::use(*this, use, actor, hotbar_first, stack, creative);
    }
};
} // namespace

CIRCUIT_TEST("feeding, saddling and removing a saddle preserve the selected release") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        const bool modern = s.bundle().protocol == 772;
        s.start(EntityKind::horse);
        auto& m = s.actor.mob();
        auto& p = m.edit_equipped().profile;
        auto& h = std::get<MountData>(p.data);
        h.tame = true;
        p.age = -24000;
        m.health = 20.f;
        auto food = s.hand(items::carrot);
        require(food.has_value() == modern, "ordinary carrot is versioned");
        if (food) (*food)();
        require(p.age == (modern ? -22800 : -24000) && m.health == (modern ? 23.f : 20.f) &&
                h.temper == (modern ? 3 : 0) && !p.forced_age, "observed growth and temper");
        require(!s.hand(items::saddle), "foal rejects the saddle");
        p.age = 0;
        m.health = 53.f;
        require(!s.hand(items::wheat), "full adult has no wheat effect");
        s.hand(items::golden_carrot).value()();
        require(p.love == 600 && p.love_cause == s.inv.player && s.inv.slots[hotbar_first].empty(),
                "only paid food enters love");
        s.hand(items::saddle).value()();
        s.hand(items::diamond_horse_armor).value()();
        require(p.at(GearSlot::saddle).item == items::saddle && p.at(GearSlot::body).item == items::diamond_horse_armor &&
                p.drop[7] == (modern ? 2.f : 0.f) && p.drop[6] == 2.f, "distinct equipment and drop chances");
        s.hand(items::shears, true).value()();
        require(!p.at(GearSlot::saddle).empty() && s.log.back().kind == TraceKind::mount_open,
                "secondary opens before cutting");
        if (modern) {
            s.capacity = 0;
            require(!s.hand(items::shears) && !p.at(GearSlot::saddle).empty(), "reserve drop before cutting");
            s.capacity = 1;
        }
        s.hand(items::shears).value()();
        require(!p.at(GearSlot::saddle).empty() && p.at(GearSlot::body).empty() == modern && s.added.size() == modern &&
                s.inv.slots[hotbar_first].damage == static_cast<unsigned>(modern), "tool and armor change together");
        if (modern) {
            require(s.added.front().item().stack.item == items::diamond_horse_armor, "the armor comes before the saddle");
            s.added.clear();
            s.hand(items::shears).value()();
            require(p.at(GearSlot::saddle).empty() && s.added.size() == 1, "then the saddle");
            const auto& drop = s.added.front();
            require(drop.item().stack.item == items::saddle && drop.item().pickup_delay == 10 &&
                    drop.position == Vec3{.5, -58.55624997615814, 2.5} && drop.velocity.y == .2,
                    "saddle drops at the attachment point");
        } else require(s.inv.avatar->vehicle == s.actor.id, "legacy shears simply board");
    }
}

CIRCUIT_TEST("removing armor or carpet also clears its 1.21.4 body drop chance") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    for (auto kind : {EntityKind::horse, EntityKind::llama, EntityKind::trader_llama}) {
        SaddleScene s(**BundleRegistry::select_for_replay("java-1.21.4", portal_rules));
        s.start(kind);
        auto& p = s.actor.mob().edit_equipped().profile;
        std::get<MountData>(p.data).tame = true;
        s.hand(llama_kind(kind) ? items::red_carpet : items::iron_horse_armor).value()();
        require(!p.at(GearSlot::body).empty() && p.drop[6] == 2.f, "guaranteed equipment drop");
        riding::equip(s, s.actor, 1, {});
        require(p.at(GearSlot::body).empty() && !p.drop[6], "no drop chance without a body item");
    }
}

CIRCUIT_TEST("pack animals retain every slot, reject a second chest and release cargo without mob loot") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    for (const auto game : {"java-1.21.4", "java-1.21.8"})
    for (auto kind : {EntityKind::donkey, EntityKind::mule, EntityKind::llama, EntityKind::trader_llama}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        s.start(kind);
        auto& e = s.actor;
        auto& p = e.mob().edit_equipped().profile;
        auto& h = std::get<MountData>(p.data);
        require(!riding::chest(s, e), "wild adult");
        h.tame = true;
        if (llama_kind(kind)) {
            h.strength = 3;
            p.age = -2000;
            e.mob().health = 10;
            s.hand(items::wheat).value()();
            require(p.age == -1800 && e.mob().health == 12 && h.temper == 3, "wheat growth");
            s.hand(items::hay_block).value()();
            require(!p.age && e.mob().health == 22 && h.temper == 9 && !p.love, "hay growth");
            s.hand(items::hay_block).value()();
            require(p.love == 600 && h.temper == 15 && !riding::fits(kind, 0, {items::saddle, 1}),
                    "hay courtship and no saddle");
            s.hand(items::red_carpet).value()();
            require(riding::equipped(e, 1).item == items::red_carpet, "decor slot");
        }
        s.hand(items::chest).value()();
        const unsigned width = llama_kind(kind) ? 3 : 5;
        require(riding::columns(e) == width && riding::slots(e) == 2 + 3 * width &&
                !riding::chest(s, e) && s.inv.slots[hotbar_first].empty(), "one chest");
        const auto last = 1 + 3 * width;
        riding::equip(s, e, last, {items::stone, 13});
        require(riding::equipped(e, 2).empty() && riding::equipped(e, last) == ItemStack{items::stone, 13},
                "sparse pack");
        auto drop = circuit::gameplay::detail::equipment_drops(e, {}, false, false, s.bundle().protocol == 769);
        require(drop.count == 2 && drop.stacks[0] == ItemStack{items::stone, 13} &&
                drop.stacks[1] == ItemStack{items::chest, 1}, "return cargo and chest");
        require(!entity_payload_fault(e), "valid profile");
        p.inventory.pop_back();
        require(entity_payload_fault(e).has_value(), "partial row is invalid");
    }
}

CIRCUIT_TEST("the horse.chest slot creates the same cargo rows as fitting a chest by hand") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    for (auto game : {"java-1.21.4", "java-1.21.8"})
    for (auto kind : {EntityKind::donkey, EntityKind::mule, EntityKind::llama, EntityKind::trader_llama}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        s.start(kind);
        auto& pack = std::get<MountData>(s.actor.mob().edit_equipped().profile.data);
        pack.tame = true;
        if (llama_kind(kind)) pack.strength = 2;
        auto copy = s.actor;
        const auto write = [&](int slot, ItemStack stack) {
            return set_actor_item(copy, slot, stack, s.bundle().protocol) == SlotChange::done;
        };
        const ItemStack chest{items::chest, 1}, cargo{items::stone, 5};
        s.hand(items::chest).value()();
        require(write(499, chest) && actor_item(copy, 499) == chest && riding::slots(copy) == riding::slots(s.actor),
                "attaching the first chest exposes the full pack");
        const int last = 499 + 3 * static_cast<int>(pack.columns());
        require(write(last, cargo) && !write(last + 1, cargo) && write(499, chest) &&
                actor_item(copy, last) == cargo, "replacing a chest preserves the last occupied slot");
        require(write(499, {}) && actor_item(copy, 499) == ItemStack{} && !actor_item(copy, 500),
                "removing the chest removes its slots");
    }
}

CIRCUIT_TEST("donkey hybrids, llama parents and sterile mounts preserve species boundaries") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    using enum EntityKind;
    struct Parents { EntityKind first, second, child; };
    for (auto game : {"java-1.21.4", "java-1.21.8"})
    for (const auto pair : {Parents{donkey, horse, mule}, Parents{horse, donkey, mule},
                            Parents{donkey, donkey, donkey}, Parents{trader_llama, llama, llama},
                            Parents{trader_llama, trader_llama, trader_llama}, Parents{mule, mule, mule},
                            Parents{zombie_horse, zombie_horse, zombie_horse}, Parents{llama, donkey, donkey}}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        s.start(pair.first);
        s.mate.emplace(pair.second);
        s.mate->id = {2};
        s.mate->uuid = {1, 19};
        s.mate->position = s.actor.position;
        s.mate->position.x += 1.5;
        for (auto* e : {&s.actor, &*s.mate}) {
            auto& profile = e->mob().edit_equipped().profile;
            std::get<MountData>(profile.data).tame = true;
            profile.love = 600;
        }
        for (int i = 0; i < 58; ++i) (void)riding::herd(s, s.actor);
        if (pair.first == mule || pair.first == zombie_horse || (pair.first == llama && pair.second == donkey)) {
            require(s.added.empty() && !s.actor.mob().equipped().mate.value, "incompatible pair");
            continue;
        }
        require(s.added.size() == 1 && s.added.front().kind == pair.child &&
                s.added.front().mob().equipped().profile.age == -24000 &&
                s.added.front().mob().health == 53 && !entity_payload_fault(s.added.front()), "one newborn");
        const auto& h = std::get<MountData>(s.added.front().mob().equipped().profile.data);
        require(!h.tame && h.maximum >= 15 && h.maximum <= 30 && h.jump >= .4 && h.jump <= 1.,
                "parental averages and wild initial state");
    }
}

CIRCUIT_TEST("a provoked llama produces one attributed projectile and does not consume a blocked launch") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        s.start(EntityKind::llama);
        auto& e = s.actor;
        const circuit::entity::Uuid owner{s.inv.player.hi, s.inv.player.lo};
        auto& a = e.mob().edit_equipped();
        e.mob().no_ai = true;
        riding::retaliate(e, owner);
        require(!a.spit_delay, "a disabled controller cannot acquire a target");
        e.mob().no_ai = false;
        riding::retaliate(e, owner);
        for (unsigned i = 0; i < 40; ++i) (void)riding::spit(s, e);
        require(a.spit_target == owner && a.spit_delay == 1 && s.added.empty(), "aim before firing");
        const auto before = e.own_random;
        s.capacity = 0;
        (void)riding::spit(s, e);
        require(s.added.empty() && a.spit_delay == 1 && before == e.own_random, "retain the launch");
        s.capacity = 1;
        (void)riding::spit(s, e);
        require(s.added.size() == 1 && !a.spit_delay && !riding::spit(s, e), "one response");
        const auto& shot = s.added.front();
        require(shot.kind == EntityKind::llama_spit && shot.fireball().owner == e.uuid &&
                !shot.fireball().acceleration && shot.velocity.z < 0 &&
                std::abs(shot.position.y - (-58.32350001484156)) < 1.e-6 &&
                std::abs(shot.position.z - 1.55) < 1.e-6 &&
                shot.directional_projectile() && !shot.wind_charge() && !shot.fireball_family(),
                "mouth, direction and non-incendiary launch");
        auto copy = shot;
        copy.fireball().acceleration = .1;
        require(entity_payload_fault(copy).has_value(), "no embedded fireball parameters");
    }
}

CIRCUIT_TEST("trader llama and skeleton trap deadlines apply even without AI") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    SaddleScene s(**BundleRegistry::select_for_replay("java-1.21.8", portal_rules));
    auto merchant = of(EntityKind::trader_llama);
    merchant.mob().no_ai = true;
    auto& h = std::get<MountData>(merchant.mob().edit_equipped().profile.data);
    h.despawn = 2;
    h.tame = true;
    require(!riding::expires(s, merchant) && h.despawn == 2, "taming suspends expiry");
    h.tame = false;
    require(!riding::expires(s, merchant) && riding::expires(s, merchant), "zero is not an extra turn");
    auto horse = of(EntityKind::skeleton_horse);
    horse.mob().no_ai = true;
    auto& trap = std::get<MountData>(horse.mob().edit_equipped().profile.data);
    trap.trap = true;
    trap.trap_age = 17999;
    require(!riding::expires(s, horse) && trap.trap_age == 18000 && riding::expires(s, horse), "last trap turn");
    trap.trap = false;
    require(!riding::expires(s, horse), "disarmed trap");
}

CIRCUIT_TEST("links retain a single holder and a frozen copy through transfer, cut and reload") {
    using namespace circuit::contracts;
    namespace leads = circuit::gameplay::detail::leads;
    for (auto name : {"java-1.21.4", "java-1.21.8"}) {
        SaddleScene s(**BundleRegistry::select_for_replay(name, portal_rules));
        const bool now = s.bundle().protocol == 772;
        s.start(EntityKind::cow);
        auto& e = s.actor;
        auto& hand = s.inv.slots[hotbar_first];
        const auto use = [&](bool sneaking) {
            return leads::use(s, {s.inv.player, e.id, 0, true, sneaking}, e, hotbar_first, hand, false);
        };
        hand = {items::lead, 3};
        use(false).value().value()();
        require(e.leash() && e.leash()->holder == circuit::entity::Uuid{1, 2} && hand.count == 2, "one lead");
        const Entity frozen = e;
        require(!e.set_leash(Leash{.holder = e.uuid}) &&
                !e.set_leash(Leash{.holder = {5, 6}, .fence = BlockPos{}}) && e == frozen,
                "no self links and no ambiguous anchors");
        auto thief = leads::use(s, {s.guest.player, e.id, 0, true}, e, hotbar_first, hand, false);
        require(thief && !*thief && e == frozen && s.added.empty(), "cannot steal a live player's lead");
        s.inv.avatar->position.z = -5.5;
        leads::advance(s, e.id);
        const double y = now ? .003481675527010462 : 0.;
        const double z = now ? -.5884031983062353 : -.4;
        require(std::abs(e.velocity.y - y) < 1.e-7 && std::abs(e.velocity.z - z) < 1.e-7 &&
                e.animal_traits().held_motion && !entity_payload_fault(e),
                "center and forward attachment geometry before the living turn");
        require((now && e.leash()->home == BlockPos{0, -60, -6}) || (!now && !e.leash()->home),
                "only the later release persists a leash home");
        auto copy = e;
        copy.set_kind(EntityKind::item);
        require(copy.restore_fields(e.kind, e.fields()) && copy == e && !frozen.leash()->home &&
                frozen.velocity == Vec3{}, "the copy owns its own tags and forces");
        e = frozen;
        s.inv.avatar->position.z = .5;
        const BlockPos post{2, -60, 1};
        require(e.set_leash(Leash{.fence = post}), "saved knot");
        hand = {items::shears, 1};
        auto snip = use(false);
        if (now) {
            snip.value().value()();
            require(hand.damage == 1 && !e.leash() && s.added.size() == 1 &&
                    s.added.front().item().stack == ItemStack{items::lead, 1}, "cut once");
        } else require(!snip && hand.damage == 0 && e.leash()->fence == post, "legacy shears do not cut links");
        e = frozen;
        hand = {};
        use(false).value().value()();
        require(!e.leash() && s.added.size() == (now ? 2u : 1u) && frozen.leash(), "release to an item");
    }
}

CIRCUIT_TEST("taking a lead cannot create a self link when player and mob UUIDs coincide") {
    using namespace circuit::contracts;
    namespace leads = circuit::gameplay::detail::leads;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        s.start(EntityKind::cow);
        auto& e = s.actor;
        e.uuid = {s.inv.player.hi, s.inv.player.lo};
        auto& hand = s.inv.slots[hotbar_first];
        hand = {items::lead, 1};
        const auto click = [&] {
            return leads::use(s, {s.inv.player, e.id, 0, true}, e, hotbar_first, hand, false);
        };
        require(!click().value() && !e.leash(), "cannot install a self link");
        const BlockPos post{2, -60, 1};
        require(e.set_leash(Leash{.fence = post}), "tied to a fence");
        require(!click().value(), "cannot replace the fence with a self link");
        if (s.bundle().protocol == 772)
            require(!leads::knot(s, {s.inv.player, {}, 0, true, false, {}, post}), "cannot take it from the knot");
        require(e.leash() && e.leash()->fence == post && hand == ItemStack{items::lead, 1} &&
                s.added.empty() && s.log.empty(), "no partial detach, drop or hand change");
    }
}

CIRCUIT_TEST("a boost needs room for the rocket and every lead it releases") {
    using namespace circuit::contracts;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        s.start(EntityKind::cow);
        auto& other = s.mate.emplace(of(EntityKind::pig));
        other.id = {2};
        other.uuid = {1, 16};
        other.position = {1.5, -60., 2.5};
        const Leash held{.holder = {s.inv.player.hi, s.inv.player.lo}};
        require(s.actor.set_leash(held) && other.set_leash(held), "two leads");
        s.inv.avatar->glide.emplace();
        auto& hand = s.inv.slots[hotbar_first];
        hand = {items::firework_rocket, 1};
        const auto boost = [&] {
            return circuit::gameplay::detail::plan_boost(s, {s.inv.player, hotbar_first, 41});
        };
        const bool modern = s.bundle().protocol == 772;
        if (modern) {
            s.capacity = 2;
            require(!boost() && s.actor.leash() && other.leash() && hand.count == 1 &&
                    s.added.empty() && s.log.empty(), "one id short leaves the boost untouched");
        }
        s.capacity = modern ? 3 : 1;
        boost().value()();
        require(hand.empty() && s.added.size() == s.capacity && s.added.front().kind == EntityKind::firework_rocket,
                "rocket first and one debit");
        require(bool(s.actor.leash()) == !modern && bool(other.leash()) == !modern, "only the newer boost cuts leads");
        if (modern) for (unsigned i : {1, 2})
            require(s.added[i].item().stack == ItemStack{items::lead, 1}, "one lead per link");
    }
}

CIRCUIT_TEST("the newer knot takes and returns a group and a single shear cuts all its strands") {
    using namespace circuit::contracts;
    namespace leads = circuit::gameplay::detail::leads;
    SaddleScene s(**BundleRegistry::select_for_replay("java-1.21.8", portal_rules));
    s.start(EntityKind::cow);
    auto& a = s.actor;
    auto& b = s.mate.emplace(of(EntityKind::pig));
    b.id = {2};
    b.uuid = {1, 16};
    b.position = {1.5, -60., 2.5};
    const BlockPos post{2, -60, 1};
    require(a.set_leash(Leash{.fence = post}) && b.set_leash(Leash{.fence = post}), "two strands");
    PlayerUseAnimal action{s.inv.player, {}, 0, true, true, {}, post};
    require(!leads::knot(s, action) && a.leash() && b.leash(), "secondary action never detaches");
    action.sneaking = false;
    leads::knot(s, action).value()();
    require(a.leash()->holder == circuit::entity::Uuid{1,2} && *a.leash() == *b.leash() &&
            s.added.empty(), "transfer both leads without drops");
    require(a.set_leash({}), "free the new holder");
    const auto bind = leads::use(s, {s.inv.player, a.id, 0, true, true}, a, hotbar_first, {}, false);
    bind.value().value()();
    require(b.leash()->holder == a.uuid && !a.leash(), "mob to mob");
    require(a.set_leash(Leash{.holder = {1, 2}}), "the holder has its own lead");
    auto& hand = s.inv.slots[hotbar_first];
    hand = {items::shears, 1};
    auto snip = [&] { return leads::use(s, {s.inv.player, a.id, 0, true}, a, hotbar_first, hand, false); };
    s.capacity = 1;
    require(!snip().value() && a.leash() && b.leash() && !hand.damage, "preflight the entire cut");
    s.capacity = 2;
    snip().value().value()();
    require(!a.leash() && !b.leash() && hand.damage == 1 && s.added.size() == 2, "two drops, one wear");
}
CIRCUIT_TEST("ghastlings grow by whole seconds and adults accept a harness, passengers and shears") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    SaddleScene s(**BundleRegistry::select_for_replay("java-1.21.8", portal_rules));
    s.start(EntityKind::happy_ghast);
    auto& e = s.actor;
    e.tick_count = 4;
    auto& a = e.mob().edit_equipped();
    auto& p = a.profile;
    p.age = -23997;
    require(!s.hand(items::red_harness) && !s.hand(items::saddle), "young cannot carry a player");
    s.hand(items::snowball).value()();
    require(p.age == -21617 && p.forced_age == 2380 && s.inv.slots[hotbar_first].empty(), "whole seconds");
    p.age = -47;
    s.hand(items::snowball).value()();
    require(p.age == -47 && p.forced_age == 2380 && s.inv.slots[hotbar_first].empty(), "last second is not skipped");
    p.age = 0;
    require(!s.hand(items::snowball) && !s.hand(0), "no adult food or bare seat");
    s.hand(items::red_harness).value()();
    require(p.at(GearSlot::body) == ItemStack{items::red_harness, 1} && p.drop[6] == 2.f &&
            !e.mob().persistent && !s.hand(0, true), "body attachment and shift");
    s.hand(items::blue_harness).value()();
    const auto key = s.inv.player;
    require(a.riders[0] == key && s.inv.avatar->position == Vec3{.5, -56.6, 2.5} &&
            s.inv.slots[hotbar_first].item == items::blue_harness, "occupied body boards without replacement");
    riding::board(s, e, s.guest.player).value()();
    require(!riding::ride(s, {s.guest.player, e.id, PlayerMount::Action::move, 0, e.position}),
            "only the driver moves the mount");
    riding::leave(s, e, key, true);
    require(a.riders[0] == s.guest.player && s.inv.avatar->position == Vec3{.5, -56., 2.5} &&
            std::get<HappyGhastData>(p.data).still == 10, "promote and stand on top");
    s.hand(items::shears).value()();
    require(a.riders[1] == key && s.inv.slots[hotbar_first].damage == 0 && s.added.empty(),
            "occupied mount keeps its harness");
    riding::release(s, e);
    s.hand(items::shears).value()();
    require(a.riders == riding::Riders{} && p.at(GearSlot::body).empty() && e.mob().persistent &&
            s.inv.slots[hotbar_first].damage == 1 && s.added.size() == 1 &&
            s.added.front().item().stack == ItemStack{items::red_harness, 1}, "one drop and one wear");
    require(std::ranges::count(s.log, TraceKind::goggles_down, &TraceRecord::kind) == 1 &&
            std::ranges::count(s.log, TraceKind::goggles_up, &TraceRecord::kind) == 1,
            "only first board and last leave flip goggles");
}

CIRCUIT_TEST("striders grow on warped fungus and accept only their own mounted control") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    using Move = PlayerMount::Action;
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        s.start(EntityKind::strider);
        auto& e = s.actor;
        auto& a = e.mob().edit_equipped();
        auto& p = a.profile;
        p.age = -1184;
        require(!s.hand(items::saddle) && !s.hand(items::crimson_fungus), "young strider and wrong fungus");
        s.hand(items::warped_fungus).value()();
        require(p.age == -1084 && p.forced_age == 100 && !p.love, "whole seconds of growth");
        p.age = 0;
        s.hand(items::warped_fungus).value()();
        const auto key = s.inv.player;
        require(p.love == 600 && p.love_cause == key && !s.hand(items::warped_fungus), "one love event");
        require(!s.hand(0), "requires saddle");
        s.hand(items::saddle).value()();
        require(p.at(GearSlot::saddle) == ItemStack{items::saddle, 1} &&
                p.drop[7] == (s.bundle().protocol == 772 ? 2.f : 0.f), "saddle format");
        s.hand(0).value()();
        require(a.riders[0] == key && s.inv.avatar->position == Vec3{.5, -58.899999952316286, 2.5} &&
                !riding::board(s, e, s.guest.player), "one strider seat");
        const PlayerMount boost{key, e.id, Move::boost, 1};
        auto& rod = s.inv.slots[offhand_slot];
        rod = {items::carrot_on_a_stick, 1};
        require(!riding::ride(s, boost) && !riding::steered(s, e), "pig control rejected");
        rod = {items::warped_fungus_on_a_stick, 1};
        riding::ride(s, boost).value()();
        require(a.boost >= 140 && a.boost <= 980 && a.remaining == a.boost && rod.damage == 1 &&
                !riding::ride(s, boost) && !riding::ride(s, {key, e.id, Move::open}), "single boost debit");
        riding::ride(s, {key, e.id, Move::leave}).value()();
        require(a.riders[0] == PlayerKey{} && s.inv.avatar->position == Vec3{.5, -60., 3.5}, "safe front exit");
    }
}

CIRCUIT_TEST("pig seats reject a second rider and the control rod has one debit per boost") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    using Move = PlayerMount::Action;
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        s.start(EntityKind::pig);
        auto& e = s.actor;
        auto& pig = e.animal();
        pig.timers.age = -23;
        require(!s.hand(items::saddle) && !s.hand(0), "no young passenger vehicle");
        pig.timers.age = 0;
        require(!s.hand(0), "missing saddle");
        s.hand(items::saddle).value()();
        require(riding::equipped(e, 0).item == items::saddle &&
                pig.pig.read().drop == (s.bundle().protocol == 772 ? 2.f : 0.f), "release-specific saddle");
        require(!s.hand(items::carrot_on_a_stick, true), "secondary control does not mount");
        s.hand(0).value()();
        const auto key = s.inv.player;
        require(pig.pig.read().rider == key && s.inv.avatar->position == Vec3{.5, -59.73125002384186, 2.5} &&
                !riding::board(s, e, s.guest.player), "one authoritative seat");
        const PlayerMount move{key, e.id, Move::move, 1, {1., -60., 2.5}, 0, 0};
        require(!riding::ride(s, move) && !riding::ride(s, {key, e.id, Move::open}), "no steering with empty hands");
        auto& tool = s.inv.slots[offhand_slot];
        tool = {items::carrot_on_a_stick, 1, 19};
        riding::ride(s, move).value()();
        require(e.position == move.position && s.inv.avatar->position == riding::seat(e), "offhand steering");
        const PlayerMount boost{key, e.id, Move::boost, 1};
        require(!riding::ride(s, {key, e.id, Move::boost, 0}), "use is hand-specific");
        riding::ride(s, boost).value()();
        require(tool == ItemStack{items::fishing_rod, 1} && s.log.back().kind == TraceKind::player_bow_broken &&
                pig.pig.read().remaining >= 140 && pig.pig.read().remaining <= 980, "the rod survives a broken carrot");
        tool = {items::carrot_on_a_stick, 1};
        require(!riding::ride(s, boost) && !tool.damage, "no stacked boost");
        pig.pig.edit().remaining = 0;
        riding::ride(s, boost).value()();
        require(tool.damage == 7 && !riding::ride(s, boost), "one survival debit");
        pig.pig.edit().remaining = 0;
        s.inv.avatar->game_mode = 1;
        riding::ride(s, boost).value()();
        require(tool.damage == 7, "no creative debit");
        riding::ride(s, {key, e.id, Move::leave}).value()();
        require(!s.inv.avatar->vehicle.value && pig.pig.read().rider == PlayerKey{} &&
                s.inv.avatar->position == Vec3{.5, -60., 2.5}, "adjacent dismount cell");
        if (s.bundle().protocol == 772) {
            s.hand(items::shears).value()();
            require(riding::equipped(e, 0).empty() && s.added.size() == 1 &&
                    s.added.front().item().stack.item == items::saddle, "one modern saddle drop");
        }
    }
}

CIRCUIT_TEST("a dying pig releases its driver and honors the release-specific mob loot rule") {
    using namespace circuit::contracts;
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        s.start(EntityKind::pig);
        s.hand(items::saddle).value()();
        s.hand(0).value()();
        const std::array victims{BoundActor{s.actor.id, s.actor.uuid.high, s.actor.uuid.low, s.dimension()}};
        const bool legacy = s.bundle().protocol == 769;
        if (legacy) {
            s.capacity = 0;
            require(!animal::plan_kill(s, victims) && s.inv.avatar->vehicle == s.actor.id && s.actor.animal_health() > 0,
                    "reserve the old saddle before touching the rider");
            s.capacity = 1;
        }
        animal::plan_kill(s, victims).value()();
        require(s.actor.animal_health() == 0 && s.actor.animal().pig.read().rider == PlayerKey{} &&
                !s.inv.avatar->vehicle.value && !entity_payload_fault(s.actor), "both links released on death");
        require(s.added.size() == static_cast<unsigned>(legacy) && (!legacy ||
                s.added.front().item().stack == ItemStack{items::saddle, 1}), "only 769 ignores doMobLoot");
    }
}

CIRCUIT_TEST("mounted falls preserve both passengers and use release-specific damage") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        s.start(EntityKind::camel);
        riding::board(s, s.actor, s.inv.player).value()();
        riding::board(s, s.actor, s.guest.player).value()();
        riding::fall(s, riding::passengers(s.actor), 10., 2.f);
        const auto expected = s.bundle().protocol == 769 ? 18.f : 13.f;
        require(s.inv.avatar->living.health == expected && s.guest.avatar->living.health == expected &&
                riding::passengers(s.actor) == riding::Riders{s.inv.player, s.guest.player}, "ten-block landing");
        auto& m = s.actor.mob();
        m.silent = true;
        std::get<MountData>(m.edit_equipped().profile.data).last_pose = -1;
        riding::equip(s, s.actor, 0, {items::saddle, 1});
        riding::sync(s, s.actor);
        riding::ride(s, {s.inv.player, s.actor.id, PlayerMount::Action::move, 1, {.75, -60., 2.5}}).value()();
        require(s.log.back().kind == TraceKind::camel_pose && s.actor.position.x == .5 &&
                s.inv.avatar->position == riding::seat(s.actor) && s.guest.avatar->position == s.inv.avatar->position,
                "the first move stands up both silent seats in place");
    }
}

CIRCUIT_TEST("a camel keeps two seats, a single controller and one parked owner") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    using A = PlayerMount::Action;
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        SaddleScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        s.start(EntityKind::camel);
        auto& e = s.actor;
        s.hand(items::saddle).value()();
        s.hand(0).value()();
        mounts::board(s, e, s.guest.player).value()();
        const auto key = s.inv.player, second = s.guest.player;
        require(e.mob().equipped().riders == mounts::Riders{key, second} &&
                s.inv.avatar->position == Vec3{.5, -58.6, 2.5} && s.inv.avatar->position == s.guest.avatar->position,
                "two local views, one server location");
        require(!mounts::board(s, e, key) && !mounts::ride(s, {second, e.id, A::jump, 92}),
                "neither duplicate nor rear driver");
        require(boats::parking(s, PlayerPresence{key, {}, false, false}).empty(), "second rider keeps the camel live");
        mounts::ride(s, {key, e.id, A::jump, 95}).value()();
        require(e.mob().equipped().dash == 55 && !mounts::ride(s, {key, e.id, A::jump, 1}), "dash cooldown");
        PlayerMount move{key, e.id, A::move, 1, {6.5, -60., 2.5}, 90.f, 10.f};
        s.wall = true;
        require(!mounts::ride(s, move), "a swept body cannot skip a wall");
        s.wall = false;
        mounts::ride(s, move).value()();
        require(e.position == move.position && s.inv.avatar->position == mounts::seat(e) &&
                s.guest.avatar->position == mounts::seat(e), "move the pair");
        mounts::ride(s, {key, e.id, A::leave}).value()();
        require(!s.inv.avatar->vehicle.value && e.mob().equipped().riders[0] == second &&
                e.mob().equipped().riders[1] == PlayerKey{}, "rear rider gains control");
        auto parked = boats::parking(s, PlayerPresence{second, {}, false, false});
        require(parked.size() == 1, "last rider takes the root");
        boats::detach(s, second);
        boats::park(s, second, std::move(parked), [&](EntityId id) { s.remove_entity(id); });
        require(boats::valid_parked(s.guest), "private root image remains linked");
        std::uint64_t next = 72;
        auto returned = boats::resume_root(std::exchange(s.guest.saved_boat, {}), next, s.bundle());
        require(!s.guest.avatar->vehicle.value, "nobody is linked to a body that is not in the world");
        boats::seat_returned(s, returned.front());
        require(returned.size() == 1 && returned[0].id.value == 72 && returned.front().uuid == e.uuid &&
                s.guest.avatar->vehicle == returned[0].id && next == 73 && s.guest.saved_boat.empty(),
                "one return under a fresh local id");
    }
}

CIRCUIT_TEST("mount and hoglin parents reserve the whole birth before resetting love") {
    using namespace circuit::contracts;
    namespace riding = circuit::gameplay::detail::mounts;
    for (const auto kind : {EntityKind::horse, EntityKind::camel, EntityKind::hoglin, EntityKind::strider}) {
        SaddleScene s(**BundleRegistry::select_for_replay("java-1.21.8", portal_rules));
        s.start(kind);
        auto& e = s.actor;
        auto& p = e.mob().edit_equipped().profile;
        if (kind == EntityKind::horse) std::get<MountData>(p.data).tame = true;
        p.love = 600;
        s.mate = e;
        s.mate->id = {2};
        s.mate->uuid = {1, 19};
        s.mate->position.x += 1.5;
        if (kind == EntityKind::horse) {
            e.mob().health = 20.f;
            require(!riding::herd(s, e) && !e.mob().equipped().mate.value, "a wounded horse cannot court");
            e.mob().health = 53.f;
        }
        s.capacity = 0;
        for (int tick = 0; tick < 111; ++tick) (void)riding::herd(s, e);
        require(s.added.empty() && e.mob().equipped().profile.love && s.mate->mob().equipped().profile.love,
                "no capacity means no cooldown");
        s.capacity = 1;
        (void)riding::herd(s, e);
        require(s.added.size() == 1 && s.added.front().kind == kind &&
                s.added.front().mob().equipped().profile.age == -24000 &&
                e.mob().equipped().profile.age == 6000 && s.mate->mob().equipped().profile.age == 6000,
                "one baby and two cooldowns");
    }
}
CIRCUIT_TEST("pillagers lose their target when disarmed and recheck sight before each draw") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        GameData data;
        std::vector<ItemStack> loaded;
        data.charged_projectiles_of = [&](const ComponentPatch&) { return std::optional{loaded}; };
        data.with_charged_projectiles = [&](const ComponentPatch&, std::span<const ItemStack> ammo) {
            loaded.assign(ammo.begin(), ammo.end());
            return std::optional{ComponentPatch{}};
        };
        EquipmentScene s(**BundleRegistry::select_for_replay(game, portal_rules), &data);
        auto& e = s.actor = of(EntityKind::pillager);
        e.uuid = {12, 19};
        e.position = {.5, 65., 6.5};
        auto& a = e.mob().edit_equipped();
        a.profile.gear = {};
        auto resident = of(EntityKind::villager);
        resident.edit_resident().age = 0;
        require(!raiders::prey(e, resident), "no melee fallback");
        a.profile.gear[1] = {items::crossbow, 1};
        require(arrow_shooter(e) && raiders::prey(e, resident), "offhand is usable");
        resident.edit_resident().age = -20;
        require(!raiders::prey(e, resident), "spare children");
        const auto tick = [&] { require(raiders::ranged(s, e, {.5, 65., .5}, 1.8f), "ranged turn"); };
        for (int i = 0; i < 4; ++i) tick();
        require(!a.charging && !raiders::stand(e, 6.), "approach");
        tick();
        require(a.charging && a.charge == 1 && raiders::stand(e, 6.), "start draw");
        raiders::lost_target(e);
        require(!a.charging && !a.charge && !a.sight && loaded.empty(), "cancel before loading");
        for (int i = 0; i < 29; ++i) tick();
        require(loaded.size() == 1 && !a.charging && a.shot_delay >= 20, "loaded");
        for (auto ticks = a.shot_delay; ticks; --ticks) tick();
        require(loaded.empty() && a.profile.gear[1].damage == 1 && s.added.size() == 1, "release");
        const auto& bolt = s.added.front();
        require(bolt.arrow().shot->mob_owner() == e.uuid && bolt.velocity.z < 0 &&
                std::abs(bolt.position.y - 66.5575) < .000001, "shooter and muzzle");
        for (const auto cue : {TraceKind::pillager_draw, TraceKind::pillager_draw_middle,
                               TraceKind::pillager_loaded, TraceKind::pillager_shot})
            require(std::ranges::count(s.log, cue, &TraceRecord::kind) == 1, "each cue once");
    }
}

CIRCUIT_TEST("illagers select adults and guards, Johnny widens the set without attacking his allies") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    auto axe = of(EntityKind::vindicator);
    auto cow = of(EntityKind::cow);
    require(!raiders::prey(axe, cow) && raiders::prey(axe, of(EntityKind::iron_golem)), "ordinary targets");
    std::get<RaiderData>(axe.mob().edit_equipped().profile.data).johnny = true;
    require(raiders::prey(axe, cow) && !raiders::prey(axe, of(EntityKind::evoker)) &&
            !raiders::prey(axe, of(EntityKind::witch)), "Johnny exclusions");
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        GameData data;
        EquipmentScene s(**BundleRegistry::select_for_replay(game, portal_rules), &data);
        auto& e = s.actor = of(EntityKind::illusioner);
        e.uuid = {12, 19};
        e.position = {.5, 65., 6.5};
        auto& a = e.mob().edit_equipped();
        a.profile.gear[0] = {items::bow, 1};
        const auto tick = [&] { require(raiders::ranged(s, e, {1., 65., .5}, 1.95), "bow turn"); };
        for (int i = 0; i < 20; ++i) tick();
        require(a.charging && s.added.empty() && raiders::stand(e, 10.), "full draw");
        tick();
        require(!a.charging && a.shot_delay && s.added.size() == 1 && arrow_shooter(e) &&
                s.added.front().arrow().shot->mob_owner() == e.uuid &&
                s.log.back().kind == TraceKind::illusioner_shoot, "bow release");
    }
}

CIRCUIT_TEST("ravager telegraph, pressure and selective damage use the same delayed box on both releases") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    struct Arena final : EquipmentScene {
        using EquipmentScene::EquipmentScene;
        std::vector<Entity> mobs;
        std::vector<Presence> presences() override { return {}; }
        std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override {
            std::vector<EntityId> ids;
            for (const auto& e : mobs) ids.push_back(e.id);
            return ids;
        }
        Entity* entity(EntityId id) override {
            if (id == actor.id) return &actor;
            for (auto& e : mobs) if (e.id == id) return &e;
            return nullptr;
        }
        const Entity* peek_entity(EntityId id) override { return entity(id); }
        void place(EntityKind type, double x, double z) {
            auto& e = mobs.emplace_back(of(type));
            e.id = EntityId{mobs.size() + 1};
            e.uuid = {7, e.id.value};
            e.mob().no_ai = true;
            e.position = {x + .5, 65., z + .5};
        }
    };
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        GameData data;
        Arena s(**BundleRegistry::select_for_replay(game, portal_rules), &data);
        auto& beast = s.actor = of(EntityKind::ravager);
        beast.uuid = {7, 1};
        beast.position = {.5, 65., .5};
        beast.mob().no_ai = true;
        auto& role = std::get<RaiderData>(beast.mob().edit_equipped().profile.data);
        role.attack = 3;
        role.stun = 1;
        s.place(EntityKind::pillager, -2., 0.);
        s.place(EntityKind::vex, 4., 4.);
        s.place(EntityKind::ravager, 1., 0.);
        s.place(EntityKind::vex, 6., 0.);
        raiders::advance(s, beast);
        require(!role.stun && role.roar == 20 && role.attack == 2 && raiders::occupied(beast) &&
                s.log.size() == 1 && s.log.front().kind == TraceKind::ravager_roar, "open the roar");
        for (int i = 0; i < 9; ++i) raiders::advance(s, beast);
        require(s.mobs[0].velocity == Vec3{} && s.mobs[1].mob().health == 14.f, "telegraph without contact");
        raiders::advance(s, beast);
        require(s.mobs[0].velocity == Vec3{-2., .2, 0.} && s.mobs[0].mob().health == 24.f, "illager impulse only");
        require(s.mobs[1].mob().health == 8.f && std::abs(s.mobs[1].velocity.x - .7828427166893) < 1.e-6,
                "corner of box, not a sphere");
        require(s.mobs[2].velocity == Vec3{} && s.mobs[2].mob().health == 100.f &&
                s.mobs[3].velocity == Vec3{} && s.mobs[3].mob().health == 14.f, "exempt and out of range");
        for (int i = 0; i < 10; ++i) raiders::advance(s, beast);
        require(!raiders::occupied(beast) && s.mobs[0].velocity.x == -2., "one impulse before recovery");
    }
}

CIRCUIT_TEST("vex life counts down even with disabled movement, and its ownerless form has no timer") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    namespace cue = animal_arrow_event;
    const auto source = cue::environment_flags(cue::Environment::starve);
    require(cue::valid_source(TraceKind::animal_environment_hurt, cue::ground_flags(GroundSpecies::vex, false) | source) &&
            !cue::valid_source(TraceKind::animal_environment_hurt, cue::ground_flags(GroundSpecies::pillager, false) | source),
            "limited life is a typed damage source");
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        GameData data;
        EquipmentScene s(**BundleRegistry::select_for_replay(game, portal_rules), &data);
        auto& e = s.actor = of(EntityKind::vex);
        e.position = {.5, 65., 6.5};
        e.mob().no_ai = true;
        raiders::advance(s, e);
        require(e.mob().no_gravity && e.mob().health == 14.f && s.log.empty(), "ordinary summon");
        const auto life = [&] { return std::get<VexData>(e.mob().equipped().profile.data).life; };
        std::get<VexData>(e.mob().edit_equipped().profile.data).life = 1;
        raiders::advance(s, e);
        require(e.mob().health == 13.f && life() == 20 &&
                s.log.back().kind == TraceKind::animal_environment_hurt, "first pulse");
        for (int i = 0; i < 20; ++i) {
            e.mob().age_wound();
            raiders::advance(s, e);
        }
        require(e.mob().health == 12.f && life() == 20, "one point per second");
    }
}

namespace {
struct SpellScene final : EquipmentScene {
    using EquipmentScene::EquipmentScene;
    Entity sheep{EntityKind::sheep};
    bool grief{true};
    std::int32_t game_rule(std::string_view key) override {
        require(key == "mobGriefing", "wool conversion rule");
        return grief;
    }
    Sky sky() override { return {}; }
    std::uint8_t difficulty() override { return 3; }
    const PlayerInventory* peek_player(circuit::contracts::PlayerKey who) override {
        return who == inv.player ? &inv : nullptr;
    }
    BlockState load_block(BlockPos pos) override { return pos.y == -61 ? blocks::stone() : BlockState{}; }
    std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override {
        return sheep.id.value ? std::vector{sheep.id} : std::vector<EntityId>{};
    }
    EntityId shooter_id(circuit::entity::Uuid id) override { return sheep.uuid == id ? sheep.id : EntityId{}; }
    Entity* entity(EntityId id) override { return id == sheep.id ? &sheep : EquipmentScene::entity(id); }
    const Entity* peek_entity(EntityId id) override { return entity(id); }
    Entity& start(EntityKind type) {
        inv.player = {12, 2};
        auto& a = inv.avatar.emplace();
        a.game_mode = 0;
        a.position = {.5, -60., .5};
        actor = of(type);
        actor.mob().activity.target = inv.player;
        actor.uuid = {11, 31};
        actor.position = {.5, -60., 5.5};
        capacity = 32;
        return actor;
    }
};
}

namespace {
struct RaidScene final : EquipmentScene {
    using EquipmentScene::EquipmentScene;
    RaidState state;
    BlockState bell;
    BlockPos at{4,-60,1};
    std::uint8_t mode{2};
    bool stop{};
    Tick now() const override { return 1; }
    std::uint8_t difficulty() override { return mode; }
    std::int32_t game_rule(std::string_view key) override { return key == "disableRaids" && stop; }
    std::vector<Presence> presences() override { return {*presence_of(inv.player)}; }
    const PlayerInventory* peek_player(circuit::contracts::PlayerKey who) override {
        return who == inv.player ? &inv : nullptr;
    }
    RaidState* raid_state() override { return &state; }
    std::optional<int> column_top(int,int) override { return -61; }
    BlockState load_block(BlockPos p) override {
        return p == at ? bell : p.y == -61 ? blocks::stone() : blocks::air();
    }
    std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override {
        std::vector<EntityId> ids{actor.id};
        for (const auto& member : added) ids.push_back(member.id);
        return ids;
    }
    Entity* entity(EntityId id) override {
        if (id == actor.id) return &actor;
        for (auto& member : added) if (member.id == id) return &member;
        return nullptr;
    }
    const Entity* peek_entity(EntityId id) override { return entity(id); }
    EntityId spawn_entity(const Entity& e) override {
        const auto id = EquipmentScene::spawn_entity(e);
        added.back().uuid = {9,id.value};
        return id;
    }
    EntityId shooter_id(circuit::entity::Uuid uuid) override {
        for (const auto& member : added) if (member.uuid == uuid) return member.id;
        return {};
    }
    void settle() {
        inv.player = {1,2};
        auto& a = inv.avatar.emplace();
        a.position = {.5,-60,.5};
        a.game_mode = 0;
        actor = of(EntityKind::villager);
        actor.position = {4.5,-60,.5};
        actor.edit_resident().meeting = VillageSite{dimension(),at};
        const auto id = registry::find_block(bundle().schema.content_release, "bell").value();
        bell = BlockState::registered(registry::block(id).default_state);
        capacity = 40;
    }
};
}

CIRCUIT_TEST("bad omen locks the village origin, expires into a raid and can be cleared before launch") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        GameData data;
        data.captain_banner = {items::iron_axe,1};
        RaidScene s(**BundleRegistry::select_for_replay(version, portal_rules), &data);
        s.settle();
        auto& life = s.inv.avatar->living;
        living::give(life, 30, {2,120000});
        const auto p = *s.presence_of(s.inv.player);
        auto& level = s.state.levels[0];
        s.mode = 0;
        raids::tick(s);
        require(s.state.empty() && living::amplifier(life, 30), "peaceful retains bad omen");
        s.mode = 2;
        raids::tick(s);
        require(s.state.marks.size() == 1 && !living::amplifier(life, 30) &&
                living::amplifier(life, 34) == 2 && life.effects.front().levels.front().duration == 600,
                "thirty seconds and the same amplifier");
        life.effects.clear();
        raids::tick(s);
        require(s.state.empty(), "cleared by milk");
        living::give(life, 30, {2,120000});
        raids::tick(s);
        life.effects.front().levels.front().duration = 1;
        auto away = p;
        away.position.x = -40;
        raids::omens(s, s.state, &level, away);
        life.effects.clear();
        require(s.state.marks.empty() && level.events.size() == 1, "one event on expiry");
        auto& r = level.events.front();
        require(r.center == s.at && r.limit() == 6 && r.id == 2 && r.omen == 3 && r.cooldown == 300,
                "normal with an extra wave anchored to the claimed bell");
        r.cooldown = 1;
        r.spawn = BlockPos{80,-60,0};
        raids::tick(s);
        require(s.state.valid() && r.groups == 1 && r.total >= 96 && s.added.size() == r.members.size(),
                "linked first wave");
        require(std::ranges::count_if(s.added, [](const auto& e) {
            return std::get<RaiderData>(e.mob().equipped().profile.data).leader;
        }) == 1, "one captain");
        const auto base = r.members.size();
        auto witch = of(EntityKind::witch);
        witch.mob().edit_witch().can_join_raid = true;
        witch.position = {4.5,-60,8.5};
        s.spawn_entity(witch);
        witch.mob().edit_witch().can_join_raid = false;
        const auto outsider = s.spawn_entity(witch);
        auto stay = of(EntityKind::vindicator);
        stay.position = {8.5,-60,10.5};
        std::get<RaiderData>(stay.mob().edit_equipped().profile.data).can_join = false;
        s.spawn_entity(stay);
        r.ticks = 19;
        raids::tick(s);
        require(r.members.size() == base+1 && raids::joined(s,s.added[base]) == &r &&
                !raids::joined(s,s.added.back()), "only eligible reinforcements join");
        require(!raids::joined(s, *s.peek_entity(outsider)), "a witch at the same spot with CanJoinRaid clear stays out");
        raids::credit(s, s.added.front(), s.inv.player);
        for (auto& e : s.added) e.mob().health = 0;
        raids::tick(s);
        require(r.members.empty() && r.cooldown == 300, "next wave delay");
        r.cooldown = 0;
        r.groups = 6;
        r.post = 40;
        raids::tick(s);
        require(r.status == RaidStatus::victory && living::amplifier(life, 31) == 2, "reward the killer");
        s.stop = true;
        raids::tick(s);
        require(level.events.empty(), "disableRaids dismisses the bar");
    }
}

CIRCUIT_TEST("bad omen turns and runs out while raids are disabled but starts none") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (auto version : {"java-1.21.4", "java-1.21.8"})
        for (const bool stop : {true, false}) {
            GameData data;
            RaidScene s(**BundleRegistry::select_for_replay(version, portal_rules), &data);
            s.settle();
            s.stop = stop;
            auto& life = s.inv.avatar->living;
            living::give(life, 30, {0, 120000});
            raids::tick(s);
            require(!living::amplifier(life, 30) && living::amplifier(life, 34) == 0 &&
                    life.effects.front().levels.front().duration == 600, "the omen turns");
            raids::tick(s);
            require(living::amplifier(life, 34) == 0 && s.state.marks.size() == 1, "and stays");
            life.effects.front().levels.front().duration = 1;
            raids::tick(s);
            require(s.state.marks.empty() && s.state.levels[0].events.empty() == stop, "a raid only when they are enabled");
        }
}

CIRCUIT_TEST("a witch switches from instant aid to regeneration above four points") {
    using circuit::gameplay::detail::remedy;
    require(remedy(3.f) == "minecraft:healing" && remedy(4.f) == "minecraft:healing", "critical");
    require(remedy(4.01f) == "minecraft:regeneration" && remedy(7.f) == "minecraft:regeneration", "recovered");
}

CIRCUIT_TEST("raid waves keep guaranteed witch and mounted groups including the hard bonus wave") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    using enum EntityKind;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        RaidScene s(**BundleRegistry::select_for_replay(version, portal_rules));
        s.mode = 3;
        Raid r;
        r.waves = 7;
        r.omen = 2;
        for (unsigned i = 1; i <= 8; ++i) {
            r.groups = i-1;
            const auto wave = raids::roster(s,r);
            const auto count = [&](EntityKind kind) { return std::ranges::count(wave,kind,&raids::Entry::kind); };
            const auto seats = std::ranges::count(wave,true,&raids::Entry::riding);
            require(seats == (i >= 7 ? 2 : i == 5 ? 1 : 0), "mounted wave");
            if (i == 4) require(count(witch) == 3, "witch wave");
            if (i >= 7) require(count(evoker) == 3 && count(vindicator) >= 6 && count(ravager) >= 2,
                                "evoker and vindicator riders");
        }
        r.groups = 8;
        require(raids::roster(s,r).empty(), "no extra group after the bonus");
    }
}

CIRCUIT_TEST("every wave of a raid has as many raiders of each kind as recorded") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    using enum EntityKind;
    // The fewest and the most in villages/waves and villages/first_waves, the same on both releases.
    struct Range { int least, most; bool operator==(const Range&) const = default; };
    struct Wave { Range pillagers, vindicators, evokers, witches, ravagers; };
    const std::vector<std::vector<Wave>> recorded{
        {{{4, 5}, {0, 1}, {0, 0}, {0, 0}, {0, 0}}, {{3, 4}, {2, 3}, {0, 0}, {0, 0}, {0, 0}},
         {{3, 4}, {0, 1}, {0, 0}, {0, 0}, {1, 1}}, {{3, 4}, {0, 1}, {0, 0}, {0, 0}, {1, 1}}},
        {{{4, 5}, {0, 1}, {0, 0}, {0, 0}, {0, 0}}, {{3, 4}, {2, 3}, {0, 0}, {0, 0}, {0, 0}},
         {{3, 4}, {0, 1}, {0, 0}, {0, 1}, {1, 1}}, {{4, 5}, {1, 2}, {0, 0}, {3, 3}, {0, 0}},
         {{5, 6}, {4, 5}, {1, 1}, {0, 1}, {1, 1}}, {{4, 5}, {4, 5}, {1, 1}, {0, 1}, {1, 2}}},
        {{{4, 6}, {0, 2}, {0, 0}, {0, 0}, {0, 0}}, {{3, 5}, {2, 4}, {0, 0}, {0, 0}, {0, 0}},
         {{3, 5}, {0, 2}, {0, 0}, {0, 1}, {1, 1}}, {{4, 6}, {1, 3}, {0, 0}, {3, 3}, {0, 0}},
         {{5, 7}, {4, 6}, {1, 1}, {0, 1}, {1, 1}}, {{4, 6}, {2, 4}, {1, 1}, {0, 1}, {0, 0}},
         {{2, 4}, {6, 8}, {3, 3}, {1, 2}, {2, 2}}, {{2, 4}, {6, 8}, {3, 3}, {1, 2}, {2, 3}}}};
    for (std::uint8_t mode : {1, 2, 3}) for (std::size_t i = 0; i < recorded[mode - 1].size(); ++i) {
        const auto& waves = recorded[mode - 1];
        RaidScene s(**BundleRegistry::select_for_replay("java-1.21.8", portal_rules));
        s.mode = mode;
        Raid r;
        r.waves = static_cast<std::uint8_t>(waves.size() - 1);
        r.omen = 2;
        r.groups = static_cast<std::uint8_t>(i);
        std::map<EntityKind, Range> seen;
        for (int roll = 0; roll < 400; ++roll) {
            const auto wave = raids::roster(s, r);
            for (auto kind : {pillager, vindicator, evoker, witch, ravager}) {
                const auto n = static_cast<int>(std::ranges::count(wave, kind, &raids::Entry::kind));
                auto& range = seen.try_emplace(kind, n, n).first->second;
                range = {std::min(range.least, n), std::max(range.most, n)};
            }
        }
        const auto& w = waves[i];
        require(seen[pillager] == w.pillagers && seen[vindicator] == w.vindicators && seen[evoker] == w.evokers &&
                seen[witch] == w.witches && seen[ravager] == w.ravagers,
                std::format("difficulty {} wave {}", mode, i + 1));
    }
}

CIRCUIT_TEST("the weapons of a raid carry one enchantment that grows with the wave, and no multishot") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    // villages/waves at level five, where three weapons in four are enchanted.
    std::set<std::string> lists;
    GameData data;
    data.captain_banner = {items::iron_axe, 1};
    data.enchanted = [&](const auto& levels) -> std::optional<ComponentPatch> {
        std::string text;
        for (const auto& [name, level] : levels) text += std::format("{} {} ", name.substr(name.find(':') + 1), level);
        lists.insert(text);
        return ComponentPatch{};
    };
    RaidScene s(**BundleRegistry::select_for_replay("java-1.21.8", portal_rules), &data);
    s.settle();
    s.mode = 3;
    for (int wave = 1; wave <= 8; ++wave) {
        lists.clear();
        for (int i = 0; i < 20; ++i) {
            s.added.clear();
            Raid r;
            r.id = 1;
            r.center = {4, -60, 1};
            r.waves = 7;
            r.omen = 5;
            r.groups = static_cast<std::uint8_t>(wave - 1);
            r.cooldown = 0;
            r.spawn = BlockPos{9, -60, 9};
            raids::attempt(s, r);
            require(r.groups == wave, "the wave comes");
        }
        const auto sharp = wave > 5 ? "sharpness 2 " : "sharpness 1 ", quick = wave > 5 ? "quick_charge 2 " : "quick_charge 1 ";
        require(lists == (wave < 4 ? std::set<std::string>{sharp} : std::set<std::string>{quick, sharp}), std::format("wave {}", wave));
    }
}

CIRCUIT_TEST("an evoker summons three bounded servants before the next attack can form a jaw line") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        GameData data;
        SpellScene s(**BundleRegistry::select_for_replay(version, portal_rules), &data);
        auto& e = s.start(EntityKind::evoker);
        const auto& state = e.mob().equipped();
        require(spells::combat(s, e) && state.casting == 1 && state.conjure == 340, "servants first");
        for (int i = 1; i < 19; ++i) spells::tick(s, e);
        require(s.added.empty(), "no early birth");
        spells::tick(s, e);
        require(s.added.size() == 3, "three vexes at release");
        for (const auto& child : s.added) {
            const auto& v = std::get<VexData>(child.mob().equipped().profile.data);
            require(v.bound == block_of(child.position) && v.owner == PlayerKey{11, 31} && v.life &&
                    *v.life >= 600 && *v.life < 2400 && *v.life % 20 == 0, "origin, owner and lifetime");
        }
        for (int i = 19; i < 100; ++i) spells::tick(s, e);
        require(spells::combat(s, e) && state.casting == 2 && state.primary == 100, "independent clocks");
        for (int i = 0; i < 19; ++i) spells::tick(s, e);
        require(s.added.size() == 19, "complete line on solid ground");
        for (int i = 0; i < 16; ++i) {
            const auto& j = s.added[3 + i];
            require(j.fangs().warmup == i && j.fangs().owner == e.uuid && j.position.y == -60 &&
                    std::abs(j.position.z - (5.5 - (i+1)*1.25)) < 1.e-5, "progressive line");
        }
        const auto close = spells::pattern({}, {0, 0, 2.99});
        require(close.size() == 13 && close[4].delay == 0 && close[5].delay == 3 &&
                std::abs(close[5].yaw - 162.) < 1.e-4 && spells::pattern({}, {3., 0, 0}).size() == 16,
                "two rings inside three blocks");
    }
}

CIRCUIT_TEST("the wool spell is cancellable and records the sheep independently from hostile targets") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const bool abandon : {false, true}) {
        SpellScene s(**BundleRegistry::select_for_replay(version, portal_rules));
        auto& e = s.start(EntityKind::evoker);
        e.mob().activity.target = {};
        auto& lamb = s.sheep = of(EntityKind::sheep);
        lamb.id = {2};
        lamb.uuid = {8, 1};
        lamb.position = {.5, -60., .5};
        lamb.animal().wool_color = 11;
        s.grief = false;
        spells::idle(s, e);
        require(!e.mob().equipped().casting, "griefing disabled");
        s.grief = true;
        spells::idle(s, e);
        require(e.mob().equipped().wool_target == PlayerKey{8, 1} && e.mob().equipped().secondary == 140,
                "hold original sheep");
        for (int i = 0; i < 38; ++i) spells::tick(s, e);
        require(lamb.animal().wool_color == 11, "still blue");
        if (abandon) lamb.uuid = {8, 2};
        spells::tick(s, e);
        require(lamb.animal().wool_color == (abandon ? 11 : 14) && e.mob().equipped().wool_target == PlayerKey{},
                "never retarget a replacement");
    }
}

CIRCUIT_TEST("an illusioner hides, blinds a new target and resumes archery") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        SpellScene s(**BundleRegistry::select_for_replay(version, portal_rules));
        auto& e = s.start(EntityKind::illusioner);
        require(spells::combat(s, e) && e.mob().equipped().casting == 4, "mirror spell");
        for (int i = 0; i < 20; ++i) spells::tick(s, e);
        require(e.animal_effects().size() == 1 && e.animal_effects().front().id == effects::id("invisibility") &&
                e.animal_effects().front().levels.front().duration == 1200, "invisible for one minute");
        require(spells::combat(s, e) && e.mob().equipped().casting == 5, "regional difficulty permits blindness");
        for (int i = 0; i < 180; ++i) spells::tick(s, e);
        const auto& effects = s.inv.avatar->living.effects;
        require(effects.size() == 1 && effects.front().id == circuit::gameplay::effects::id("blindness") &&
                effects.front().levels.front().duration == 400 && !spells::combat(s, e), "one spell per focus");
    }
}

CIRCUIT_TEST("piglin charges, waits, then releases an attributed recoverable arrow record") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        GameData data;
        std::vector<ItemStack> loaded;
        data.charged_projectiles_of = [&](const ComponentPatch&) { return std::optional{loaded}; };
        data.with_charged_projectiles = [&](const ComponentPatch&, std::span<const ItemStack> ammo) {
            loaded.assign(ammo.begin(), ammo.end());
            return std::optional{ComponentPatch{}};
        };
        EquipmentScene s(**BundleRegistry::select_for_replay(game, portal_rules), &data);
        auto& e = s.actor = of(EntityKind::piglin);
        e.uuid = {12, 19};
        e.position = {.5, 65., 6.5};
        auto& a = e.mob().edit_equipped();
        a.profile.gear[0] = {items::crossbow, 1};
        const auto tick = [&] { require(nether::crossbow(s, e, {.5, 65., .5}, 1.8f), "ranged turn"); };
        for (unsigned i = 0; i < 24; ++i) tick();
        require(loaded.empty() && a.charging && a.charge == 24 && s.added.empty(), "charging, no shot");
        tick();
        require(loaded.size() == 1 && !a.charging && a.shot_delay >= 20 && a.shot_delay < 40,
                "the weapon holds ammunition before firing");
        for (auto left = a.shot_delay; left; --left) tick();
        require(s.added.size() == 1 && loaded.empty() && a.profile.gear[0].damage == 1, "one arrow, one wear");
        const auto& arrow = s.added.front();
        const auto& shot = arrow.arrow().shot;
        require(shot && shot->mob && shot->mob_owner() == e.uuid && shot->pickup_disabled &&
                shot->weapon.item == items::crossbow && !shot->critical && arrow.arrow_damage() == 2. &&
                std::abs(arrow.position.y - 66.69) < .000001 && arrow.velocity.z < 0, "attributed bolt");
    }
}

CIRCUIT_TEST("allay sample, delivery, withdrawal and duplication keep separate inventories") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        EquipmentScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        auto& e = s.actor = of(EntityKind::allay);
        e.uuid = {6, 7};
        e.position = {.5, -60., 2.5};
        auto& state = e.mob().edit_equipped();
        auto& p = state.profile;
        auto& a = std::get<AllayData>(p.data);
        s.inv.player = {12, 15};
        auto& hand = s.inv.slots[hotbar_first];
        const auto use = [&](std::uint8_t which) {
            return gifts::exchange(s, {s.inv.player, e.id, which, true}, e, hotbar_first, hand, false);
        };
        hand = {items::stone, 3};
        use(0).value()();
        require(a.liked_player == s.inv.player && p.pickup && hand.count == 2 &&
                p.gear[0] == ItemStack{items::stone, 1} && !use(0), "one sample and one liked player");
        p.inventory = {{items::stone, 19}};
        require(!gifts::gather(s, e.id) && s.added.size() == 1 && s.added[0].item().stack.count == 1 &&
                s.added[0].item_thrower() == e.uuid && s.added[0].item().pickup_delay == 10 &&
                std::abs(s.added[0].velocity.y - .23846228) < .000001 &&
                p.inventory.front().count == 18 && !p.pickup && a.pickup_delay == 59, "delivery at two blocks");
        hand = {};
        require(!use(1), "withdrawal requires the main hand");
        use(0).value()();
        require(a.liked_player == PlayerKey{} && !p.pickup && p.gear[0].empty() && p.inventory.empty() &&
                hand == ItemStack{items::stone, 1} && s.added.back().item().stack.count == 18 &&
                s.added.back().velocity == Vec3{}, "sample returned and cargo released once");
        state.dancing = true;
        a.can_duplicate = true;
        hand = {items::amethyst_shard, 2};
        use(0).value()();
        const auto& twin = s.added.back();
        require(twin.kind == EntityKind::allay && hand.count == 1 && !a.can_duplicate && a.duplication == 6000 &&
                std::get<AllayData>(twin.mob().equipped().profile.data).duplication == 6000 &&
                s.log.back().kind == TraceKind::allay_copy, "both copies wait before duplicating");
    }
}

CIRCUIT_TEST("piglin barter spends one ingot and advances the release-specific sequence at expiry") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        EquipmentScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        auto& e = s.actor = of(EntityKind::piglin);
        e.position = {.5, -60., 2.5};
        e.uuid = {1, 2};
        s.inv.player = {4, 5};
        auto& a = e.mob().edit_equipped();
        auto& p = a.profile;
        auto& hand = s.inv.slots[hotbar_first];
        hand = {items::gold_ingot, 3};
        const auto use = [&] {
            return gifts::exchange(s, {s.inv.player, e.id, 0, true}, e, hotbar_first, hand, false);
        };
        auto& baby = std::get<NetherData>(p.data).baby;
        baby = true;
        require(!use(), "a child cannot trade by hand");
        baby = false;
        use().value()();
        require(p.gear[1].count == 1 && p.drop[1] == 2.f && hand.count == 2 && !use(), "no double acceptance");
        std::optional<Vec3> walk;
        for (int i = 0; i < 119; ++i) require(gifts::pay(s, e.id, walk), "still admiring");
        require(s.added.empty() && a.admire == 1 && s.barter.low() == 0, "ttl zero still holds the ingot");
        (void)gifts::pay(s, e.id, walk);
        const auto expected = s.bundle().protocol == 769 ? items::string : items::dried_ghast;
        require(!a.admire && p.gear[1].empty() && s.added.size() == 1 &&
                s.added[0].item().stack.item == expected && s.added[0].item_thrower() == e.uuid &&
                std::abs(s.added[0].velocity.z + .268328168) < .000001, "release table and throw direction");
    }
}

CIRCUIT_TEST("piglins keep both hands and the barter draw until the dropped stack fits") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool child : {false, true}) {
        EquipmentScene s(**BundleRegistry::select_for_replay(game, portal_rules));
        auto& e = s.actor = of(EntityKind::piglin);
        e.uuid = {1, 2};
        s.inv.player = {4, 5};
        auto& a = e.mob().edit_equipped();
        auto& p = a.profile;
        const ItemStack sword{items::golden_sword, 1}, gold{items::gold_ingot, 1};
        p.pickup = false;
        p.inventory.assign(8, ItemStack{items::stone, 64});
        p.gear[1] = sword;
        auto& hand = s.inv.slots[hotbar_first] = gold;
        s.capacity = 0;
        require(!gifts::exchange(s, {s.inv.player, e.id, 0, true}, e, hotbar_first, hand, false) &&
                hand == gold && p.gear[1] == sword, "the displaced offhand needs a free identity");

        std::get<NetherData>(p.data).baby = child;
        p.gear[0] = sword;
        p.gear[1] = gold;
        a.admire = 1;
        const auto initial = s.barter;
        std::optional<Vec3> walk;
        require(gifts::pay(s, e.id, walk) && a.admire == 1 && p.gear[0] == sword && p.gear[1] == gold &&
                s.added.empty() && s.barter == initial, "no room for a reward or a child's previous weapon");
        s.capacity = 1;
        (void)gifts::pay(s, e.id, walk);
        auto next = initial;
        if (!child) {
            (void)next.next_int(s.bundle().protocol == 769 ? 459 : 469);
            if (s.bundle().protocol == 769) (void)next.next_int(7);
        }
        const auto reward = s.bundle().protocol == 769 ? items::string : items::dried_ghast;
        require(!a.admire && p.gear[1].empty() && p.gear[0] == (child ? gold : sword) &&
                s.added.size() == 1 && s.added.front().item().stack.item == (child ? sword.item : reward) &&
                s.barter == next, "retry once with the original draw");
    }
}

CIRCUIT_TEST("stand target regions, disabled-bit groups and hand quantities remain independent") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    using enum GearSlot;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        EquipmentScene scene(**BundleRegistry::select_for_replay(game, portal_rules));
        auto& actor = scene.actor = of(EntityKind::armor_stand);
        auto& p = actor.mob().edit_equipped().profile;
        auto& form = std::get<StandData>(p.data);
        form.arms = true;
        auto& slot = scene.inv.slots[hotbar_first];
        const auto plan = [&](float y, bool creative = false) {
            return stand::exchange(scene, scene.inv.player, actor, hotbar_first, slot, creative, y);
        };
        const auto apply = [&](float y, bool creative = false) {
            auto use = plan(y, creative);
            require(use.has_value(), "stand action accepted");
            (*use)();
        };
        const auto take = [&](bool small, float y, GearSlot expected) {
            form.small = small;
            slot = {};
            for (unsigned i = 0; i < 6; ++i) p.gear[i] = {items::stone, static_cast<std::uint8_t>(i + 1)};
            apply(y);
            require(p.at(expected).empty() && slot.count == std::to_underlying(expected) + 1, "clicked region");
        };
        take(false, .09f, mainhand);
        take(false, .549f, feet);
        take(false, .551f, legs);
        take(false, .901f, chest);
        take(false, 1.601f, head);
        take(true, .4495f, feet);
        take(true, .4505f, legs);
        take(true, .6f, chest);
        take(true, .9505f, head);
        p.gear = {};
        form.small = false;
        form.disabled = 16;
        slot = {items::iron_helmet, 1};
        apply(1.6f);
        require(slot.empty() && p.at(mainhand).item == items::iron_helmet, "disabled helmet uses hand");
        form.disabled = 16U << 16;
        slot = {items::diamond_helmet, 1};
        require(!plan(.1f) && p.at(head).empty(), "insertion locked");
        form.disabled = 0;
        apply(.1f, true);
        require(p.at(head) == slot, "creative copy into empty slot");
        form.disabled = 16U << 8;
        slot = {};
        require(!plan(1.8f), "removal locked");
        form.disabled = 0;
        slot = {items::stone, 5};
        require(!plan(.001f), "more than one held cannot replace a stack");
        p.gear = {};
        apply(.4f);
        require(p.at(mainhand).count == 1 && slot.count == 4, "one item split");
        form.arms = false;
        slot = {};
        apply(1.4f);
        require(slot.item == items::stone && !plan(.5f), "hidden arms permit retrieval only");
    }
}
CIRCUIT_TEST("armor stand two-strike window is inclusive and a refused break is atomic") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (unsigned delay : {0, 5, 6}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        EquipmentScene scene(bundle);
        scene.actor = of(EntityKind::armor_stand);
        scene.actor.position = {.5, 64., 2.5};
        auto& a = scene.actor.mob().edit_equipped();
        a.profile.at(GearSlot::head) = {items::diamond_helmet, 1};
        PlayerInventory inv;
        inv.player = {1, 2};
        inv.avatar.emplace().game_mode = 0;
        require(stand::attack(scene, scene.actor, inv, 1).has_value() && a.hit_window == 6 &&
                !scene.removed && scene.log.size() == 2 && scene.log[1].kind == TraceKind::stand_struck &&
                scene.log[1].b == 1 && !entity_payload_fault(scene.actor), "wobble on first strike");
        for (unsigned i = 0; i < delay; ++i) equipped::advance(scene, scene.actor);
        if (delay <= 5) {
            scene.capacity = 1;
            require(!stand::attack(scene, scene.actor, inv, 2) && scene.log.size() == 2 &&
                    !scene.removed && scene.added.empty(), "insufficient space emits no partial contact");
            scene.capacity = 2;
        }
        require(stand::attack(scene, scene.actor, inv, 3).has_value(), "second strike");
        if (delay > 5) {
            require(!scene.removed && a.hit_window == 6, "a sixth tick starts another pair");
            inv.avatar->game_mode = 1;
            require(stand::attack(scene, scene.actor, inv, 4).has_value() && scene.removed &&
                    scene.added.empty(), "creative teardown does not drop stored gear");
        } else {
            require(scene.removed && scene.added.size() == 2 && scene.added[0].item().stack.item == items::armor_stand &&
                    scene.added[1].item().stack.item == items::diamond_helmet &&
                    scene.added[0].position.y < 65. && scene.added[1].position.y >= 65.,
                    "stand and helmet use different drop positions");
        }
    }
}

CIRCUIT_TEST("unsafe-dimension conversion preserves tags and age and starts a new life after three hundred ticks") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (const auto kind : {EntityKind::hoglin, EntityKind::piglin, EntityKind::piglin_brute}) {
            EquipmentScene scene(bundle);
            auto& actor = scene.actor = of(kind);
            actor.position = {1.5, 64., 2.5};
            auto& m = actor.mob();
            m.tags = *EntityTags::make({"example"});
            m.health = 4.f;
            m.no_ai = true;
            auto& a = m.edit_equipped();
            auto& n = std::get<NetherData>(a.profile.data);
            n.overworld = 299;
            n.baby = kind == EntityKind::piglin;
            a.profile.age = kind == EntityKind::hoglin ? -113 : 0;
            a.profile.gear[0] = {items::golden_sword, 1};
            if (kind == EntityKind::piglin) a.profile.inventory.push_back({items::stone, 5});
            equipped::advance(scene, actor);
            require(!equipped::convert(scene, actor) && n.overworld == 299 &&
                    (kind != EntityKind::hoglin || a.profile.age == -112), "NoAI pauses exposure but not growth");
            m.no_ai = false;
            require(!equipped::convert(scene, actor) && n.overworld == 300 && scene.added.empty(), "inclusive limit");
            require(equipped::convert(scene, actor) && scene.removed &&
                    scene.added.size() == (kind == EntityKind::piglin ? 2 : 1), "distinct identity, inventory released once");
            const auto& child = scene.added[0];
            require(!entity_payload_fault(child) && child.animal_effects().size() == 1 &&
                    child.animal_effects()[0].levels[0].duration == 200, "new native effect clock");
            if (kind == EntityKind::hoglin)
                require(child.kind == EntityKind::zoglin && child.mob().equipped().profile.young() &&
                        child.mob().health == 40.f && child.mob().tags == m.tags, "young zoglin");
            else
                require(child.kind == EntityKind::zombified_piglin && child.zombie().baby == n.baby &&
                        child.zombie().health == 20.f && child.projectile_tags() == m.tags &&
                        child.zombie().loadout.get().equipment[0] == a.profile.gear[0], "zombified equipment");
            auto restored = of(child.kind);
            static_cast<EntityHeader&>(restored) = static_cast<const EntityHeader&>(child);
            require(restored.restore_fields(child.kind, child.fields()) && restored == child, "converted state round trip");
        }
    }
}

CIRCUIT_TEST("mount initialization, hoglin rolls and allay cargo do not share a loot stream") {
    using namespace circuit::contracts;
    using namespace circuit::gameplay::detail;
    static_assert(creature_pool(EntityKind::horse) == 27 && creature_pool(EntityKind::zoglin) == 34);
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        EquipmentScene scene(bundle);
        auto horse = of(EntityKind::horse);
        prepare_hostile_mob(scene, horse);
        const auto& h = std::get<MountData>(horse.mob().equipped().profile.data);
        require(h.maximum >= 15 && h.maximum <= 30 && h.jump >= .4 && h.jump <= 1. &&
                h.speed >= .1125 && h.speed <= .3375 && horse.mob().health == 53 && !entity_payload_fault(horse),
                "mount attributes are visible before clamping");
        ++horse.tick_count;
        require(entity_payload_fault(horse).has_value(), "initial excess health cannot survive a turn");
        horse.mob().health = static_cast<float>(h.maximum);
        require(!entity_payload_fault(horse), "bounded horse health");
    }
    static_assert(creature_pool(EntityKind::strider) == 35);
    auto strings = RandomSequence::create(10, equipment_hashes[8], {});
    auto walker = of(EntityKind::strider);
    const auto loot = ground_drops(walker, strings, true);
    const auto count = 2 + strings.next_int(4);
    require(loot.named && loot.sequence == strings && loot.count == 1 &&
            loot.stacks[0].item == items::string && loot.stacks[0].count == count &&
            loot.experience >= 1 && loot.experience <= 3, "adult strider string roll");
    walker.mob().edit_equipped().profile.age = -5;
    require(!ground_drops(walker, strings, true).named, "juveniles have no string table");
    auto seq = RandomSequence::create(10, equipment_hashes[4], {});
    auto before = seq;
    auto boar = of(EntityKind::hoglin);
    boar.mob().activity.arrow_fire = 10;
    const auto result = ground_drops(boar, seq, true);
    const auto meat = 2 + seq.next_int(3);
    const auto leather = seq.next_int(2);
    require(result.count == static_cast<unsigned>(1 + leather) && result.sequence == seq &&
            result.stacks[0].item == items::cooked_porkchop && result.stacks[0].count == meat &&
            result.experience == 5, "two rolls, fire selects cooked pork");
    boar.mob().edit_equipped().profile.age = -1;
    auto young = ground_drops(boar, before, true);
    require(!young.named && young.sequence == before && !young.count, "juveniles draw no table items");
    auto helper = of(EntityKind::allay);
    auto& cargo = helper.mob().edit_equipped().profile;
    cargo.gear[0] = {items::stone, 1};
    cargo.inventory.push_back({items::stone, 19});
    const auto returned = equipment_drops(helper, before, true, false, false);
    require(!returned.named && !returned.experience && returned.sequence == before && returned.count == 2 &&
            returned.stacks[0] == cargo.inventory[0] && returned.stacks[1] == cargo.gear[0], "return sample and cargo");
}
CIRCUIT_TEST("changing the active kind initializes the new payload without reading the old tag") {
    using namespace circuit::contracts;
    auto e = of(EntityKind::item);
    for (auto kind : {EntityKind::villager, EntityKind::witch, EntityKind::breeze, EntityKind::cat,
                      EntityKind::ghast, EntityKind::slime, EntityKind::magma_cube, EntityKind::slime}) {
        e.set_kind(kind);
        require(e.matches_kind() && e.mob().valid(kind) && e.mob() == of(kind).mob(), "fresh role");
    }
    for (unsigned id = 59; id <= 66; ++id) {
        const auto kind = static_cast<EntityKind>(id);
        e.set_kind(kind);
        e.seeded = true;
        require(e.matches_kind() && e.mob().valid(kind) && e.mob() == of(kind).mob(), "equipped actor");
        auto& p = e.mob().edit_equipped().profile;
        p.at(GearSlot::mainhand) = {items::stone, 2};
        auto copy = of(kind);
        require(!entity_payload_fault(e) && copy.restore_fields(kind, e.fields()) && copy == e, "typed actor round trip");
        p.at(GearSlot::mainhand).count = 0;
        const auto saved = copy;
        require(entity_payload_fault(e) && !copy.restore_fields(kind, e.fields()) && copy == saved,
                "reject partial gear without mutating the saved role");
        p.at(GearSlot::mainhand) = {};
        p.data = kind == EntityKind::armor_stand ? EquipmentProfile::initial(GroundSpecies::horse).data :
                                                 EquipmentProfile::initial(GroundSpecies::armor_stand).data;
        require(!e.mob().valid(kind), "wrong equipment role");
    }
}

CIRCUIT_TEST("entity descriptors cover all typed payloads and the flat checkpoint projection") {
    require(!entity_descriptor(EntityKind{}) && !entity_descriptor(static_cast<EntityKind>(entity_kind_count)), "invalid ids");
    for (std::uint8_t i = 1; i < entity_kind_count; ++i) {
        const auto k = static_cast<EntityKind>(i);
        const auto& d = *entity_descriptor(k);
        auto e = of(k);
        const auto version = k == EntityKind::item ? 8 : k == EntityKind::arrow ? 3 : k == EntityKind::snowball || k == EntityKind::endermite ? 2 :
                             k == EntityKind::cow ? 15 : k == EntityKind::chicken ? 17 :
                             k == EntityKind::sheep ? 20 : animal_species(k) ? 18 : 1;
        const bool point = k == EntityKind::marker || k == EntityKind::block_display ||
                           k == EntityKind::item_display || k == EntityKind::text_display;
        require(d.kind == k && d.payload_version == version && d.tick &&
                (point ? d.width == 0 && d.height == 0 : d.width > 0 && d.height > 0) &&
                !d.wire_type.empty() && d.wire_type == entity_kind_name(k) && e.matches_kind(), "descriptor");
        Entity copy;
        copy.id = e.id;
        copy.position = e.position;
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
        invalid([](Entity& v) { v.velocity.x = std::numeric_limits<double>::quiet_NaN(); });
        invalid([](Entity& v) { v.piston_push.y = std::numeric_limits<double>::quiet_NaN(); });
        invalid([](Entity& v) { v.fall_distance = -0.5; });
        // What stands still is still pushed and lowered (push_slime_a, lift_kinds_a), on the newest rules.
        const auto moved = [&](auto modify) {
            auto other = e;
            modify(other);
            expect(other, std::nullopt, "an animal that something moved");
            require(e.has_active_kind(circuit::contracts::player_rules) && !other.has_active_kind(circuit::contracts::player_rules) &&
                    other.has_active_kind(circuit::contracts::portal_rules), "older rules do not have it");
        };
        moved([](Entity& v) { v.velocity.z = 0.01; });
        moved([](Entity& v) { v.piston_push.y = -0.125; });
        moved([](Entity& v) { v.fall_distance = 0.5; });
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
    std::optional<circuit::contracts::Generation> chunk_generation(circuit::contracts::ChunkPos) override {
        return circuit::contracts::Generation{1};
    }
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
        require(!entity_payload_fault(animal), "a seat or a piston can stop the body before its next turn clears the contact");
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
