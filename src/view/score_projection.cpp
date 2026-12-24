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

void ScoreProjection::set(const contracts::ScoreKey& key, std::int32_t score, const Deliver& deliver, bool silent, contracts::PlayerKey profile) {
    const auto target = ref(key);
    const auto previous = board_.get(target);
    if (previous == score) {
        if (profile == contracts::PlayerKey{}) return;
        const auto& rows = board_.objectives().find(target.objective)->second.settings.rows;
        const auto row = rows.find(target.holder);
        if (row != rows.end() && row->second.profile == profile) return;
    }
    check(board_.set(target, score) == score);
    if (profile != contracts::PlayerKey{}) check(board_.bind_display(target, profile));
    if (!silent && shown(target.objective)) deliver(wire_.score(target, score, &board_));
}

void ScoreProjection::automatic(const gameplay::ScoreNotice& notice, const Deliver& deliver) {
    set(notice.key, notice.value, deliver, false, notice.profile);
}

void ScoreProjection::release(entity::Uuid holder, const Deliver& deliver) {
    const auto name = holder.text();
    const std::string old(board_.membership(name));
    const bool scored = old.empty() || std::ranges::any_of(board_.objectives(), [&](const auto& pair) {
        return pair.second.scores.contains(name);
    });
    check(board_.forget_entity(holder));
    if (!old.empty()) {
        const std::string_view member = name;
        deliver(wire_.members(old, {&member, 1}, false));
    }
    if (!scored) return;
    // Unlike an individual score update, removal of an entire holder
    // reaches every viewer even if its objective has no display slot.
    deliver(wire_.reset(holder.text(), {}));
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
            set(op->target, *result, deliver, false, update.profiles.target);
        }
        if (!same && (swap || !b)) set(op->source, *update.source, deliver, !swap, update.profiles.source);
        return;
    }
    check(result.has_value());
    if (const auto* value = std::get_if<Change::Set>(&change.write)) {
        check(*result == value->value);
        return set(value->key, *result, deliver, false, update.profiles.target);
    }
    if (const auto* delta = std::get_if<Change::Add>(&change.write))
        return set(delta->key, *result, deliver, false, update.profiles.target);

    const auto apply = [&] { check(board_.apply(change) == result); };
    if (const auto* control = std::get_if<contracts::ScoreControl>(&change.write)) {
        using Action = contracts::ScoreControl::Action;
        const auto& id = control->objective;
        const auto control_write = [&] {
            apply();
            if (update.profiles.target != contracts::PlayerKey{})
                check(board_.bind_display({control->holder, id}, update.profiles.target));
        };
        if (!shown(id)) return control_write();
        if (control->holder.empty()) {
            const auto& settings = board_.objectives().at(id).settings;
            const bool notify = control->action != Action::automatic || settings.automatic != bool(control->number);
            apply();
            if (notify) deliver(wire_.objective(board_, id, true));
            return;
        }
        const ScoreRef key{control->holder, id};
        const auto before = board_.get(key);
        const auto old = before ? wire_.score(key, *before, &board_) : protocol::Bytes{};
        control_write();
        auto packet = wire_.score(key, board_.get(key).value(), &board_);
        if (old != packet) deliver(packet);
        return;
    }
    if (const auto* team = std::get_if<contracts::TeamWrite>(&change.write)) {
        using Action = contracts::TeamWrite::Action;
        const auto& key = team->team;
        if (team->action == Action::join || team->action == Action::leave) {
            const std::string_view member = team->member;
            const std::string old(board_.membership(member));
            apply();
            if (!old.empty()) deliver(wire_.members(old, {&member, 1}, false));
            if (team->action == Action::join) deliver(wire_.members(key, {&member, 1}, true));
            return;
        }
        if (team->action == Action::empty) {
            const auto& group = board_.teams().at(key);
            for (std::string_view member : group.members)
                deliver(wire_.members(key, {&member, 1}, false));
            return apply();
        }
        apply();
        if (team->action == Action::remove) return deliver(wire_.remove_team(key));
        if (team->action == Action::create) {
            // New teams acquire their unstyled identifier before the
            // explicit display name, even when the two strings match.
            Scoreboard::Team initial;
            initial.display.text = key;
            deliver(wire_.team(key, initial, false));
        }
        return deliver(wire_.team(key, board_.teams().at(key), true));
    }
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
            if (auto it = scores.find(holder); it != scores.end()) deliver(wire_.score({holder, name}, it->second, &board_));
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
