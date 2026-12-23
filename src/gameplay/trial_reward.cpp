// SPDX-License-Identifier: AGPL-3.0-only
#include "trial_rules.hpp"
#include "internal.hpp"
#include <circuit/gameplay/living.hpp>
#include <bit>
#include <stdexcept>

namespace circuit::gameplay::detail::trial_rules {

const Config* resolve(const GameData* game, const Profile& profile) {
    if (const auto* config = std::get_if<Config>(&profile)) return config;
    if (!game) return nullptr;
    const auto i = game->trial_profiles.find(std::get<std::string>(profile));
    return i == game->trial_profiles.end() ? nullptr : &i->second;
}

void Selection::commit(RuleContext& ctx) const {
    if (private_stream) return;
    if (random.named) ctx.random_sequence(table->sequence(), table->sequence_hash()) = *random.named;
    else if (random.level.draws() != ctx.preview_level_random().draws())
        ctx.random_draws([&](LevelRandom& state) { state = random.level; return true; });
}

std::optional<Selection> draw(RuleContext& ctx, BlockPos pos, const std::string& name, const PlayerAvatar* who,
                              std::int64_t private_seed) {
    const auto* data = ctx.data();
    if (!data) return {};
    const auto found = data->reward_tables.find(name);
    if (found == data->reward_tables.end() || !found->second) return {};
    Selection roll;
    roll.table = found->second.get();
    const auto& key = roll.table->sequence();
    if (private_seed) {
        roll.private_stream = true;
        roll.random.level = LevelRandom(private_seed);
    } else if (key.empty()) roll.random.level = ctx.preview_level_random();
    else {
        roll.random.named = ctx.preview_random_sequence(key, roll.table->sequence_hash());
        if (!roll.random.named) return {};
    }
    RewardContext env;
    env.position = pos;
    env.dimension = ctx.dimension();
    env.biome = ctx.biome_at(pos);
    const auto sky = ctx.sky();
    env.raining = sky.raining;
    env.thundering = sky.thundering;
    env.day_time = sky.day_time;
    if (who) {
        env.subject.type = "minecraft:player";
        const auto power = [&](std::string_view name) {
            const auto amp = living::amplifier(who->living, *effects::id(name));
            return amp ? 1 + *amp : 0;
        };
        env.luck = static_cast<float>(power("luck") - power("unluck"));
    }
    auto result = roll.table->roll(*data, roll.random, env);
    if (!result || result->size() > contracts::trial::max_choices) return {};
    roll.items = std::move(*result);
    return roll;
}

void emit(RuleContext& ctx, BlockPos pos, ItemStack stack) {
    Entity item;
    item.position = {pos.x + .5, pos.y + 1.075, pos.z + .5};
    item.last_tick = ctx.now();
    item.item().stack = std::move(stack);
    item.item().pickup_delay = 0;
    // The initial sideways velocity is replaced when the dispenser
    // action directs the item upwards. Keep all draws in world order.
    (void)ctx.random_double();
    (void)ctx.random_double();
    (void)ctx.random_double();
    const auto triangle = [&](double center) {
        const auto a = ctx.random_double();
        const auto b = ctx.random_double();
        return center + .034455 * (a - b);
    };
    item.velocity = {triangle(0), triangle(.2), triangle(0)};
    const auto id = ctx.spawn_entity(item);
    record_spawn(ctx, id, item);
}

void sound(RuleContext& ctx, BlockPos p, Sound action, float pitch) {
    ctx.record(TraceKind::trial_sound, p, std::to_underlying(action), std::bit_cast<std::uint32_t>(pitch));
}
void signal(RuleContext& ctx, BlockPos p, int event, unsigned data) {
    ctx.record(TraceKind::trial_event, p, static_cast<unsigned>(event), data);
}

// A phase change preserves the block entity order. A selected mob,
// public timer or displayed item may also change without a state change.
void apply(RuleContext& ctx, BlockPos p, BlockState state, contracts::trial::Record data, bool notify) {
    const bool changed = ctx.block(p) != state;
    if (changed) set_block(ctx, p, state);
    auto* cell = ctx.block_entity(p);
    if (!cell || !cell->trial || !trial_cell::matches(state, data)) throw std::logic_error("detached trial device");
    cell->trial = std::move(data);
    if (notify && !changed) ctx.record(TraceKind::trial_update, p, state.raw());
}

bool in_range(BlockPos pos, const Presence& who, double range) {
    const auto feet = contracts::block_of(who.position);
    const double x = double(feet.x) - pos.x;
    const double y = double(feet.y) - pos.y;
    const double z = double(feet.z) - pos.z;
    return x*x + y*y + z*z < range*range;
}

const PlayerAvatar* viewer(RuleContext& ctx, const Presence& who) {
    if (who.spectator) return nullptr;
    const auto* inv = ctx.peek_player(who.player);
    if (!inv || !inv->avatar) return nullptr;
    const auto& a = *inv->avatar;
    return a.living.dead || a.living.health <= 0 || a.dimension != ctx.dimension() ||
           a.game_mode == 3 || a.awaiting_credits ? nullptr : &a;
}
} // namespace circuit::gameplay::detail::trial_rules
