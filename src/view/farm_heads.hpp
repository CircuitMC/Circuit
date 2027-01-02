// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

// Where a farm animal looks that nothing occupies. Every viewer sees the
// same. The simulation never asks for it, so an animal that nobody sees
// costs nothing. From heads and pitches of creatures/idlers and
// creatures/glances.
namespace circuit::view {

struct FarmHead {
    float yaw{}, pitch{};  // as shown
    contracts::Tick tick{}; // of that
    // The look it is in, and where the body stands below the head.
    float target{}, body{}, rested{};
    std::uint32_t left{}, still{};
    bool at_player{};

    static float apart(float from, float to) noexcept { return std::remainder(to - from, 360.f); }

    // Every second turn one of 50 standing animals within six blocks of a
    // player begins to look at it, for 40 to 79 turns, and one of 50 that does
    // not looks anywhere around for 20 to 39 turns.
    void choose(const gameplay::Entity& e, bool near) {
        if (left) --left;
        if (!near) at_player = false;
        if ((e.last_tick ^ e.id.value) & 1) return;
        std::uint64_t state = (e.id.value * 0x9e3779b97f4a7c15ULL) ^ e.uuid.low ^ (e.last_tick * 0xd1342543de82ef95ULL);
        const auto below = [&](std::uint32_t n) {
            auto z = state += 0x9e3779b97f4a7c15ULL;
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
            z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
            z ^= z >> 31;
            return static_cast<std::uint32_t>(((z >> 32) * n) >> 32);
        };
        if (at_player && left) return;
        if (!below(50) && near) {
            at_player = true;
            left = 40 + below(40);
        } else if (!left && !below(50)) {
            at_player = false;
            left = 20 + below(20);
            target = static_cast<float>(below(3600)) / 10.f;
        }
    }

    // `eyes` are those of the nearest player within six blocks. The head turns
    // by at most ten degrees a turn. The body of a standing animal comes after
    // it when the head has rested for ten turns or is 75 degrees off, and
    // without a look the head goes back to where the body points.
    void turn(const gameplay::Entity& e, double eye_height, const contracts::Vec3* eyes, bool moving) {
        tick = e.last_tick;
        choose(e, eyes);
        const float steering = e.animal().activity.yaw;
        float aim = moving ? steering : body;
        pitch = 0;
        if (left && at_player) {
            constexpr double degrees = 180. / std::numbers::pi;
            const double x = eyes->x - e.position.x, y = eyes->y - e.position.y - eye_height, z = eyes->z - e.position.z;
            if (x != 0 || z != 0) aim = static_cast<float>(std::atan2(z, x) * degrees) - 90.f;
            pitch = static_cast<float>(-std::atan2(y, std::hypot(x, z)) * degrees);
        } else if (left) aim = target;
        yaw += std::clamp(apart(yaw, aim), -10.f, 10.f);
        if (moving) {
            yaw = steering + std::clamp(apart(steering, yaw), -75.f, 75.f);
            body = steering;
            rested = yaw;
            still = 0;
        } else if (std::abs(apart(rested, yaw)) > 15.f) {
            rested = yaw;
            still = 0;
            body = yaw + std::clamp(apart(yaw, body), -75.f, 75.f);
        } else {
            const auto waited = ++still > 10 ? still - 10 : 0;
            const auto reach = 75.f * (1.f - std::min(1.f, static_cast<float>(waited) / 10.f));
            body = yaw + std::clamp(apart(yaw, body), -reach, reach);
        }
    }
};

} // namespace circuit::view
