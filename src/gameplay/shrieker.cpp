// SPDX-License-Identifier: AGPL-3.0-only
#include "shrieker.hpp"
#include "warden.hpp"
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::shriek {
namespace {
using namespace contracts;
using vibration::Shrieker;
using vibration::ShriekerRecord;

struct State {
    bool active{}, summons{};
};

State inspect(BlockState s) {
    State state;
    for (const auto& [key, value] : registry::properties(s.registry_state())) {
        if (key == "shrieking") state.active = value == "true";
        if (key == "can_summon") state.summons = value == "true";
    }
    return state;
}

BlockState changed(BlockState s, bool active) {
    auto props = registry::properties(s.registry_state());
    for (auto& [k, v] : props) if (k == "shrieking") v = active ? "true" : "false";
    return BlockState::registered(registry::state_of(*registry::block_of(s.registry_state()), props).value());
}

bool enabled(RuleContext& ctx, const State& shape) {
    return shape.summons && ctx.difficulty() && ctx.game_rule("doWardenSpawning");
}

double squared(Vec3 feet, Vec3 pos) {
    const auto x = feet.x - pos.x, y = feet.y - pos.y, z = feet.z - pos.z;
    return x * x + y * y + z * z;
}

const PlayerInventory* live(RuleContext& ctx, const Presence& who) {
    if (who.spectator) return nullptr;
    const auto* inv = ctx.peek_player(who.player);
    if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->dimension != ctx.dimension() ||
        inv->avatar->game_mode == 3 || inv->avatar->awaiting_credits) return nullptr;
    return inv;
}

// All eligible players inherit the next level of the most warned
// participant. Nobody changes if any member is still cooling down.
std::uint8_t warn(RuleContext& ctx, BlockPos pos, PlayerKey source) {
    if (warden_nearby(ctx, pos)) return 0;
    std::int32_t highest = 0;
    std::vector<PlayerKey> members;
    for (const auto& who : ctx.presences()) {
        if (who.player != source && squared(who.position, {pos.x + .5, pos.y + .5, pos.z + .5}) >= 16 * 16) continue;
        const auto* inv = live(ctx, who);
        if (!inv) continue;
        if (inv->profile.warning_cooldown) return 0;
        highest = std::max(highest, inv->profile.warning_level);
        members.push_back(who.player);
    }
    if (members.empty()) return 0;
    const auto level = std::min(4, highest + 1);
    for (const auto key : members) {
        auto& profile = ctx.player(key).profile;
        profile.warning_level = level;
        profile.warning_cooldown = 200;
        profile.warning_ticks = 0;
    }
    return static_cast<std::uint8_t>(level);
}

void trigger(RuleContext& ctx, BlockPos pos, BlockState block, PlayerKey source) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->shrieker) return;
    auto record = *be->shrieker;
    const auto shape = inspect(block);
    if (shape.active) return;
    const auto presence = ctx.presence_of(source);
    if (!presence || !live(ctx, *presence)) return;
    const bool can_warn = enabled(ctx, shape);
    record.warning = can_warn ? warn(ctx, pos, source) : 0;
    const bool active = !can_warn || record.warning != 0;
    ctx.block_entity(pos)->shrieker = ShriekerRecord(std::move(record));
    if (!active) return;
    const auto state = changed(block, true);
    if (!set_block(ctx, pos, state) || ctx.block(pos) != state) return;
    schedule(ctx, TickList::block, pos, BlockType::other, 90, 0);
    ctx.record(TraceKind::level_event, pos, 3007);
}

void respond(RuleContext& ctx, BlockPos pos, const State& state, std::uint8_t level) {
    if (!level || !enabled(ctx, state)) return;
    if (level != 4 || !try_summon_warden(ctx, pos)) {
        // The positional warning uses independent cosmetic randomness.
        LevelRandom audio(static_cast<std::int64_t>(Rng::derive_seed({ctx.now(), static_cast<std::uint32_t>(pos.x),
            static_cast<std::uint32_t>(pos.y), static_cast<std::uint32_t>(pos.z), level})));
        const BlockPos at{pos.x + audio.next_int(21) - 10, pos.y + audio.next_int(21) - 10,
                          pos.z + audio.next_int(21) - 10};
        ctx.record(TraceKind::shrieker_warning, at, level);
    }
    darkness(ctx, {pos.x + .5, pos.y + .5, pos.z + .5}, 40.);
}
} // namespace

void darkness(RuleContext& ctx, contracts::Vec3 source, double radius) {
    static const auto id = effects::id("darkness").value();
    for (const auto& who : ctx.presences()) {
        if (squared(who.position, source) >= radius * radius) continue;
        const auto* inv = live(ctx, who);
        if (!inv || inv->avatar->game_mode == 1) continue;
        auto& s = ctx.player(who.player).avatar->living;
        const bool added = !living::amplifier(s, id);
        if (!living::give(s, id, effects::Level{0, 260, false, false, false})) continue;
        const auto found = std::ranges::find(s.effects, id, &effects::Effect::id);
        const auto& top = found->levels.front();
        const auto payload = contracts::splash_effect::pack(id, top.amplifier, top.duration, top.ambient,
                                                          top.particles, top.icon, added);
        ctx.record(contracts::TraceKind::player_darkness, contracts::block_of(source), who.player.hi, who.player.lo, payload);
    }
}

void player_turn(PlayerInventory& player) {
    auto& profile = player.profile;
    if (profile.warning_cooldown > 0) --profile.warning_cooldown;
    if (profile.warning_ticks < 12000) ++profile.warning_ticks;
    else {
        profile.warning_ticks = 0;
        if (profile.warning_level > 0) --profile.warning_level;
    }
}

void contact(RuleContext& ctx, contracts::PlayerKey actor, contracts::Vec3 feet) {
    const auto pos = contracts::block_of({feet.x, feet.y - .2, feet.z});
    if (std::abs(feet.y - (pos.y + .5)) > 1.e-5) return;
    const auto block = ctx.block(pos);
    if (vibration::shrieker(block)) trigger(ctx, pos, block, actor);
}

void create(RuleContext& ctx, BlockPos pos) {
    ctx.create_block_entity(pos, BlockType::other);
    ctx.block_entity(pos)->shrieker = vibration::ShriekerRecord(vibration::Shrieker{});
}

void tick(RuleContext& ctx, BlockPos pos, BlockState state) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->shrieker || !be->shrieker->pending) return;
    auto listener = *be->shrieker;
    auto& motion = *listener.pending;
    if (!motion.delay) {
        if (motion.tick >= ctx.now()) return;
        motion.tick = 0;
        motion.delay = static_cast<std::uint8_t>(motion.distance);
        const auto& source = motion.signal.origin;
        ctx.record(TraceKind::vibration_source, pos, double_bits(source.x), double_bits(source.y), double_bits(source.z));
        ctx.record(TraceKind::vibration_travel, pos, state.raw(), motion.delay, 0);
    }
    const auto player = motion.signal.source;
    const auto arrived = motion.delay <= 1;
    if (arrived) listener.pending.reset();
    else --motion.delay;
    ctx.block_entity(pos)->shrieker = vibration::ShriekerRecord(std::move(listener));
    if (arrived) trigger(ctx, pos, state, {player.high, player.low});
}

void expire(RuleContext& ctx, BlockPos pos, BlockState state) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->shrieker) return;
    const auto shape = inspect(state);
    if (!shape.active) return;
    const auto warning = be->shrieker->warning;
    if (set_block(ctx, pos, changed(state, false))) respond(ctx, pos, shape, warning);
}

void removed(RuleContext& ctx, BlockPos pos, BlockState state, bool destroyed) {
    // In 1.21.4 a silent replacement also ends an ongoing shriek. In
    // 1.21.8 only a destructive removal produces an early response.
    if (destroyed != (ctx.bundle().protocol == 772)) return;
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->shrieker) return;
    const auto shape = inspect(state);
    if (shape.active) respond(ctx, pos, shape, be->shrieker->warning);
}
} // namespace circuit::gameplay::detail::shriek
