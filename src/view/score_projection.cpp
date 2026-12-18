// SPDX-License-Identifier: AGPL-3.0-only
#include "../server/score_projection.hpp"
#include <algorithm>
#include <stdexcept>

namespace circuit::server {
namespace {
using Change = contracts::ScoreMutation;

void check(bool condition) {
    if (!condition) throw std::logic_error("inconsistent committed scoreboard update");
}

ScoreRef ref(const contracts::ScoreKey& key) { return {key.holder(), key.objective()}; }
} // namespace

ScoreProjection::ScoreProjection(std::int32_t protocol, const Scoreboard::Image& image)
    : wire_(protocol), board_(Scoreboard::restore(image).value()) {}

bool ScoreProjection::shown(std::string_view name) const {
    return !name.empty() && std::ranges::find(board_.slots(), name) != board_.slots().end();
}

void ScoreProjection::set(const contracts::ScoreKey& key, std::int32_t score, const Deliver& deliver, bool silent) {
    const auto target = ref(key);
    const auto previous = board_.get(target);
    if (previous == score) return;
    check(board_.set(target, score) == score);
    if (!silent && shown(target.objective)) deliver(wire_.score(target, score));
}

void ScoreProjection::commit(Update update, const Deliver& deliver) {
    const auto& change = update.command;
    const auto& result = update.result;
    const auto* op = std::get_if<Change::Operate>(&change.write);
    check(update.admission && change.valid() && (op || !update.source));
    if (!result && result.error() != ScoreError::division_by_zero) return;
    if (op) {
        const auto a = board_.get(ref(op->target));
        const auto b = board_.get(ref(op->source));
        check(update.source && (a || a.error() == ScoreError::missing_score) &&
              (b || b.error() == ScoreError::missing_score));
        const bool same = op->target == op->source;
        const bool swap = op->op == ScoreOperation::swap;
        if (!same || !result) check(*update.source == (swap ? a : b).value_or(0));
        if (!result) {
            check((op->op == ScoreOperation::divide || op->op == ScoreOperation::modulo) && !*update.source);
            if (!a) set(op->target, 0, deliver, true);
        } else {
            if (swap) check(*result == b.value_or(0));
            if (same) check(*result == *update.source);
            set(op->target, *result, deliver);
        }
        if (!same && (swap || !b)) set(op->source, *update.source, deliver, !swap);
        return;
    }
    check(result.has_value());
    if (const auto* value = std::get_if<Change::Set>(&change.write)) {
        check(*result == value->value);
        return set(value->key, *result, deliver);
    }
    if (const auto* delta = std::get_if<Change::Add>(&change.write))
        return set(delta->key, *result, deliver);

    const auto apply = [&] { check(board_.apply(change) == result); };
    if (const auto* reset = std::get_if<Change::Reset>(&change.write)) {
        const auto before = board_.size();
        apply();
        if (board_.size() == before) return;
        const auto remains = [&](const auto& entry) { return entry.second.scores.contains(reset->holder); };
        if (!reset->objective || std::ranges::none_of(board_.objectives(), remains))
            deliver(wire_.reset(reset->holder, {}));
        else if (shown(*reset->objective))
            deliver(wire_.reset(reset->holder, *reset->objective));
        return;
    }
    if (const auto* display = std::get_if<Change::Display>(&change.write)) {
        const auto slot = display->slot;
        const auto previous = board_.slots()[slot];
        const bool active = display->objective && shown(*display->objective);
        apply();
        if (!previous.empty()) {
            if (shown(previous)) deliver(wire_.display(slot, display->objective));
            else deliver(wire_.remove(previous));
        }
        if (!display->objective) return;
        const auto& name = *display->objective;
        // When both objectives remain visible the old and new bindings
        // each notify listeners, including the repeated display packet.
        if (active) return deliver(wire_.display(slot, name));
        deliver(wire_.objective(board_, name));
        deliver(wire_.display(slot, name));
        const auto& scores = board_.objectives().at(name).scores;
        for (const auto& holder : board_.holders())
            if (auto it = scores.find(holder); it != scores.end()) deliver(wire_.score({holder, name}, it->second));
        return;
    }
    if (const auto* removed = std::get_if<Change::Remove>(&change.write)) {
        const bool visible = shown(removed->objective);
        apply();
        if (visible) deliver(wire_.remove(removed->objective));
        return;
    }
    apply();
    if (const auto* rename = std::get_if<Change::Rename>(&change.write); rename && shown(rename->objective))
        deliver(wire_.objective(board_, rename->objective, true));
    if (const auto* render = std::get_if<Change::Render>(&change.write); render && shown(render->objective))
        deliver(wire_.objective(board_, render->objective, true));
}
} // namespace circuit::server
