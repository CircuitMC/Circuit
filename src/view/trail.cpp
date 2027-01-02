// SPDX-License-Identifier: AGPL-3.0-only
#include "trail.hpp"
#include <circuit/protocol/codec.hpp>
#include <cmath>
#include <string_view>
#include <utility>

namespace circuit::view {
using contracts::Vec3;
namespace {
std::uint8_t packed(float degrees) noexcept {
    return static_cast<std::uint8_t>(static_cast<std::int64_t>(std::floor(static_cast<double>(degrees) * 256. / 360.)));
}
// A body at rest is told to have moved by nothing this often.
constexpr std::uint32_t repeat_after = 60;
// The full position follows this many updates, not ticks: a display with an
// update per tick is corrected after 20 seconds, a pig after a minute.
constexpr std::uint32_t full_after = 400;

double unit(double x) noexcept { return std::floor(x * 4096 + .5); }

protocol::Writer begin(const server::Wire& wire, std::string_view name, std::int32_t number) {
    protocol::Writer w;
    w.varint(wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name)).varint(number);
    return w;
}
} // namespace

bool tellable(contracts::Vec3 from, contracts::Vec3 to) noexcept {
    const auto x = to.x - from.x, y = to.y - from.y, z = to.z - from.z;
    // Both releases keep 0.002762 blocks for themselves and tell 0.002764 (seen/tiny).
    constexpr double shortest = 0.002763;
    return x * x + y * y + z * z >= shortest * shortest;
}

void Trail::restart(const Pose& pose) noexcept {
    base_ = pose.at;
    yaw_ = packed(pose.yaw);
    pitch_ = packed(pose.pitch);
    head_ = packed(pose.head);
    grounded_ = pose.grounded;
    updates_ = 0;
}

Trail::Update Trail::advance(const server::Wire& wire, std::int32_t number, const Pose& pose, unsigned interval, bool urgent) {
    Update update;
    const auto age = age_++;
    if (age % interval && !urgent) return update;
    ++updates_;
    const double dx = unit(pose.at.x) - unit(base_.x), dy = unit(pose.at.y) - unit(base_.y), dz = unit(pose.at.z) - unit(base_.z);
    const auto fits = [](double d) { return d >= INT16_MIN && d <= INT16_MAX; };
    const auto yaw = packed(pose.yaw), pitch = packed(pose.pitch), head = packed(pose.head);
    const bool alighted = std::exchange(rode_, pose.riding) && !pose.riding;
    if (pose.riding) {
        if (yaw != yaw_ || pitch != pitch_)
            update.move = begin(wire, "move_entity_rot", number).angle(pose.yaw).angle(pose.pitch).boolean(pose.grounded).take();
        base_ = pose.at;
        yaw_ = yaw;
        pitch_ = pitch;
    } else if (!fits(dx) || !fits(dy) || !fits(dz) || updates_ > full_after || grounded_ != pose.grounded || alighted) {
        update.move = begin(wire, "entity_position_sync", number)
            .f64(pose.at.x).f64(pose.at.y).f64(pose.at.z).f64(pose.speed.x).f64(pose.speed.y).f64(pose.speed.z)
            .f32(pose.yaw).f32(pose.pitch).boolean(pose.grounded).take();
        updates_ = 0;
        base_ = pose.at;
        yaw_ = yaw;
        pitch_ = pitch;
        grounded_ = pose.grounded;
    } else {
        const bool moved = tellable(base_, pose.at) || age % repeat_after == 0;
        const bool turned = yaw != yaw_ || pitch != pitch_;
        if (moved || turned) {
            auto w = begin(wire, !moved ? "move_entity_rot" : turned ? "move_entity_pos_rot" : "move_entity_pos", number);
            if (moved) w.i16(static_cast<std::int16_t>(dx)).i16(static_cast<std::int16_t>(dy)).i16(static_cast<std::int16_t>(dz));
            if (turned) w.angle(pose.yaw).angle(pose.pitch);
            update.move = w.boolean(pose.grounded).take();
        }
        if (moved) base_ = pose.at;
        if (turned) {
            yaw_ = yaw;
            pitch_ = pitch;
        }
    }
    if (head != head_) {
        update.head = wire.head_rotation(number, pose.head);
        head_ = head;
    }
    return update;
}
} // namespace circuit::view
