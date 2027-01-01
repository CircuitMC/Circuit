// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

// Where a farm animal looks that nothing occupies. Every viewer sees the
// same, as it only depends on the animal, the tick and the players near. The
// simulation never asks for it, so an animal that nobody sees costs nothing.
namespace circuit::view {

// From heads of standing animals (creatures/idlers): a look begins in one of
// about 100 turns, goes anywhere around and lasts 20 to 39 turns.
struct Glance {
    std::uint32_t left{};
    float yaw{};
    bool to_player{};

    static std::optional<Glance> starting(const gameplay::Entity& e, contracts::Tick tick) {
        if ((tick ^ e.id.value) & 1) return {};
        std::uint64_t state = (e.id.value * 0x9e3779b97f4a7c15ULL) ^ e.uuid.low ^ (tick * 0xd1342543de82ef95ULL);
        const auto below = [&](std::uint32_t n) {
            auto z = state += 0x9e3779b97f4a7c15ULL;
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
            z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
            z ^= z >> 31;
            return static_cast<std::uint32_t>(((z >> 32) * n) >> 32);
        };
        if (below(50)) return {};
        const auto turns = 20 + below(20);
        return Glance{turns, static_cast<float>(below(3600)) / 10.f};
    }
};

// The head turns by at most ten degrees a turn. The body of a standing animal
// comes after it when the head has rested for ten turns or is 75 degrees off,
// and without a look the head goes back to where the body points.
struct FarmHead {
    Glance glance{};
    float body{}, rested{};
    std::uint32_t still{};

    static float apart(float from, float to) noexcept { return std::remainder(to - from, 360.f); }
    static float toward(float from, float to, float limit) noexcept { return from + std::clamp(apart(from, to), -limit, limit); }

    // The head at first sight, in the middle of a look that began earlier.
    float meet(const gameplay::Entity& e, float yaw) {
        body = rested = yaw;
        for (std::uint32_t back = 40; back-- > 0;) {
            if (back > e.last_tick) continue;
            if (const auto g = Glance::starting(e, e.last_tick - back)) glance = *g, glance.left = g->left > back ? g->left - back : 0;
        }
        return glance.left ? body = rested = glance.yaw : yaw;
    }
    float turn(const gameplay::Entity& e, float head, float yaw, bool moving) {
        if (const auto g = Glance::starting(e, e.last_tick)) glance = *g;
        const auto target = glance.left ? glance.yaw : moving ? yaw : body;
        if (glance.left) --glance.left;
        head = toward(head, target, 10.f);
        if (moving) {
            head = yaw + std::clamp(apart(yaw, head), -75.f, 75.f);
            body = yaw;
            rested = head;
            still = 0;
        } else if (std::abs(apart(rested, head)) > 15.f) {
            rested = head;
            still = 0;
            body = head + std::clamp(apart(head, body), -75.f, 75.f);
        } else if (++still > 10) {
            const auto reach = 75.f * (1.f - std::min(1.f, static_cast<float>(still - 10) / 10.f));
            body = head + std::clamp(apart(head, body), -reach, reach);
        }
        return head;
    }
};

} // namespace circuit::view
