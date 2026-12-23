// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/score_events.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/player.hpp>
#include <cmath>

namespace circuit::gameplay::score_events {
namespace {
using namespace contracts;
using Text = std::string_view;

constexpr Text tracked[]{"health", "food", "air", "armor", "xp", "level"};

ScoreWatch::Values sample(const RuleContext& ctx, const PlayerInventory& inv, unsigned mask) {
    const auto& a = *inv.avatar;
    std::int32_t armor{};
    if (mask & (1u << 3)) {
        const auto attrs = player::attributes(inv, ctx.data());
        armor = static_cast<std::int32_t>(attributes::value(attrs[static_cast<unsigned>(attributes::Attribute::armor)]));
    }
    return {static_cast<std::int32_t>(std::ceil(a.living.health + a.living.absorption)),
            a.food, a.living.air, armor, inv.xp_total, inv.xp_level};
}

unsigned bit(Text criterion) {
    for (unsigned i = 0; i < std::size(tracked); ++i)
        if (criterion == tracked[i]) return 1u << i;
    return 0;
}

void capture(RuleContext& ctx, unsigned bits) {
    auto& watch = ctx.score_watch;
    bits &= ~watch.mask;
    const auto* players = ctx.score_players();
    if (!bits || !players) return;
    for (const auto& [key, inv] : *players) {
        if (!inv.avatar || inv.profile.command_name.empty()) continue;
        const auto values = sample(ctx, inv, bits);
        auto& current = watch.start[key];
        for (unsigned i = 0; i < values.size(); ++i)
            if (bits & (1u << i)) current[i] = values[i];
    }
    watch.mask |= bits;
}

PlayerKey display(Scoreboard& board, ScoreRef key, PlayerKey player) {
    const auto found = board.objectives().find(key.objective);
    if (found == board.objectives().end() || !found->second.settings.automatic) return {};
    return board.bind_display(key, player) ? player : PlayerKey{};
}

void change(RuleContext& ctx, Scoreboard& board, ScoreRef key, PlayerKey player, int amount, bool reset) {
    if (key.holder.empty()) return;
    const auto previous = board.get(key);
    const auto value = reset ? board.set(key, amount) : board.add(key, amount);
    if (!value) return; // A full board must not reject a committed gameplay action.
    const auto profile = display(board, key, player);
    if (previous != value || profile != PlayerKey{})
        ctx.report_score({ScoreKey{key.holder, key.objective}, *value, profile});
}

void increment(RuleContext& ctx, Scoreboard& board, Text holder, PlayerKey player, Text criterion) {
    if (holder.empty()) return;
    for (const auto& [name, def] : board.objectives())
        if (def.settings.criterion == criterion) change(ctx, board, {holder, name}, player, 1, false);
}

bool matches(Text criterion, Text category, Text key) {
    if (!category.starts_with("minecraft:") || !key.starts_with("minecraft:") ||
        criterion.size() != category.size() + key.size() + 1) return false;
    return criterion.starts_with("minecraft.") && criterion[category.size()] == ':' &&
        criterion.substr(10, category.size() - 10) == category.substr(10) &&
        criterion.substr(category.size() + 1).starts_with("minecraft.") &&
        criterion.substr(category.size() + 11) == key.substr(10);
}
} // namespace

void begin(RuleContext& ctx) {
    auto& watch = ctx.score_watch;
    watch.start.clear();
    watch.mask = 0;
    const auto* board = ctx.active_scores();
    if (!board) return;
    unsigned mask{};
    for (const auto& [_, def] : board->objectives()) mask |= bit(def.settings.criterion);
    if (mask) capture(ctx, mask);
}

void finish(RuleContext& ctx) {
    auto& watch = ctx.score_watch;
    if (!watch.mask) return;
    auto* board = ctx.active_scores();
    const auto* players = ctx.score_players();
    if (!board || !players) return;
    for (const auto& [key, inv] : *players) {
        const auto& holder = inv.profile.command_name;
        if (!inv.avatar || holder.empty()) continue;
        const auto values = sample(ctx, inv, watch.mask);
        const auto before = watch.start.find(key);
        if (before != watch.start.end() && before->second == values) continue;
        for (unsigned i = 0; i < values.size(); ++i) {
            if (!(watch.mask & (1u << i)) || (before != watch.start.end() && before->second[i] == values[i])) continue;
            for (const auto& [name, def] : board->objectives())
                if (def.settings.criterion == tracked[i])
                    change(ctx, *board, {holder, name}, key, values[i], true);
        }
    }
    watch.start.clear();
    watch.mask = 0;
}

ScoreProfiles labels(RuleContext& ctx, Scoreboard& board, const ScoreMutation& mutation) {
    using Edit = ScoreMutation;
    const auto label = [&](ScoreRef key) -> PlayerKey {
        const auto def = board.objectives().find(key.objective);
        if (def == board.objectives().end() || !def->second.settings.automatic) return {};
        if (const auto* players = ctx.score_players())
            for (const auto& [id, inv] : *players)
                if (inv.avatar && inv.profile.command_name == key.holder) return display(board, key, id);
        return {};
    };
    const auto ref = [](const ScoreKey& key) { return ScoreRef{key.holder(), key.objective()}; };
    if (const auto* create = std::get_if<Edit::Create>(&mutation.write)) capture(ctx, bit(create->criterion));
    if (const auto* set = std::get_if<Edit::Set>(&mutation.write)) return {label(ref(set->key))};
    if (const auto* add = std::get_if<Edit::Add>(&mutation.write)) return {label(ref(add->key))};
    if (const auto* op = std::get_if<Edit::Operate>(&mutation.write))
        return {label(ref(op->target)), op->op == ScoreOperation::swap ? label(ref(op->source)) : PlayerKey{}};
    if (const auto* control = std::get_if<ScoreControl>(&mutation.write)) {
        using Action = ScoreControl::Action;
        if (control->action >= Action::trigger && control->action <= Action::set)
            return {label({control->holder, control->objective})};
    }
    return {};
}

void statistic(RuleContext& ctx, const PlayerInventory& inv, StatisticKind kind, Text key, std::int32_t amount, bool reset) {
    auto* board = ctx.active_scores();
    const auto& holder = inv.profile.command_name;
    if (!board || board->objectives().empty() || holder.empty()) return;
    const auto categories = statistic_names(ctx.bundle().protocol).kinds;
    if (static_cast<unsigned>(kind) >= categories.size()) return;
    const auto category = categories[static_cast<unsigned>(kind)];
    for (const auto& [id, def] : board->objectives()) {
        const auto& criterion = def.settings.criterion;
        if (kind == StatisticKind::custom && key == "minecraft:deaths" && criterion == "deathCount" && !reset)
            change(ctx, *board, {holder, id}, inv.player, 1, false);
        else if (matches(criterion, category, key))
            change(ctx, *board, {holder, id}, inv.player, amount, reset);
    }
}

void kill(RuleContext& ctx, const PlayerInventory& killer, bool player, Text victim) {
    auto* board = ctx.active_scores();
    const auto& name = killer.profile.command_name;
    if (!board || board->objectives().empty() || name.empty()) return;
    increment(ctx, *board, name, killer.player, "totalKillCount");
    if (player) increment(ctx, *board, name, killer.player, "playerKillCount");
    if (victim.empty() || board->teams().empty()) return;
    if (const auto* team = board->team_for(victim); team && team->color < 16)
        increment(ctx, *board, name, killer.player, std::string("teamkill.").append(team_colors[team->color]));
    if (const auto* team = board->team_for(name); team && team->color < 16)
        increment(ctx, *board, victim, {}, std::string("killedByTeam.").append(team_colors[team->color]));
}
} // namespace circuit::gameplay::score_events
