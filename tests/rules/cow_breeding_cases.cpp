// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/gameplay/cow_breeding.hpp"
#include <circuit/gameplay/level_random.hpp>
#include <array>
#include <cmath>

namespace {
using namespace circuit::gameplay;
using namespace circuit::gameplay::animal;
using circuit::test::require;

Entity cow(std::uint64_t id, double x, bool active) {
    Entity self{EntityKind::cow};
    self.assign_spawn_id({id});
    self.uuid = {4, id};
    self.position = {x, -60, 0.5};
    auto& payload = self.animal();
    payload.timers = {.in_love = 600, .no_ai = !active};
    payload.no_gravity = true;
    if (active) payload.activity.origin = CowOrigin::controlled;
    return self;
}

struct Pair {
    std::array<Entity, 2> adults;
    std::optional<Entity> child, orb;
    std::uint64_t tick_number{}, when{};

    explicit Pair(bool a, bool b) : adults{cow(1, -0.5, a), cow(2, 1.5, b)} {}

    void advance(bool loot, unsigned first_slot = 0) {
        ++tick_number;
        if (child) child->animal().timers = tick(child->animal().timers).value().timers;
        for (std::size_t i = 0; i < adults.size(); ++i) {
            auto& self = adults[i];
            auto& peer = adults[1 - i];
            if (self.animal().timers.no_ai) {
                self.animal().timers = tick(self.animal().timers).value().timers;
                continue;
            }
            std::array<const Entity*, 1> others{&peer};
            const auto plan = plan_cow_turn(self, others, first_slot + i, loot).value();
            if (plan.birth) {
                const auto& result = *plan.birth;
                require(!child && result.partner == peer.id, "at most one birth with the selected parent");
                peer.animal() = result.partner_after;
                child = result.calf;
                orb = result.orb;
                when = tick_number;
            }
            self.animal() = plan.after;
            self.own_random = plan.own_random;
        }
    }
};

CIRCUIT_TEST("controlled cows require a willing peer and at least one active initiator") {
    for (bool a : {false, true}) for (bool b : {false, true}) for (bool loot : {false, true}) {
        Pair p(a, b);
        const auto before = p.adults;
        const auto limit = !a && !b ? 120U : (b ? 58U : 59U);
        for (unsigned i = 0; i < limit; ++i) p.advance(loot);
        if (!a && !b) {
            require(!p.child && !p.orb && p.adults[0].animal().timers.in_love == 480, "NoAI cannot initiate");
            continue;
        }
        const auto initiator = b ? 1U : 0U;
        const auto position = before[initiator].position;
        require(p.when == limit && p.child && p.child->position == position, "ordered initiation at the parent's feet");
        require(p.adults[0].animal().timers.age == (b ? 6000 : 5999) && p.adults[1].animal().timers.age == 5999,
                "cooldown precedes each remaining timer");
        for (const auto& parent : p.adults)
            require(!parent.animal().timers.in_love && parent.animal().activity.target == circuit::entity::Uuid{},
                    "both parents leave courtship");
        auto& child = *p.child;
        require(child.kind == EntityKind::cow && child.animal().timers == Timers{.age = -24000} &&
                !child.animal().no_gravity && !child.animal().has_feeding_data() &&
                child.animal().activity.origin == CowOrigin::born && !child.on_ground && child.velocity == circuit::contracts::Vec3{} &&
                !child.id.value && !child.seeded, "the newborn inherits neither artificial flags nor a parent identity");
        child.assign_spawn_id({7});
        require(child.seeded && valid_cow_activity(child, child.animal()), "a child gets its own stream at insertion");
        const auto untouched = 1U - initiator;
        require(p.adults[untouched].own_random == before[untouched].own_random, "target stream unchanged");
        auto random = LevelRandom::from_state(before[initiator].own_random);
        if (loot) {
            const auto amount = 1 + random.next_int(7);
            require(p.orb && p.orb->kind == EntityKind::experience_orb && p.orb->position == position &&
                    p.orb->orb().experience == amount && amount >= 1 && amount <= 7 && p.orb->orb().orbs == 1 &&
                    !p.orb->orb().age && p.orb->orb().health == 5, "single unsplit XP award at birth");
        } else require(!p.orb, "doMobLoot false");
        require(p.adults[initiator].own_random == random.state(), "only enabled XP consumes a draw");
        p.advance(loot);
        require(p.child->animal().timers.age == -23999, "the calf did not tick on its birth turn");
    }
}

CIRCUIT_TEST("courtship survives a saved copy and logical rekey but resets on a true restart") {
    Pair uninterrupted(true, false);
    for (int i = 0; i < 32; ++i) uninterrupted.advance(false);
    auto restored = uninterrupted;
    auto reopened = uninterrupted;
    restored.adults[1].id = {88};
    reopened.adults.front().animal().activity.restart();
    for (int i = 0; i < 27; ++i) {
        uninterrupted.advance(false);
        restored.advance(false);
        reopened.advance(false);
    }
    require(uninterrupted.when == 59 && restored.when == 59 && !reopened.child, "UUID goal survives a new local ID");
    for (int i = 0; i < 32; ++i) reopened.advance(false);
    require(reopened.when == 91 && reopened.child, "new process needs a new pursuit");
    Pair shifted(true, false);
    for (int i = 0; i < 58; ++i) shifted.advance(false, 1);
    require(shifted.when == 58, "a preceding non-cow changes the opening slot");
}

CIRCUIT_TEST("controlled turns refuse contradictory states and cannot silently replace a missing target") {
    Pair p(true, false);
    p.advance(false);
    const auto& self = p.adults.front();
    const auto& other = p.adults.back();
    require(!plan_cow_turn(other, {}, 1, false), "stationary animals keep their existing timer path");
    const auto alone = plan_cow_turn(self, {}, 0, true).value();
    require(!alone.birth && alone.after.activity.target == circuit::entity::Uuid{}, "an absent partner cancels courtship");
    std::array<const Entity*, 1> peers{&other};
    auto duplicate = other;
    duplicate.uuid = self.uuid;
    std::array<const Entity*, 1> alias{&duplicate};
    const auto invalid = plan_cow_turn(self, alias, 0, false);
    require(!invalid && invalid.error() == CowError::duplicate, "distinct logical IDs cannot conceal a reused UUID");
    auto malformed = self;
    malformed.animal().activity.elapsed = 58;
    require(!plan_cow_turn(malformed, peers, 0, false), "out-of-range duration");
    malformed = self;
    malformed.animal().activity.next = CowDecision::opening;
    require(!plan_cow_turn(malformed, peers, 0, false), "opening cannot have a saved pursuit");
    malformed = self;
    malformed.animal().timers.no_ai = true;
    require(!plan_cow_turn(malformed, peers, 0, false), "NoAI cannot masquerade as controlled");
    malformed = self;
    malformed.velocity.x = 1;
    require(plan_cow_turn(malformed, peers, 0, false).has_value(), "boats, carts and pistons still move a controlled cow");
    require(self.animal().activity.target == other.uuid && self.animal().timers.in_love == 599, "all proposals leave inputs intact");
}

CIRCUIT_TEST("controlled cows commit a single birth with the locked peer anywhere in the herd") {
    auto actor = cow(1, 0, true);
    auto far = cow(2, -6, true);
    auto next = cow(3, 4, false);
    auto mate = cow(4, 2, false);
    auto late = cow(5, -3, true);
    std::array<const Entity*, 4> peers{&far, &next, &mate, &late};
    auto plan = plan_cow_turn(actor, peers, 1, true).value();
    require(!plan.birth && plan.after.activity.target == mate.uuid && plan.after.timers.in_love == 599,
            "nearest mate after two other peers");
    actor.animal() = plan.after;
    actor.animal().activity.elapsed = 56;
    actor.animal().activity.next = CowDecision::evaluate;
    mate.id = {81};
    late.position.x = -1;
    const auto birth = plan_cow_turn(actor, peers, 1, true).value();
    require(birth.birth && birth.birth->orb && birth.birth->partner == mate.id &&
            birth.birth->partner_after.timers.age == 6000 && birth.after.timers.age == 5999,
            "late closer arrival leaves one birth with the rekeyed mate");
    require(actor.animal().timers.in_love == 599 && mate.animal().timers.in_love == 600 &&
            late.animal().timers.in_love == 600 && !late.animal().timers.age,
            "planning changes neither parents nor bypassed peers");
}

CIRCUIT_TEST("controlled cows reject malformed late peers before producing a birth") {
    auto actor = cow(1, 0, true);
    auto mate = cow(2, 1, true);
    auto another = cow(3, 2, false);
    auto last = cow(4, -4, false);
    actor.animal().activity.target = mate.uuid;
    actor.animal().activity.elapsed = 57;
    actor.animal().activity.next = CowDecision::evaluate;
    std::array<const Entity*, 3> peers{&mate, &another, &last};
    auto check = [&](CowError expected) {
        auto answer = plan_cow_turn(actor, peers, 0, true);
        require(!answer && answer.error() == expected, "late invalid candidate rejected");
    };
    last.id = another.id;
    check(CowError::duplicate);
    last.id = {4};
    last.uuid = another.uuid;
    check(CowError::duplicate);
    peers.back() = nullptr;
    check(CowError::invalid);
    require(actor.animal().activity.elapsed == 57 && actor.animal().timers.in_love == 600 &&
            mate.animal().timers.in_love == 600, "failed selection is side-effect free");
}

CIRCUIT_TEST("controlled pairs count down exactly one parent and preserve species-specific egg data") {
    for (auto kind : {EntityKind::chicken, EntityKind::sheep}) for (bool loot : {false, true}) {
        auto source = cow(1, -.5, true);
        auto partner = cow(2, 1.5, false);
        const bool bird = kind == EntityKind::chicken;
        for (auto* e : {&source, &partner}) {
            e->set_kind(kind);
            auto& owner = e->animal();
            owner.no_gravity = true;
            owner.timers.in_love = 541;
            if (bird) owner.timers.egg_lay_time = e == &partner ? 181 : 1;
        }
        partner.animal().timers.no_ai = true;
        source.animal().activity = {partner.uuid, BreedOrigin::controlled, BreedDecision::evaluate, 57};
        const std::array<const Entity*, 1> peers{&partner};
        const auto result = plan_breed_turn(source, peers, 0, loot).value();
        require(result.birth && result.birth->orb.has_value() == loot &&
                result.after.timers.age == 5999 && result.birth->partner_after.timers.age == 6000,
                "one parent turn, optional experience");
        const auto& born = result.birth->calf;
        require(born.kind == kind && born.position == source.position && born.animal().timers.age == -24000 &&
                born.animal().activity.origin == BreedOrigin::born && !born.animal().no_gravity &&
                !born.animal().timers.no_ai, "unmodified child of the same species");
        require(result.laid_egg == bird && born.animal().timers.egg_lay_time.has_value() == bird,
                "only chickens lay eggs");
        if (bird) {
            const auto delay = *result.after.timers.egg_lay_time;
            const auto initial = *born.animal().timers.egg_lay_time;
            require(6000 <= delay && delay < 12000 && 6000 <= initial && initial < 12000 &&
                    result.birth->partner_after.timers.egg_lay_time == 181, "renew the acting parent only");
        }
        const auto after = plan_breed_turn(source, peers, 0, loot).value();
        require(result.own_random == after.own_random && result.after == after.after &&
                born.animal() == after.birth->calf.animal(), "proposal is repeatable without mutation");
        partner = cow(2, 1.5, false);
        require(!plan_breed_turn(source, peers, 0, loot) && !plan_cow_turn(source, peers, 0, loot),
                "no substitute animal with a recycled identity");
    }
}
CIRCUIT_TEST("farm animal variant inheritance keeps the saved stream for identical cows and pigs") {
    using circuit::contracts::AnimalVariant;
    for (auto kind : {EntityKind::cow, EntityKind::pig})
        for (auto left : {AnimalVariant::warm, AnimalVariant::cold, AnimalVariant::temperate})
            for (auto right : {AnimalVariant::warm, AnimalVariant::cold, AnimalVariant::temperate}) {
                auto a = cow(1, -.5, true);
                auto b = cow(2, 1.5, true);
                for (auto* e : {&a, &b}) {
                    e->set_kind(kind);
                    auto& p = e->animal();
                    p.no_gravity = true;
                    p.timers = {0, 541, {}, false};
                    p.activity.origin = BreedOrigin::controlled;
                    p.variant = e == &a ? left : right;
                }
                a.animal().activity = {b.uuid, BreedOrigin::controlled, BreedDecision::evaluate, 57};
                const std::array<const Entity*, 1> peers{&b};
                bool from_left{}, from_right{};
                for (unsigned seed = 0; seed < 32; ++seed) {
                    a.own_random = LevelRandom(seed * 1009).state();
                    const auto plan = plan_breed_turn(a, peers, 0, false);
                    require(plan && plan->birth, "both parents eligible");
                    const auto& child = plan->birth->calf.animal();
                    auto expected = LevelRandom::from_state(a.own_random);
                    if (left != right) (void)expected.next_int(2);
                    require(plan->own_random == expected.state() && (child.variant == left || child.variant == right) &&
                            child.timers.age == -24000 && !child.hatched && !child.timers.egg_lay_time &&
                            plan->after.variant == left && plan->birth->partner_after.variant == right,
                            "only the new child takes an inherited variant");
                    from_left |= child.variant == left;
                    from_right |= child.variant == right;
                }
                require(from_left && from_right, "both parental outcomes reachable");
            }
}

CIRCUIT_TEST("hatched parents pass one variant to their chick without reusing its hatch or lay clock") {
    for (auto first : {ChickenVariant::warm, ChickenVariant::cold, ChickenVariant::temperate})
        for (auto second : {ChickenVariant::warm, ChickenVariant::cold, ChickenVariant::temperate}) {
            auto a = cow(1, -.5, true);
            auto b = cow(2, 1.5, true);
            for (auto* e : {&a, &b}) {
                e->set_kind(EntityKind::chicken);
                auto& p = e->animal();
                p.activity.origin = BreedOrigin::born;
                p.timers = {0, 541, 600, false};
                p.hatched = true;
                p.variant = e == &a ? first : second;
            }
            a.animal().activity = {b.uuid, BreedOrigin::born, BreedDecision::evaluate, 57, 0, -30.f};
            const std::array<const Entity*, 1> peers{&b};
            bool inherited_a = false, inherited_b = false;
            for (unsigned seed = 0; seed < 32; ++seed) {
                a.own_random = LevelRandom(seed).state();
                const auto plan = plan_breed_turn(a, peers, 0, false);
                require(plan && plan->birth, "eligible parents");
                const auto& chick = plan->birth->calf.animal();
                auto expected = LevelRandom::from_state(a.own_random);
                const auto timer = 6000 + expected.next_int(6000);
                if (first != second) (void)expected.next_int(2);
                require(plan->own_random == expected.state() && chick.timers.egg_lay_time == timer &&
                        !chick.hatched && chick.activity.yaw_bits() == 0 && chick.timers.age == -24000 &&
                        (chick.variant == first || chick.variant == second),
                        "a shared variant preserves the original draw count");
                inherited_a |= chick.variant == first;
                inherited_b |= chick.variant == second;
            }
            require(inherited_a && inherited_b, "either parent can supply the variant");
        }
}
} // namespace
