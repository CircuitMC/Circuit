// SPDX-License-Identifier: AGPL-3.0-only
#include "sensor.hpp"
#include <algorithm>
#include <bit>
#include <charconv>
#include <stdexcept>

namespace circuit::gameplay::vibration {
namespace {
using namespace contracts;

State decode(BlockState block) {
    State result;
    for (const auto& [key, value] : registry::properties(block.registry_state())) {
        if (key == "power") std::from_chars(value.data(), value.data() + value.size(), result.power);
        if (key == "waterlogged") result.wet = value == "true";
        if (key == "sculk_sensor_phase")
            result.stage = value == "active" ? Stage::active : value == "cooldown" ? Stage::cooldown : Stage::inactive;
        if (key == "facing") {
            result.input = value == "north" ? Direction::south : value == "south" ? Direction::north :
                           value == "west" ? Direction::east : Direction::west;
        }
    }
    return result;
}

BlockState changed(BlockState block, std::string_view stage, unsigned power) {
    auto props = registry::properties(block.registry_state());
    for (auto& [k, v] : props) {
        if (k == "power") v = std::to_string(power);
        if (k == "sculk_sensor_phase") v = stage;
    }
    const auto type = registry::block_of(block.registry_state()).value();
    return BlockState::registered(registry::state_of(type, props).value());
}

void click(RuleContext& ctx, BlockPos pos, BlockState state, bool active) {
    if (read(state).wet) return;
    // Either click takes its pitch from the level random (sensor_breaks and
    // vine_hosts_more, both official servers).
    const auto pitch = .8f + .2f * ctx.random_float();
    ctx.record(TraceKind::sensor_click, pos, state.raw(), std::bit_cast<std::uint32_t>(pitch), active);
}

void resonate(RuleContext& ctx, BlockPos pos, std::uint8_t note, entity::Uuid source) {
    for (const auto dir : {Direction::down, Direction::up, Direction::north, Direction::south,
                           Direction::west, Direction::east}) {
        const auto at = pos.relative(dir);
        const auto state = ctx.block(at);
        if (!state.is(BlockType::other)) continue;
        const auto id = registry::block_of(state.registry_state());
        if (!id || registry::game_name(*id) != "amethyst_block") continue;
        const auto event = resonance.at(note - 1);
        block(ctx, event, at, {source.high, source.low});
        ctx.record(TraceKind::vibration_resonance, at, note, std::bit_cast<std::uint32_t>(resonance_pitch.at(note - 1)));
    }
}
} // namespace

State read(BlockState s) {
    // Cache the 96 or 384 registry layouts. Redstone queries can sample
    // the same state many times during a single neighbor update.
    struct Table {
        std::uint32_t base{};
        std::vector<State> rows;
        explicit Table(std::string_view name) {
            const auto type = registry::block(registry::find_block(registry::releases().front(), name).value());
            base = type.first_state;
            for (std::uint32_t i = 0; i < type.state_count; ++i)
                rows.push_back(decode(BlockState::registered(base + i)));
        }
    };
    static const Table ordinary{"sculk_sensor"}, tuned{"calibrated_sculk_sensor"};
    const auto& table = calibrated(s) ? tuned : ordinary;
    return table.rows.at(s.registry_state() - table.base);
}

std::uint8_t output(BlockState state, Direction toward) {
    const auto shape = read(state);
    if (calibrated(state) && shape.input == toward) return 0;
    return shape.power;
}

std::uint8_t analog(RuleContext& ctx, BlockPos pos, BlockState state) {
    if (read(state).stage != Stage::active) return 0;
    const auto* be = ctx.peek_block_entity(pos);
    return be && be->sensor ? be->sensor->last : 0;
}

void create(RuleContext& ctx, BlockPos pos, BlockState state) {
    ctx.create_block_entity(pos, BlockType::other);
    ctx.block_entity(pos)->sensor = SensorRecord(Sensor{.calibrated = calibrated(state)});
}

void tick(RuleContext& ctx, BlockPos pos, BlockState state) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->sensor || !be->sensor->pending) return;
    auto record = *be->sensor;
    auto& motion = *record.pending;
    bool starts = false;
    if (!motion.delay) {
        if (motion.tick >= ctx.now()) return;
        motion.tick = 0;
        motion.delay = static_cast<std::uint8_t>(motion.distance);
        const auto& source = motion.signal.origin;
        ctx.record(TraceKind::vibration_source, pos, double_bits(source.x), double_bits(source.y), double_bits(source.z));
        ctx.record(TraceKind::vibration_travel, pos, state.raw(), motion.delay, frequency(motion.signal.event));
        starts = ctx.bundle().rules->id == contracts::portal_rules;
    }
    if (motion.delay > 1) {
        --motion.delay;
        ctx.block_entity(pos)->sensor = SensorRecord(std::move(record));
        // A comparator beside it hears of the wave that sets out, and breaks
        // if nothing bears it (loose_comparators).
        if (starts) detail::container_changed(ctx, pos);
        return;
    }
    const auto signal = motion.signal;
    record.pending.reset();
    if (read(state).stage != Stage::inactive) {
        ctx.block_entity(pos)->sensor = SensorRecord(std::move(record));
        return;
    }
    // Travel uses the source position. Attenuation uses its block.
    const auto from = block_of(signal.origin);
    const auto dx = static_cast<double>(from.x - pos.x);
    const auto dy = static_cast<double>(from.y - pos.y);
    const auto dz = static_cast<double>(from.z - pos.z);
    const auto distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    const auto power = std::max(1, 15 - static_cast<int>(15 * distance / record.radius()));
    const auto on = changed(state, "active", power);
    record.last = frequency(signal.event);
    ctx.block_entity(pos)->sensor = SensorRecord(record);
    if (!set_block(ctx, pos, on) || ctx.block(pos) != on) return;
    detail::schedule(ctx, TickList::block, pos, BlockType::other, record.calibrated ? 10 : 30, 0);
    detail::notify_neighbors(ctx, pos.relative(Direction::down));
    detail::container_changed(ctx, pos);
    resonate(ctx, pos, record.last, signal.source);
    tendrils(ctx, pos, signal);
    click(ctx, pos, on, true);
}

void expire(RuleContext& ctx, BlockPos pos, BlockState state) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->sensor) return;
    const auto stage = read(state).stage;
    if (stage == Stage::active) {
        const auto off = changed(state, "cooldown", 0);
        if (!set_block(ctx, pos, off) || ctx.block(pos) != off) return;
        detail::schedule(ctx, TickList::block, pos, BlockType::other, 10, 0);
        detail::notify_neighbors(ctx, pos.relative(Direction::down));
        detail::container_changed(ctx, pos);
    } else if (stage == Stage::cooldown) {
        const auto idle = changed(state, "inactive", 0);
        if (set_block(ctx, pos, idle) && ctx.block(pos) == idle) click(ctx, pos, idle, false);
    }
}
} // namespace circuit::gameplay::vibration
