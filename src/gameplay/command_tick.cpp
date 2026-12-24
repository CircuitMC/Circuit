// SPDX-License-Identifier: AGPL-3.0-only
#include "command_tick.hpp"
#include <circuit/gameplay/block_result.hpp>
#include "internal.hpp"
#include <circuit/gameplay/rules.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/protocol/nbt_text.hpp>
#include <circuit/auth/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <limits>

namespace circuit::gameplay::command_cell {
namespace {
using contracts::Direction;
using contracts::ErrorCode;
using contracts::TraceKind;
constexpr std::array<std::string_view, 6> directions{"down", "up", "north", "south", "west", "east"};
constexpr std::array<std::string_view, 3> names{"chain_command_block", "repeating_command_block", "command_block"};

struct Orientation {
    Direction facing{Direction::north};
    bool conditional{};
};

Orientation read(BlockState state) {
    Orientation out{};
    for (const auto& [key, value] : registry::properties(state.registry_state())) {
        if (key == "conditional") out.conditional = value == "true";
        if (key != "facing") continue;
        auto found = std::ranges::find(directions, value);
        if (found == directions.end()) throw std::logic_error("command block facing");
        out.facing = static_cast<Direction>(found - directions.begin());
    }
    return out;
}

Record cell(RuleContext& ctx, BlockPos pos) {
    const auto* be = ctx.peek_block_entity(pos);
    return be ? be->program : Record{};
}

bool satisfied(RuleContext& ctx, BlockPos pos, Orientation state) {
    if (!state.conditional) return true;
    const auto previous = cell(ctx, pos.relative(contracts::opposite(state.facing)));
    return previous && previous->success > 0;
}

void enqueue(RuleContext& ctx, BlockPos pos, Memory& next, Orientation state) {
    next.condition = satisfied(ctx, pos, state);
    detail::schedule(ctx, TickList::block, pos, BlockType::other, 1, 0);
}

void save(RuleContext& ctx, BlockPos pos, Memory next) {
    const auto& value = cell(ctx, pos);
    if (value && *value == next) return;
    ctx.block_entity(pos)->program = Record(std::move(next));
}

void initialize(RuleContext& ctx, BlockPos pos, BlockState state, Memory next, const Record& before, bool switched) {
    const auto kind = *mode(state);
    const auto powered = received_power(ctx, pos) != 0;
    const bool rising = !next.powered && powered;
    next.powered = powered;
    if (kind != Mode::sequence && ((next.automatic && (!before || !before->automatic)) ||
        (!next.automatic && rising) || (switched && kind == Mode::automatic && (powered || next.automatic))))
        enqueue(ctx, pos, next, read(state));
    save(ctx, pos, std::move(next));
}

bool same(RuleContext& ctx, BlockPos pos, std::uint64_t order) {
    const auto* be = ctx.peek_block_entity(pos);
    return be && be->program && be->order == order;
}

// Power edges and edits dispatched by the current command have
// already updated the live record. Commit only the outcome on top.
void finish(RuleContext& ctx, BlockPos pos, const Record& before, Memory next) {
    auto live = cell(ctx, pos);
    if (!live) return;
    if (live != before) {
        auto revised = *live;
        revised.success = next.success;
        revised.last = revised.remember ? next.last : -1;
        if (revised.track) revised.output = std::move(next.output);
        save(ctx, pos, std::move(revised));
    } else save(ctx, pos, std::move(next));
}

// Copy before dispatch. A command can remove its own block, replace
// another member of the chain or mutate the level's block entity arena.
bool run(RuleContext& ctx, BlockPos pos, Memory& data, bool root, EntityId vehicle = {}) {
    const auto record = [&] {
        const auto success = static_cast<std::uint32_t>(data.success);
        if (vehicle.value) ctx.record(TraceKind::cart_executed, pos, vehicle.value, success, ctx.command_blocks());
        else ctx.record(TraceKind::block_executed, pos, success, root, ctx.command_blocks());
    };
    if (root && data.command.empty()) {
        data.success = 0;
        return true;
    }
    if (data.last >= 0 && static_cast<contracts::Tick>(data.last) == ctx.now()) return false;
    // This diagnostic is handled by the block itself, even while
    // execution is disabled. It does not stamp the current tick.
    if (std::ranges::equal(data.command, std::string_view("searge"), [](char c, char lower) {
        return (c >= 'A' && c <= 'Z' ? c + 32 : c) == lower;
    })) {
        data.success = 1;
        if (data.track) {
            const std::string_view message = ctx.bundle().protocol == 769 ? R"("#itzlipofutzli")" : "#itzlipofutzli";
            std::vector<std::byte> text{std::byte{8}, std::byte{}, static_cast<std::byte>(message.size())};
            for (unsigned char c : message) text.push_back(std::byte{c});
            data.output = contracts::Blob(std::move(text));
        }
        record();
        return true;
    }
    data.success = 0;
    if (ctx.command_blocks() && !data.command.empty()) {
        auto reply = ctx.run_command_block(pos, data, vehicle);
        data.success = reply.success;
        if (data.track) data.output = std::move(reply.output);
    }
    data.last = data.remember ? static_cast<std::int64_t>(ctx.now()) : -1;
    record();
    return true;
}

void walk(RuleContext& ctx, BlockPos pos, Direction facing) {
    const auto limit = ctx.game_rule("maxCommandChainLength");
    for (std::int32_t i = 0; i < limit; ++i) {
        pos = pos.relative(facing);
        const auto state = ctx.block(pos);
        if (mode(state) != Mode::sequence) return;
        const auto* be = ctx.peek_block_entity(pos);
        if (!be || !be->program) return;
        const auto direction = read(state);
        facing = direction.facing;
        if (!be->program->powered && !be->program->automatic) continue;
        auto order = be->order;
        const auto before = be->program;
        auto next = *before;
        next.condition = satisfied(ctx, pos, direction);
        if (next.condition) {
            if (!run(ctx, pos, next, false)) return;
        } else next.success = 0;
        if (!same(ctx, pos, order)) continue;
        finish(ctx, pos, before, std::move(next));
        detail::container_changed(ctx, pos);
    }
}
} // namespace

bool valid_memory(const Memory& data, std::int32_t version) {
    using Type = protocol::nbt::TagType;
    const auto valid = [&](const contracts::Blob& text) {
        if (text.empty()) return true;
        protocol::Reader in(text.bytes());
        const auto component = protocol::nbt::read_network(in, {.reject_duplicate_keys = true});
        if (!component || in.remaining()) return false;
        if (version == 769)
            return component->type() == Type::string && auth::Json::parse(component->text()).has_value();
        return component->type() == Type::string || component->type() == Type::compound || component->type() == Type::list;
    };
    return (version == 0 || version == 769 || version == 772) && data.valid() && valid(data.name) && valid(data.output);
}

void create(RuleContext& ctx, BlockPos pos, BlockState state) {
    ctx.create_block_entity(pos, BlockType::other);
    Memory next;
    next.automatic = mode(state) == Mode::sequence;
    next.track = ctx.game_rule("sendCommandFeedback") != 0;
    initialize(ctx, pos, state, std::move(next), {}, false);
}

void neighbor(RuleContext& ctx, BlockPos pos, BlockState state) {
    const auto before = cell(ctx, pos);
    if (!before) return;
    const bool powered = received_power(ctx, pos) != 0;
    if (powered == before->powered) return;
    auto next = *before;
    next.powered = powered;
    if (powered && !next.automatic && mode(state) != Mode::sequence)
        enqueue(ctx, pos, next, read(state));
    save(ctx, pos, std::move(next));
}

void tick(RuleContext& ctx, BlockPos pos, BlockState state) {
    const auto kind = mode(state);
    const auto* be = ctx.peek_block_entity(pos);
    if (!kind || *kind == Mode::sequence || !be || !be->program) return;
    const auto order = be->order;
    const auto before = be->program;
    auto next = *before;
    const auto direction = read(state);
    const auto fire = next.condition;
    // Repeating blocks use the latched condition for this pulse and
    // sample their input before executing the command for the next one.
    if (*kind == Mode::automatic) next.condition = satisfied(ctx, pos, direction);
    if (fire) run(ctx, pos, next, true);
    else if (direction.conditional) next.success = 0;
    if (same(ctx, pos, order)) finish(ctx, pos, before, std::move(next));
    if (fire) walk(ctx, pos, direction.facing);
    if (*kind == Mode::automatic && same(ctx, pos, order)) {
        auto current = cell(ctx, pos);
        if (current->powered || current->automatic)
            detail::schedule(ctx, TickList::block, pos, BlockType::other, 1, 0);
    }
    detail::container_changed(ctx, pos);
}

void vehicle(RuleContext& ctx, EntityId id, bool activated) {
    const auto* e = ctx.peek_entity(id);
    if (!e || e->kind != EntityKind::minecart || e->minecart().load.type() != CartType::command) return;
    const auto prior = e->minecart().load;
    auto drive = std::get<contracts::CommandCart>(prior->device);
    if (!drive.wait && !activated) return;
    if (drive.wait) --drive.wait;
    if (!drive.wait && activated) {
        auto copy = *drive.program;
        run(ctx, contracts::block_of(e->position), copy, false, id);
        drive.wait = 4;
        drive.program = Record(std::move(copy));
    }
    // Dispatch may have removed the vehicle or changed its damage.
    const auto* live = ctx.peek_entity(id);
    if (!live || live->kind != EntityKind::minecart || live->minecart().load.type() != CartType::command) return;
    auto next = *live->minecart().load;
    next.device = std::move(drive);
    ctx.entity(id)->minecart().load = CartRecord(std::move(next));
}

std::int32_t strength(RuleContext& ctx, BlockPos pos) {
    const auto data = cell(ctx, pos);
    return data ? std::max(0, data->success) : 0;
}

Plan place(RuleContext& ctx, const contracts::SetBlock& c, BlockState state, bool* changed) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !c.command_placement || !mode(state) ||
        !c.program || !valid_memory(*c.program, ctx.bundle().protocol) || c.spawner)
        return std::unexpected(ErrorCode::invalid_block_state);
    const auto old = ctx.block(c.pos);
    const auto same_type = same_block(old, state);
    const auto prior = same_type ? cell(ctx, c.pos) : Record{};
    if (same_type && ctx.peek_block_entity(c.pos) && !prior) return std::unexpected(ErrorCode::unsupported);
    if (!prior && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
    if (old == state && ctx.bundle().protocol == 769) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, pos = c.pos, state, data = c.program, prior, changed] {
        const bool placed = set_block(ctx, pos, state);
        if (ctx.block(pos) != state) return;
        if (!ctx.peek_block_entity(pos)) ctx.create_block_entity(pos, BlockType::other);
        initialize(ctx, pos, state, *data, prior, false);
        if (changed) *changed = placed || !(cell(ctx, pos) == prior);
        detail::container_changed(ctx, pos);
    };
}

std::optional<contracts::ChangeBlockData> result_change(
    const BlockEntity& box, const contracts::StoreBlock& target, std::int32_t result) {
    using Field = contracts::StoreBlock::Field;
    using Number = contracts::StoreNumber;
    using Change = contracts::ChangeBlockData;
    if (!target.valid() || box.order != target.order) return {};
    double scaled = result * target.scale;
    if (!std::isfinite(scaled)) return {};
    // Integer tags truncate on creation. A floating tag is rounded
    // to its own precision first, then floored when read as an int.
    if (target.type == Number::float_) {
        if (std::abs(scaled) > std::numeric_limits<float>::max()) return {};
        scaled = static_cast<float>(scaled);
    }
    if (target.type == Number::float_ || target.type == Number::double_) scaled = std::floor(scaled);
    const auto narrow = static_cast<std::int32_t>(std::clamp(scaled, double(INT32_MIN), double(INT32_MAX)));
    std::int64_t number = narrow;
    if (target.type == Number::byte_) number = static_cast<std::int8_t>(narrow);
    if (target.type == Number::short_) number = static_cast<std::int16_t>(narrow);
    if (target.type == Number::long_ || (target.field == Field::last_execution && target.type >= Number::float_))
        number = scaled >= 0x1p63 ? INT64_MAX : scaled <= -0x1p63 ? INT64_MIN : static_cast<std::int64_t>(scaled);
    if (target.field == Field::output_signal) {
        const auto output = static_cast<std::int32_t>(number);
        if (box.kind != BlockType::comparator || box.signal == output) return {};
        return Change{target.pos, {}, {}, Change::Output{box.signal, output}};
    }
    if (!box.program) return {};
    auto next = *box.program;
    const auto enabled = static_cast<std::uint8_t>(number) != 0;
    switch (target.field) {
    case Field::success_count: next.success = static_cast<std::int32_t>(number); break;
    case Field::last_execution: next.last = next.remember && number > 0 ? number : -1; break;
    case Field::track_output:
        next.track = enabled;
        if (!enabled) next.output = {};
        break;
    case Field::update_last:
        next.remember = enabled;
        if (!enabled) next.last = -1;
        break;
    case Field::automatic: next.automatic = enabled; break;
    case Field::powered: next.powered = enabled; break;
    case Field::condition: next.condition = enabled; break;
    case Field::output_signal: return {};
    }
    if (*box.program == next) return {};
    return Change{target.pos, box.program, Record(std::move(next))};
}

Plan change(RuleContext& ctx, const contracts::ChangeBlockData& edit) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !edit.valid() ||
        (edit.after && !valid_memory(*edit.after, ctx.bundle().protocol))) return std::unexpected(ErrorCode::invalid_argument);
    if (!ctx.chunk_generation(contracts::chunk_of(edit.pos))) return std::unexpected(ErrorCode::unloaded_chunk);
    const auto state = ctx.block(edit.pos);
    if (edit.output) {
        const auto* be = ctx.peek_block_entity(edit.pos);
        if (!state.is(BlockType::comparator) || !be || be->kind != BlockType::comparator ||
            be->signal != edit.output->before) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, pos = edit.pos, output = *edit.output] {
            ctx.block_entity(pos)->signal = output.after;
            ctx.record(TraceKind::signal_changed, pos, output.before, output.after);
            detail::container_changed(ctx, pos);
        };
    }
    const auto kind = mode(state);
    if (!kind || cell(ctx, edit.pos) != edit.before) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, pos = edit.pos, after = edit.after, automatic = edit.before->automatic, kind = *kind, state] {
        auto next = *after;
        // Loading a tag writes the powered bit itself, without a
        // redstone edge. Turning automatic on is a separate trigger.
        if (kind != Mode::sequence && next.automatic && !automatic && !next.powered)
            enqueue(ctx, pos, next, read(state));
        save(ctx, pos, std::move(next));
        detail::container_changed(ctx, pos);
    };
}

Plan edit(RuleContext& ctx, const contracts::EditCommandBlock& edit) {
    if (!edit.valid() || !protocol::nbt::encodable(edit.command) || !ctx.command_blocks() || ctx.bundle().rules->id != contracts::portal_rules)
        return std::unexpected(ErrorCode::not_usable);
    const auto* inv = ctx.peek_player(edit.player);
    if (!inv || !inv->avatar || !ctx.presence_of(edit.player) ||
        inv->avatar->dimension != ctx.dimension() || inv->avatar->living.dead || inv->avatar->game_mode != 1)
        return std::unexpected(ErrorCode::not_usable);
    if (edit.cart.value) {
        const auto* e = ctx.peek_entity(edit.cart);
        if (!e || e->kind != EntityKind::minecart || e->minecart().load.type() != CartType::command)
            return std::unexpected(ErrorCode::not_usable);
        auto next = *e->minecart().load;
        auto& drive = std::get<contracts::CommandCart>(next.device);
        auto program = *drive.program;
        program.command = edit.command;
        program.success = 0;
        program.track = edit.track;
        if (!program.track) program.output = {};
        drive.program = Record(std::move(program));
        return [&ctx, pos = contracts::block_of(e->position), actor = edit.player, cart = edit.cart,
                load = CartRecord(std::move(next))] {
            ctx.entity(cart)->minecart().load = load;
            ctx.record(TraceKind::cart_edited, pos, cart.value, actor.hi, actor.lo);
        };
    }
    if (!ctx.chunk_generation(contracts::chunk_of(edit.pos))) return std::unexpected(ErrorCode::unloaded_chunk);
    const auto state = ctx.block(edit.pos);
    const auto kind = mode(state);
    const auto before = cell(ctx, edit.pos);
    if (!kind || !before) return std::unexpected(ErrorCode::not_usable);
    // The open interaction is range checked. A later edit is authorized
    // against the current dimension, loaded cell and creative mode.
    const auto index = registry::find_block(ctx.bundle().schema.content_release, names[static_cast<unsigned>(edit.mode)]);
    const std::array<registry::Property, 2> properties{{
        {"conditional", edit.conditional ? "true" : "false"},
        {"facing", std::string(directions[static_cast<unsigned>(read(state).facing)])}
    }};
    const auto raw = index ? registry::state_of(*index, properties) : std::nullopt;
    if (!raw) return std::unexpected(ErrorCode::invalid_block_state);
    if (*kind != edit.mode && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
    auto next = *before;
    next.command = edit.command;
    next.success = 0;
    next.automatic = edit.automatic;
    next.track = edit.track;
    if (!next.track) next.output = {};
    return [&ctx, pos = edit.pos, actor = edit.player, state = BlockState::registered(*raw),
            next = std::move(next), before, switched = *kind != edit.mode] {
        if (state != ctx.block(pos)) set_block(ctx, pos, state);
        if (ctx.block(pos) != state || !cell(ctx, pos)) return;
        initialize(ctx, pos, state, next, before, switched);
        detail::container_changed(ctx, pos);
        ctx.record(TraceKind::command_edited, pos, state.raw(), actor.hi, actor.lo);
    };
}
} // namespace circuit::gameplay::command_cell
