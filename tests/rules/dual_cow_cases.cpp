// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/gameplay/cow_contact.hpp"
#include "../../src/gameplay/cow_navigation.hpp"
#include <array>
#include <cmath>
#include <limits>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay::animal;
using circuit::test::require;

struct Encounter {
    GroundView map{{-64, 384}, [](ChunkPos p) { return p == ChunkPos{4, 4}; },
                   [](BlockPos p) { return p.y == -61 ? GroundCell::solid : GroundCell::open; }};
    // Encounter order deliberately differs from identity order.
    Cow cows[2]{{{2, 3}, {71.5, -60, 72.5}, {.in_love = 600}},
                {{1, 2}, {73.5, -60, 72.5}, {.in_love = 600}}};
    CowMotion motion[2]{{cows[0].position}, {cows[1].position}};
    std::array<std::optional<Courtship>, 2> courtship{};

    void step(int turn, WalkingInput profile) {
        for (const int i : {0, 1}) {
            const int j = 1 - i;
            auto& body = motion[i];
            auto& peer = motion[j];
            auto& cow = cows[i];
            auto& other = cows[j];
            const auto decision = turn == 1 || (turn + i) % 2;
            const auto move = plan_cow_approach(map, cow, std::span(&other, 1), body, courtship[i],
                                                {decision, false}, profile);
            require(move && move->path == PathEnd::reached, "ordered mobile proposal");
            body = move->motion;
            cow.position = body.position;
            if (const auto* birth = std::get_if<Calving>(&move->pairing)) {
                require(i == 1 && turn == 58 && birth->target == other.uuid && birth->position == body.position,
                        "only the second turn completes the pair");
                cow.timers.age = other.timers.age = birth->cooldown;
                cow.timers.in_love = other.timers.in_love = 0;
            } else {
                courtship[i] = std::get<Courtship>(move->pairing);
                const auto contact = mobile_contact({ContactCow{cow, body.velocity, false, body.grounded},
                                                     ContactCow{other, peer.velocity, false, peer.grounded}});
                require(contact.has_value(), "compatible pair");
                body.velocity = contact->at(0);
                peer.velocity = contact->at(1);
            }
            cow.timers = tick(cow.timers).value().timers;
        }
    }
};

bool near(double a, double b) { return std::abs(a - b) < 1e-9; }

CIRCUIT_TEST("two walking cows exchange momentum before the second turn on their approach") {
    for (auto profile : {WalkingInput::damped, WalkingInput::direct}) {
        Encounter pair;
        const bool direct = profile == WalkingInput::direct;
        const auto& left = pair.motion[0];
        const auto& right = pair.motion[1];
        for (int i = 1; i <= 58; ++i) {
            pair.step(i, profile);
            if (i == 3)
                require(left.position.x > 71.5 && right.position.x == 73.5, "only one first leg");
            if (i == 9)
                require(left.position.x > 72 && right.waypoint.has_value(), "mate now occupies the waypoint");
            if (i == 10)
                require(!right.waypoint && right.velocity.x < 0, "coast without steering into the mate");
            if (i == 11)
                require(near(right.position.x, direct ? 73.04902744882 : 73.01207459344) &&
                        near(left.velocity.x, direct ? -0.02085222035 : -0.02130236527) &&
                        near(right.velocity.x, direct ? 0.01165200181 : 0.03315756795),
                        "first contact can reverse the second displacement within this tick");
        }
        require(near(left.position.x, direct ? 72.10560077528 : 72.05583433823) &&
                near(right.position.x, direct ? 73.07051509333 : 73.11638695496) &&
                pair.cows[0].timers.age == 6000 && pair.cows[1].timers.age == 5999, "observed parent order");
    }
}

CIRCUIT_TEST("a fresh courtship after a real reopen keeps both settled bodies") {
    for (auto profile : {WalkingInput::damped, WalkingInput::direct}) {
        Encounter pair;
        for (int i = 1; i <= 32; ++i) pair.step(i, profile);
        const auto left = pair.motion[0];
        const auto right = pair.motion[1];
        pair.courtship = {};
        for (int i = 1; i <= 58; ++i) pair.step(i, profile);
        require(pair.motion[0] == left && pair.motion[1] == right &&
                pair.cows[0].timers.age == 6000 && pair.cows[1].timers.age == 5999,
                "no old elapsed intervals and no extra motion");
    }
}

CIRCUIT_TEST("one mobile contact rejects invalid bodies and leaves other origins out") {
    Encounter scene;
    const std::array base{ContactCow{scene.cows[0], {}, false, true}, ContactCow{scene.cows[1], {}, false, true}};
    auto reject = [&](auto edit, ContactError expected) {
        auto pair = base;
        edit(pair[1]);
        const auto result = mobile_contact(pair);
        require(!result && result.error() == expected, "reject without a partial impulse");
    };
    reject([](auto& cow) { cow.body.timers.no_ai = true; }, ContactError::unsupported);
    reject([](auto& cow) { cow.body.timers.age = -1; }, ContactError::unsupported);
    reject([](auto& cow) { cow.body.timers.age = 5; }, ContactError::unsupported);
    reject([](auto& cow) { cow.no_gravity = true; }, ContactError::unsupported);
    reject([](auto& cow) { cow.body.position.y -= 1; }, ContactError::unsupported);
    reject([](auto& cow) { cow.body.uuid = {}; }, ContactError::invalid_body);
    reject([&](auto& cow) { cow.body.uuid = base[0].body.uuid; }, ContactError::duplicate_identity);
    reject([](auto& cow) { cow.velocity.x = std::numeric_limits<double>::infinity(); }, ContactError::invalid_body);
    reject([](auto& cow) { cow.body.position.x = 72; cow.velocity.x = 64; }, ContactError::capacity);
}
} // namespace
