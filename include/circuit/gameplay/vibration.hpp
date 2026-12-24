// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/entity/uuid.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <string_view>

namespace circuit::gameplay {
class RuleContext;

namespace vibration {
// Both releases use the same vibration tag. Frequency was observed by
// loading each event into a sensor's listener and reading it on arrival.
enum class Event : std::uint8_t {
    flap, resonate_1, step, swim,
    hit_ground, projectile_land, resonate_2, splash,
    instrument_play, item_interact_finish, projectile_shoot, resonate_3,
    elytra_glide, entity_action, resonate_4, unequip,
    entity_dismount, equip, resonate_5,
    entity_interact, entity_mount, resonate_6, shear,
    entity_damage, resonate_7,
    drink, eat, resonate_8,
    block_close, block_deactivate, block_detach, container_close, resonate_9,
    block_activate, block_attach, block_open, container_open, note_block_play, prime_fuse, resonate_10,
    block_change, resonate_11,
    block_destroy, fluid_pickup, resonate_12,
    block_place, fluid_place, resonate_13,
    entity_place, lightning_strike, resonate_14, teleport,
    entity_die, explode, resonate_15,
    count,
    // Only shriekers listen to this event. It cannot feed back into a sensor.
    tendrils = 0xff
};
struct Entry { std::string_view name; std::uint8_t frequency; };
inline constexpr std::array<Entry, static_cast<std::size_t>(Event::count)> events{{
    {"minecraft:flap", 1},
    {"minecraft:resonate_1", 1},
    {"minecraft:step", 1},
    {"minecraft:swim", 1},
    {"minecraft:hit_ground", 2},
    {"minecraft:projectile_land", 2},
    {"minecraft:resonate_2", 2},
    {"minecraft:splash", 2},
    {"minecraft:instrument_play", 3},
    {"minecraft:item_interact_finish", 3},
    {"minecraft:projectile_shoot", 3},
    {"minecraft:resonate_3", 3},
    {"minecraft:elytra_glide", 4},
    {"minecraft:entity_action", 4},
    {"minecraft:resonate_4", 4},
    {"minecraft:unequip", 4},
    {"minecraft:entity_dismount", 5},
    {"minecraft:equip", 5},
    {"minecraft:resonate_5", 5},
    {"minecraft:entity_interact", 6},
    {"minecraft:entity_mount", 6},
    {"minecraft:resonate_6", 6},
    {"minecraft:shear", 6},
    {"minecraft:entity_damage", 7},
    {"minecraft:resonate_7", 7},
    {"minecraft:drink", 8},
    {"minecraft:eat", 8},
    {"minecraft:resonate_8", 8},
    {"minecraft:block_close", 9},
    {"minecraft:block_deactivate", 9},
    {"minecraft:block_detach", 9},
    {"minecraft:container_close", 9},
    {"minecraft:resonate_9", 9},
    {"minecraft:block_activate", 10},
    {"minecraft:block_attach", 10},
    {"minecraft:block_open", 10},
    {"minecraft:container_open", 10},
    {"minecraft:note_block_play", 10},
    {"minecraft:prime_fuse", 10},
    {"minecraft:resonate_10", 10},
    {"minecraft:block_change", 11},
    {"minecraft:resonate_11", 11},
    {"minecraft:block_destroy", 12},
    {"minecraft:fluid_pickup", 12},
    {"minecraft:resonate_12", 12},
    {"minecraft:block_place", 13},
    {"minecraft:fluid_place", 13},
    {"minecraft:resonate_13", 13},
    {"minecraft:entity_place", 14},
    {"minecraft:lightning_strike", 14},
    {"minecraft:resonate_14", 14},
    {"minecraft:teleport", 14},
    {"minecraft:entity_die", 15},
    {"minecraft:explode", 15},
    {"minecraft:resonate_15", 15},
}};
[[nodiscard]] constexpr std::uint8_t frequency(Event event) noexcept {
    return event < Event::count ? events[std::to_underlying(event)].frequency : 0;
}

inline constexpr std::array<Event, 15> resonance{
    Event::resonate_1, Event::resonate_2, Event::resonate_3, Event::resonate_4, Event::resonate_5,
    Event::resonate_6, Event::resonate_7, Event::resonate_8, Event::resonate_9, Event::resonate_10,
    Event::resonate_11, Event::resonate_12, Event::resonate_13, Event::resonate_14, Event::resonate_15};
static_assert([] {
    for (unsigned i = 0; i < resonance.size(); ++i)
        if (frequency(resonance[i]) != i + 1) return false;
    return true;
}());
// Measured sound pitch per frequency. The adjacent amethyst is the
// origin of a fresh signal, with its own range and travel time.
inline constexpr std::array<float, 15> resonance_pitch{.5f, .561231017f, .629960537f, .707106769f, .749153554f,
    .840896428f, .890898705f, 1.f, 1.122462034f, 1.189207077f, 1.414213538f, 1.498307109f,
    1.681792855f, 1.781797409f, 2.f};

enum class Stage : std::uint8_t { inactive, active, cooldown };
struct State {
    Stage stage{};
    std::uint8_t power{};
    contracts::Direction input{contracts::Direction::down};
    bool wet{};
};

State read(BlockState state);

struct Signal {
    Event event{};
    contracts::Vec3 origin{};
    entity::Uuid source{}, projectile_owner{};
    bool operator==(const Signal&) const = default;
};

// Offers in one tick compete for a listener. Once travel begins, no
// replacement can be made. During travel the selection time is zero.
struct Pending {
    Signal signal{};
    float distance{};
    std::uint64_t tick{};
    std::uint8_t delay{};
    bool operator==(const Pending&) const = default;
};

struct Sensor {
    bool calibrated{};
    std::uint8_t last{};
    std::optional<Pending> pending{};
    [[nodiscard]] constexpr unsigned radius() const noexcept { return calibrated ? 16 : 8; }
    [[nodiscard]] bool valid() const noexcept {
        if (last > 15) return false;
        if (!pending) return true;
        const auto& e = *pending;
        const auto& p = e.signal.origin;
        return e.signal.event < Event::count && contracts::within_border(p) && p.y >= -4096 && p.y < 4096 &&
               std::isfinite(e.distance) && !std::signbit(e.distance) && e.distance <= radius() &&
               e.delay <= radius() && (!e.delay || !e.tick);
    }
    bool operator==(const Sensor&) const = default;
};

struct Shrieker {
    std::uint8_t warning{};
    std::optional<Pending> pending{};
    [[nodiscard]] bool valid() const noexcept {
        if (warning > 4) return false;
        if (!pending) return true;
        const auto& e = *pending;
        const auto& p = e.signal.origin;
        return e.signal.event == Event::tendrils && e.signal.source != entity::Uuid{} &&
               e.signal.projectile_owner == entity::Uuid{} && contracts::within_border(p) &&
               p.y >= -4096 && p.y < 4096 && std::isfinite(e.distance) && !std::signbit(e.distance) &&
               e.distance <= 8 && e.delay <= 8 && (!e.delay || !e.tick);
    }
    bool operator==(const Shrieker&) const = default;
};

// Sparse immutable snapshots keep command staging and column copies
// independent without reserving a vibration for every container.
template<class Value>
class ListenerRecord {
public:
    ListenerRecord() = default;
    explicit ListenerRecord(Value value) : value_(std::make_shared<const Value>(std::move(value))) {}
    explicit operator bool() const noexcept { return bool(value_); }
    const Value& operator*() const noexcept { return *value_; }
    const Value* operator->() const noexcept { return value_.get(); }
    bool operator==(const ListenerRecord& other) const noexcept {
        return value_ == other.value_ || (value_ && other.value_ && *value_ == *other.value_);
    }
private:
    std::shared_ptr<const Value> value_;
};

using SensorRecord = ListenerRecord<Sensor>;
using ShriekerRecord = ListenerRecord<Shrieker>;

[[nodiscard]] inline bool shrieker(BlockState state) noexcept {
    const auto id = state.is(BlockType::other) ? registry::block_of(state.registry_state()) : std::nullopt;
    return id && registry::game_name(*id) == "sculk_shrieker";
}
[[nodiscard]] inline bool calibrated(BlockState state) noexcept {
    const auto id = state.is(BlockType::other) ? registry::block_of(state.registry_state()) : std::nullopt;
    return id && registry::game_name(*id) == "calibrated_sculk_sensor";
}
[[nodiscard]] inline bool sensor(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return false;
    const auto id = registry::block_of(state.registry_state());
    if (!id) return false;
    const auto name = registry::game_name(*id);
    return name == "sculk_sensor" || name == "calibrated_sculk_sensor";
}

void offer(RuleContext&, Signal);
} // namespace vibration
} // namespace circuit::gameplay
