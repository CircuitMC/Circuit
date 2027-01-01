// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include <cstdint>

namespace circuit::view {
// Whether a way is long enough to be told outside of the regular repeats.
[[nodiscard]] bool tellable(contracts::Vec3 from, contracts::Vec3 to) noexcept;

// What all viewers of one body know of its place. Everybody who sees the
// body has the same base, so each packet is encoded once. Measured with
// tools/probe/topics/seen/cadence.
class Trail {
public:
    struct Pose {
        contracts::Vec3 at;
        float yaw{}, pitch{}, head{};
        bool grounded{};
        contracts::Vec3 speed{}; // told with a full position
        bool riding{}; // the vehicle tells the place, only turns are sent
    };
    // Empty parts are not sent.
    struct Update {
        protocol::Bytes move, head;
        [[nodiscard]] bool empty() const noexcept { return move.empty() && head.empty(); }
    };

    explicit Trail(const Pose& pose) noexcept { restart(pose); }
    void restart(const Pose&) noexcept; // and keep the turn of the interval
    // One tick. Nothing is told between the turns of the interval, except
    // after an event that cannot wait.
    [[nodiscard]] Update advance(const server::Wire&, std::int32_t number, const Pose&, unsigned interval, bool urgent = false);
    // For a body that is not advanced in every tick: the ticks since its birth.
    void grow(std::uint32_t age) noexcept { age_ = age; }
    // What a new viewer is shown, before the update of the same tick.
    [[nodiscard]] const contracts::Vec3& base() const noexcept { return base_; }
    [[nodiscard]] float yaw() const noexcept { return angle(yaw_); }
    [[nodiscard]] float pitch() const noexcept { return angle(pitch_); }
    [[nodiscard]] float head() const noexcept { return angle(head_); }

private:
    static float angle(std::uint8_t packed) noexcept { return static_cast<float>(packed) * 360.f / 256.f; }
    contracts::Vec3 base_;
    std::uint8_t yaw_{}, pitch_{}, head_{};
    bool grounded_{}, rode_{};
    std::uint32_t age_{}, updates_{};
};
} // namespace circuit::view
