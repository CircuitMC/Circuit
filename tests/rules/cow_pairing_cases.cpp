// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/gameplay/cow_pairing.hpp"
#include <array>
#include <limits>

namespace {
using namespace circuit::gameplay::animal;
using circuit::test::require;

Cow adult(std::uint64_t id, double x, bool no_ai = false) {
    return {{1, id}, {x, -60, 1.5}, {.in_love = 600, .no_ai = no_ai}};
}

// Reproduce the decision slots observed in isolated, ordered groups. Their
// assignment is a fixture input, independent of the cows' UUIDs.
bool evaluate(int local_tick, int slot) {
    return local_tick == 1 || (slot + local_tick) % 2 == 1;
}

CIRCUIT_TEST("cow pairing advances cooldown in turn order and leaves the calf unticked") {
    // Java 1.21.4 and 1.21.8, with both parents already in love. A cow
    // with NoAI can be selected by another cow but never starts courtship.
    for (bool first_passive : {true, false}) for (bool second_passive : {true, false}) {
        for (bool loot : {false, true}) {
            std::array cows{adult(11, -0.5, first_passive), adult(9, 1.5, second_passive)};
            std::array<std::optional<Courtship>, 2> pending{};
            std::optional<Timers> calf;
            const auto birth_tick = second_passive ? 59 : 58;
            for (int step = 1; step <= birth_tick + 1; ++step) {
                if (calf) *calf = tick(*calf).value().timers;
                for (int i : {0, 1}) {
                    auto& self = cows[i];
                    const auto& other = cows[1 - i];
                    const auto outcome = pair_cow(self, {&other, 1}, pending[i], {evaluate(step, i), loot}).value();
                    if (const auto* born = std::get_if<Calving>(&outcome)) {
                        require(!calf && step == birth_tick && i == (second_passive ? 0 : 1), "single birth");
                        require(born->initiator == self.uuid && born->target == other.uuid &&
                                born->position == self.position, "initiator determines birth position");
                        require(born->drop_experience == loot, "mob loot controls experience");
                        require(born->calf == Timers{.age = -24000} && born->cooldown == 6000, "initial timers");
                        calf = born->calf;
                        for (auto& cow : cows) {
                            cow.timers.in_love = 0;
                            cow.timers.age = born->cooldown;
                        }
                        pending = {};
                    } else if (const auto* keep = std::get_if<Courtship>(&outcome)) {
                        require(!self.timers.no_ai && keep->target == other.uuid, "active initiator");
                        pending[i] = *keep;
                    } else pending[i].reset();
                    self.timers = tick(self.timers).value().timers;
                }
                if (step == birth_tick && calf) {
                    require(cows[0].timers.age == (second_passive ? 5999 : 6000) &&
                            cows[1].timers.age == 5999, "each remaining parent tick advances cooldown");
                    require(calf->age == -24000, "calf starts ticking on the next step");
                }
            }
            if (first_passive && second_passive)
                require(!calf && cows[0].timers.in_love == 540 && cows[1].timers.in_love == 540, "two passive cows");
            else require(calf && calf->age == -23999 && !cows[0].timers.in_love && !cows[1].timers.in_love,
                         "parents leave love mode and the calf grows");
        }
    }
}

CIRCUIT_TEST("cow pairing accepts delayed activation and fresh decision slots after reload") {
    auto run = [](int delay, int slot, int reset) {
        auto self = adult(1, 3);
        auto partner = adult(2, 5, true);
        partner.timers.in_love = 0;
        std::optional<Courtship> pending;
        for (int step = 1, local = 1; step < 120; ++step, ++local) {
            if (step == reset + 1 && reset > 0) {
                pending.reset();
                local = 1;
                slot = 1 - slot;
            }
            if (step == delay + 1) partner.timers.in_love = 600;
            const auto outcome = pair_cow(self, {&partner, 1}, pending, {evaluate(local, slot), false}).value();
            if (std::holds_alternative<Calving>(outcome)) return step;
            if (const auto* keep = std::get_if<Courtship>(&outcome)) pending = *keep;
            else pending.reset();
            self.timers = tick(self.timers).value().timers;
            partner.timers = tick(partner.timers).value().timers;
        }
        return 0;
    };
    require(run(11, 1, 0) == 70 && run(11, 0, 0) == 71, "first evaluation after delayed activation");
    require(run(0, 1, 32) == 91 && run(0, 0, 32) == 90, "reload clears elapsed time and accepts a new order");
}

CIRCUIT_TEST("cow pairing locks a willing target and replaces a missing or unwilling one") {
    auto cow = adult(1, 0);
    std::array others{adult(9, 2), adult(3, -2)};
    const auto select = [&](std::optional<Courtship> previous, bool evaluate_now = true) {
        return pair_cow(cow, others, previous, {evaluate_now, false}).value();
    };
    require(std::get<Courtship>(select({})).target == others[0].uuid, "equal distance keeps encounter order");
    const Courtship locked{others[0].uuid, 12};
    others[1].position.x = -1;
    require(std::get<Courtship>(select({})).target == others[1].uuid, "nearest willing cow");
    require(std::get<Courtship>(select(locked)) == Courtship{others[0].uuid, 13}, "keep selected cow");
    others[0].timers.in_love = 0;
    require(std::holds_alternative<std::monostate>(select(locked, false)), "abandon unwilling target");
    require(std::get<Courtship>(select(locked)) == Courtship{others[1].uuid}, "restart with no inherited progress");
    others[0] = adult(10, 2);
    require(std::get<Courtship>(select(locked)) == Courtship{others[1].uuid}, "replacement has a new identity");
    cow.timers.in_love = 0;
    require(std::holds_alternative<std::monostate>(select({})), "one-sided love cannot initiate");
    require(std::holds_alternative<Calving>(select(Courtship{others[1].uuid, 57})), "initiator love can expire");
}

CIRCUIT_TEST("cow pairing waits at three blocks and can finish after the target returns") {
    const auto cow = adult(2, 0);
    auto partner = adult(1, 3);
    const auto watch = [&](Courtship state, bool evaluate_now = true) {
        return pair_cow(cow, {&partner, 1}, state, {evaluate_now, false}).value();
    };
    const Courtship ready{partner.uuid, 57};
    require(std::get<Courtship>(watch({partner.uuid, 56})) == ready, "exactly three blocks");
    partner.position.x = 6;
    require(std::get<Courtship>(watch(ready)) == ready, "preserve progress without overflow");
    partner.position.x = 0;
    partner.position.z += 2.99999;
    require(std::get<Courtship>(watch(ready, false)) == ready, "await evaluation");
    require(std::holds_alternative<Calving>(watch(ready)), "inside the radius on the other axis");
}

CIRCUIT_TEST("cow pairing rejects contradictory counters and unsupported encounters") {
    const auto cow = adult(5, 0);
    auto peer = adult(1, 1);
    const auto check = [&](PairingError error, std::optional<Courtship> prior = {}) {
        const auto outcome = pair_cow(cow, {&peer, 1}, prior, {true, true});
        require(!outcome && outcome.error() == error, "invalid input is distinct from a missed pairing");
    };
    check(PairingError::invalid_courtship, Courtship{peer.uuid, 58});
    check(PairingError::invalid_courtship, Courtship{cow.uuid});
    check(PairingError::invalid_courtship, Courtship{});
    for (int age : {-1000, 1000}) {
        peer.timers.age = age;
        check(PairingError::conflicting_counters);
        peer.timers.in_love = 0;
        require(std::holds_alternative<std::monostate>(pair_cow(cow, {&peer, 1}, {}, {true}).value()),
                "growth and cooldown alone are valid");
        peer.timers.in_love = 600;
    }
    peer = adult(7, 1);
    require(!pair_cow(cow, std::array{peer, peer}, {}, {true}), "duplicate candidate");
    require(!pair_cow(cow, std::array{peer, adult(2, 1), adult(3, 1)}, {}, {true}), "too many candidates");
    peer.timers.egg_lay_time = 0;
    check(PairingError::invalid_cow);
    peer = cow;
    check(PairingError::duplicate_identity);
    peer = adult(8, 0);
    peer.position.y += 1;
    check(PairingError::unsupported_group);
    peer.position.y = std::numeric_limits<double>::infinity();
    check(PairingError::invalid_cow);
    peer = adult(10, 0);
    peer.uuid = {};
    check(PairingError::invalid_cow);
}

CIRCUIT_TEST("larger cow groups scan beyond two peers and lock the first nearest eligible identity") {
    auto actor = adult(10, 0);
    std::array herd{adult(6, 6), adult(5, 4), adult(4, 2, true), adult(3, -2), adult(2, 1)};
    herd.back().timers.in_love = 0;
    auto decide = [&](std::optional<Courtship> prior = {}, bool now = true) {
        return pair_herd(actor, herd, prior, {now, false}).value();
    };
    require(std::get<Courtship>(decide()) == Courtship{herd[2].uuid}, "late nearest and ordered tie");
    std::swap(herd[2], herd[3]);
    require(std::get<Courtship>(decide()) == Courtship{herd[2].uuid}, "reversing the tie changes the target");
    const Courtship keep{herd[3].uuid, 56};
    herd.back().timers.in_love = 100;
    require(std::get<Courtship>(decide()) == Courtship{herd.back().uuid}, "last peer can be strictly closest");
    require(std::get<Courtship>(decide(keep, false)) == Courtship{keep.target, 57}, "skip advances only once");
    require(std::get<Calving>(decide(keep)).target == keep.target, "lock eligible peer despite a closer arrival");
    herd[3].timers.in_love = 0;
    require(std::holds_alternative<std::monostate>(decide(keep, false)), "lost target on a skipped turn");
    require(std::get<Courtship>(decide(keep)) == Courtship{herd.back().uuid}, "fresh pursuit after cancellation");
}

CIRCUIT_TEST("cow herd validation reaches every peer even after finding a ready partner") {
    const auto actor = adult(1, 0);
    std::array herd{adult(2, 1), adult(3, 2), adult(4, 3), adult(5, 4)};
    auto check = [&](PairingError expected) {
        const auto answer = pair_herd(actor, herd, Courtship{herd.front().uuid, 57}, {true, true});
        require(!answer && answer.error() == expected, "a late invalid record cannot be ignored");
    };
    herd.back().uuid = herd[1].uuid;
    check(PairingError::duplicate_identity);
    herd.back().uuid = actor.uuid;
    check(PairingError::duplicate_identity);
    herd.back().uuid = {};
    check(PairingError::invalid_cow);
    herd.back() = adult(5, 4);
    herd.back().timers.age = 2;
    check(PairingError::conflicting_counters);
    herd.back().timers.age = 0;
    herd.back().position.y += 1;
    check(PairingError::unsupported_group);
}
} // namespace
