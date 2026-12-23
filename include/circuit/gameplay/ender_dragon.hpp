// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/entity/uuid.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>

namespace circuit::gameplay {

// The numeric phase is both a disk value and a tracked entity property.
enum class DragonPhase : std::uint8_t {
    circle, strafe, approach, land, takeoff, breath, scan, roar, charge, dying, hover
};

struct DragonState {
    DragonPhase phase{DragonPhase::hover};
    float health{200.f}, yaw{}, pitch{}, turn{}, last_damage{}, perched_damage{};
    std::uint16_t death_ticks{}, phase_ticks{}, attack_ticks{};
    std::uint8_t hurt_time{}, invulnerable_time{}, breath_count{};
    bool invulnerable{}, no_ai{}, silent{}, stalled{}, clockwise{}, has_waypoint{};
    contracts::PlayerKey target{};
    entity::Uuid healing{};
    // Offspring and explicit summons in 769 do not always carry the
    // natural equipment chances, even with empty hands and armor.
    bool zero_drops{}, persistent{}, left_handed{}, has_follow_bonus{};
    double follow_bonus{};
    std::int32_t hurt_stamp{};
    entity::Uuid last_player{}, last_mob{};
    std::uint8_t player_memory{}, mob_elapsed{};
    contracts::Vec3 waypoint{};
    std::uint8_t node{};
    // The head, neck and tail use older turns at different offsets.
    // Keep the samples on the dragon only. Saving at a turn must not
    // collapse a curved tail into a straight line for the next attack.
    struct Sample {
        float yaw{};
        double height{};
        bool operator==(const Sample&) const = default;
    };
    std::array<Sample, 32> trail{};
    std::uint8_t cursor{}, samples{};

    [[nodiscard]] bool perched() const noexcept {
        return phase == DragonPhase::scan || phase == DragonPhase::roar || phase == DragonPhase::breath;
    }
    void remember(double height) {
        if (samples) cursor = (cursor + 1) % trail.size();
        trail[cursor] = {yaw, height};
        if (samples < trail.size()) ++samples;
    }
    [[nodiscard]] Sample past(unsigned offset, double y) const {
        if (!samples) return {yaw, y};
        return trail[(cursor + trail.size() - std::min<unsigned>(offset, samples - 1)) % trail.size()];
    }
    [[nodiscard]] bool valid() const noexcept {
        const auto finite_angle = [](float angle) { return std::isfinite(angle) && std::abs(angle) <= 360.f; };
        if (phase > DragonPhase::hover || !finite_angle(yaw) || !finite_angle(pitch) || !finite_angle(turn) ||
            !(health >= 0 && health <= 200) || !(last_damage >= 0 && std::isfinite(last_damage)) ||
            !(perched_damage >= 0 && perched_damage <= 200) || death_ticks >= 200 || (health > 0 && death_ticks) ||
            hurt_time > 10 || invulnerable_time > 20 || breath_count > 4 || node >= 24 ||
            !contracts::finite(waypoint) || std::abs(waypoint.x) > 30001000 || std::abs(waypoint.z) > 30001000 ||
            std::abs(waypoint.y) > 150000 || (!has_waypoint && waypoint != contracts::Vec3{}) ||
            samples > trail.size() || cursor >= trail.size() ||
            (samples < trail.size() && cursor != (samples ? samples - 1 : 0))) return false;
        if (!std::isfinite(follow_bonus) || std::abs(follow_bonus) > 64. ||
            (!has_follow_bonus && follow_bonus != 0.) || player_memory > 100 || mob_elapsed > 100 ||
            (last_mob == entity::Uuid{} && mob_elapsed) ||
            (last_player == entity::Uuid{}) != !player_memory) return false;
        for (std::size_t i = 0; i < trail.size(); ++i) {
            const auto [angle, y] = trail[i];
            if (!finite_angle(angle) || !std::isfinite(y) || std::abs(y) > 150000 ||
                (i >= samples && trail[i] != Sample{})) return false;
        }
        return true;
    }
    bool operator==(const DragonState&) const = default;

    // This order is shared by the strict digest and native snapshots.
    template<class Self, class Field>
    static bool visit(Self& state, Field field) {
        const auto sequence = [&](auto&... v) { return (field(v) && ...); };
        if (!sequence(state.phase, state.health, state.yaw, state.pitch, state.turn, state.last_damage,
                      state.perched_damage, state.death_ticks, state.phase_ticks, state.attack_ticks,
                      state.hurt_time, state.invulnerable_time, state.breath_count, state.invulnerable,
                      state.no_ai, state.silent, state.stalled, state.clockwise, state.has_waypoint,
                      state.target.hi, state.target.lo, state.healing.high, state.healing.low,
                      state.zero_drops, state.persistent, state.left_handed, state.has_follow_bonus, state.follow_bonus,
                      state.hurt_stamp, state.last_player.high, state.last_player.low, state.last_mob.high, state.last_mob.low,
                      state.player_memory, state.mob_elapsed,
                      state.waypoint.x, state.waypoint.y, state.waypoint.z, state.node, state.cursor, state.samples) ||
            state.samples > state.trail.size()) return false;
        for (unsigned i = 0; i < state.samples; ++i)
            if (!sequence(state.trail[i].yaw, state.trail[i].height)) return false;
        return true;
    }
};

class DragonRecord {
public:
    DragonRecord() = default;
    DragonRecord(DragonRecord&&) noexcept = default;
    DragonRecord& operator=(DragonRecord&&) noexcept = default;
    DragonRecord(const DragonRecord& other) {
        if (other.value_) value_ = std::make_unique<DragonState>(*other.value_);
    }
    DragonRecord& operator=(const DragonRecord& other) {
        if (this != &other) *this = DragonRecord(other);
        return *this;
    }
    [[nodiscard]] const DragonState& read() const noexcept {
        static const DragonState initial;
        return value_ ? *value_ : initial;
    }
    DragonState& edit() {
        if (!value_) value_ = std::make_unique<DragonState>();
        return *value_;
    }
    bool operator==(const DragonRecord& other) const { return read() == other.read(); }
private:
    std::unique_ptr<DragonState> value_;
};
} // namespace circuit::gameplay
