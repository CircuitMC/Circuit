// SPDX-License-Identifier: AGPL-3.0-only
#include "trial_creature.hpp"
#include "internal.hpp"
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <bit>
#include <limits>

namespace circuit::gameplay::detail::trial_rules {
namespace {
using Mode = trial_cell::Phase;
using contracts::trial::Record;
using contracts::trial::max_players;

template<class T>
const T* pick(RuleContext& ctx, const std::vector<contracts::trial::Entry<T>>& rows) {
    if (rows.empty()) return nullptr;
    int total{};
    for (const auto& row : rows) total += static_cast<int>(row.weight);
    auto left = ctx.random_int(total);
    for (const auto& row : rows) {
        left -= static_cast<int>(row.weight);
        if (left < 0) return &row.data;
    }
    throw std::logic_error("invalid trial weights");
}

void select(RuleContext& ctx, Spawner& s, const Config& cfg) {
    if (const auto* spawn = pick(ctx, cfg.potentials)) s.selected = *spawn;
    else if (!s.selected) s.selected.emplace();
}

bool registration(Tick now, BlockPos p) {
    // The scan is staggered by the position's signed packed long.
    const auto offset = (std::uint64_t(p.x) << 38) | ((std::uint64_t(p.z) & 0x3ffffff) << 12) |
                        (std::uint64_t(p.y) & 4095);
    return (std::bit_cast<std::int64_t>(offset) % 20 + static_cast<int>(now % 20)) % 20 == 0;
}

bool convert(RuleContext& ctx, BlockPos p, const Presence& actor) {
    const auto* a = viewer(ctx, actor);
    if (!a) return false;
    if (const auto bad = living::amplifier(a->living, 30)) {
        auto& life = ctx.player(actor.player).avatar->living;
        std::erase_if(life.effects, [](const auto& e) { return e.id == 30; });
        const int periods = *bad + 1;
        living::give(life, 33, {0, periods * 18000});
        ctx.record(TraceKind::trial_omen, p, actor.player.hi, actor.player.lo, static_cast<unsigned>(periods));
    } else if (!living::amplifier(a->living, 33)) return false;
    auto eye = actor.position;
    const auto pose = ctx.player_pose(actor.player);
    eye.y += player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose);
    signal(ctx, contracts::block_of(eye), 3020, 0);
    signal(ctx, p, 3020, 1);
    return true;
}

void detect(RuleContext& ctx, BlockPos p, Spawner& s, const Config*& cfg, bool& ominous) {
    bool changed{};
    const auto size = s.players.size();
    const auto* harder = ominous ? nullptr : resolve(ctx.data(), s.ominous);
    for (const auto& actor : ctx.presences()) {
        if (!nearby_player(ctx, p, actor, s.radius)) continue;
        if (!ominous && harder && convert(ctx, p, actor)) {
            cfg = harder;
            changed = ominous = true;
            remove_pack(ctx, p, s);
            s.spawned = 0;
            s.ends = ctx.now() + 160;
            s.selected.reset();
            select(ctx, s, *cfg);
        }
        if (s.players.size() < max_players && std::ranges::find(s.players, actor.player) == s.players.end())
            s.players.push_back(actor.player);
    }
    if (s.players.size() != size) {
        s.next = std::max(s.next, ctx.now() + 40);
        if (!changed) signal(ctx, p, ominous ? 3019 : 3013, static_cast<unsigned>(s.players.size()));
    }
}

void reset(Spawner& s) {
    s.players.clear();
    s.mobs.clear();
    s.spawned = 0;
    s.next = s.ends = s.next_item = 0;
    s.selected.reset();
    s.items.clear();
    s.reward.clear();
}

void offer_item(RuleContext& ctx, BlockPos p, Spawner& s, const Config& cfg) {
    if (ctx.now() < s.ends || ctx.now() < s.next_item || !ctx.can_spawn_linked(1)) return;
    if (s.items.empty()) {
        // Repeated challenges at one site share a small weighted selection.
        // Draw once from a local preview. Never advance the prize sequence.
        auto table = draw(ctx, p, cfg.hazards);
        if (!table || table->items.empty()) return;
        for (auto& item : table->items) {
            if (item.empty()) continue;
            const auto count = item.count;
            item.count = 1;
            s.items.push_back({std::move(item), count});
        }
        if (!Record(s).valid(ctx.bundle().protocol)) { s.items.clear(); return; }
    }
    const auto* stack = pick(ctx, s.items);
    if (!stack) return;
    std::vector<BlockPos> available;
    if (ctx.random_boolean()) {
        for (const auto& player : ctx.presences()) {
            if (std::ranges::find(s.players, player.player) != s.players.end() &&
                nearby_player(ctx, p, player, s.radius))
                available.push_back(contracts::block_of(player.position));
        }
    } else available = trial_targets(ctx, p, s);
    if (available.empty()) return;
    auto cell = available[static_cast<std::size_t>(ctx.random_int(static_cast<int>(available.size())))];
    const auto height = ctx.random_int(4) + 2;
    for (int step = 0; step < height; ++step) {
        auto higher = cell;
        ++higher.y;
        if (!ctx.world().contains_y(higher.y)) break;
        const auto block = ctx.block(higher);
        if (block == BlockState::unloaded_sentinel() || is_solid(block)) break;
        cell = higher;
    }
    if (!ctx.world().contains_y(cell.y) || !ctx.chunk_generation(contracts::chunk_of(cell))) return;
    Entity item(EntityKind::ominous_item_spawner);
    item.position = {cell.x + .5, cell.y + .5, cell.z + .5};
    item.ominous_item().item = *stack;
    item.ominous_item().after = ctx.random_int(60) + 60;
    item.last_tick = ctx.now();
    const auto pitch = .8f + .4f * ctx.random_float();
    const auto id = ctx.spawn_entity(item);
    record_spawn(ctx, id, item);
    ctx.record(TraceKind::ominous_item_appears, cell, id.value, std::bit_cast<std::uint32_t>(pitch));
    s.next_item = s.ends = ctx.now() + 160;
}

void fight(RuleContext& ctx, BlockPos p, Spawner& s, const Config& cfg, bool ominous, Mode& phase) {
    if (ominous) offer_item(ctx, p, s, cfg);
    const float other = static_cast<float>(std::max(s.players.size(), std::size_t(1)) - 1);
    const auto goal = static_cast<int>(cfg.total + cfg.total_per_player * other);
    const auto limit = static_cast<std::size_t>(cfg.simultaneous + cfg.simultaneous_per_player * other);
    if (s.spawned >= goal) {
        if (s.mobs.empty()) {
            phase = Mode::rewards;
            s.spawned = 0;
            s.next = s.next_item = 0;
            s.ends = ctx.now() + static_cast<Tick>(s.cooldown);
            s.items.clear();
        }
        return;
    }
    if (s.mobs.size() >= limit || ctx.now() < s.next) return;
    if (!release_mob(ctx, p, s, cfg, ominous)) return;
    ++s.spawned;
    s.next = ctx.now() + static_cast<Tick>(cfg.interval);
    select(ctx, s, cfg);
}

void reward(RuleContext& ctx, BlockPos p, Spawner& s, const Config& cfg, Mode& phase) {
    const auto clock = ctx.now() + static_cast<Tick>(s.cooldown);
    if (clock < s.ends) return;
    const auto elapsed = clock - s.ends;
    if (phase == Mode::rewards) {
        if (elapsed >= 40) {
            sound(ctx, p, Sound::cage_open);
            phase = Mode::ejecting;
        }
        return;
    }
    if (elapsed % 30) return;
    if (s.players.empty()) {
        sound(ctx, p, Sound::cage_close);
        s.reward.clear();
        phase = Mode::cooldown;
        return;
    }
    if (s.reward.empty()) {
        if (const auto* table = pick(ctx, cfg.rewards)) s.reward = *table;
    }
    if (!s.reward.empty()) {
        auto selection = draw(ctx, p, s.reward);
        if (!selection || !ctx.can_spawn_linked(static_cast<unsigned>(selection->items.size()))) return;
        selection->commit(ctx);
        for (auto& item : selection->items) emit(ctx, p, std::move(item));
        if (!selection->items.empty()) signal(ctx, p, 3014, 0);
    }
    s.players.erase(s.players.begin());
}
} // namespace

void tick_spawner(RuleContext& ctx, BlockPos p, BlockState state) {
    const auto* be = ctx.peek_block_entity(p);
    if (!be || !be->trial.spawner() || ctx.now() > INT64_MAX - INT32_MAX) return;
    const auto before = be->trial;
    const auto& old = *before.spawner();
    const auto mode = trial_cell::read(state);
    auto phase = mode.phase;
    bool ominous = mode.ominous;
    const auto* config = resolve(ctx.data(), ominous ? old.ominous : old.normal);
    if (!config) return;
    const bool scan = registration(ctx.now(), p);
    if (phase == Mode::inactive && old.selected && old.selected->id.empty() && config->potentials.empty()) return;
    if (phase == Mode::waiting && !scan && old.players.empty() && old.selected) return;
    if (phase == Mode::cooldown && ctx.now() < old.ends) return;

    auto next = old;
    if (phase == Mode::rewards || phase == Mode::ejecting) {
        reward(ctx, p, next, *config, phase);
    } else if (phase == Mode::cooldown) {
        reset(next);
        phase = Mode::waiting;
        ominous = false;
    } else if (phase == Mode::active && (!ctx.difficulty() || !ctx.game_rule("doMobSpawning"))) {
        reset(next);
        phase = Mode::waiting;
    } else {
        if (!next.selected) select(ctx, next, *config);
        if (phase == Mode::inactive) {
            if (!next.selected->id.empty()) phase = Mode::waiting;
        } else {
            if (!next.mobs.empty()) prune(ctx, p, next, *config);
            if (scan && ctx.difficulty() && ctx.game_rule("doMobSpawning")) detect(ctx, p, next, config, ominous);
            if (phase == Mode::waiting) {
                if (!next.players.empty()) phase = Mode::active;
            } else if (phase == Mode::active) fight(ctx, p, next, *config, ominous, phase);
        }
    }
    const bool visible = next.selected != old.selected || next.next != old.next;
    const auto block = phase == mode.phase && ominous == mode.ominous ? state : trial_cell::update(state, phase, ominous);
    if (block != state || next != old) apply(ctx, p, block, Record(std::move(next)), visible);
}
} // namespace circuit::gameplay::detail::trial_rules
