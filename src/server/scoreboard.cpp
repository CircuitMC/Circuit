// SPDX-License-Identifier: AGPL-3.0-only
#include "scoreboard.hpp"
#include <circuit/protocol/codec.hpp>
#include <algorithm>

namespace circuit::server {
namespace {
using enum ScoreError;
using Text = std::string_view;

ScoreResult calculate(std::int32_t target, ScoreOperation op, std::int32_t source) {
    // The operands are 32-bit scores. Widen even division so INT32_MIN / -1
    // is well defined, then wrap the result modulo 2^32.
    const std::int64_t a = target, b = source;
    switch (op) {
    case ScoreOperation::assign:
    case ScoreOperation::swap: return source;
    case ScoreOperation::add: return static_cast<std::int32_t>(a + b);
    case ScoreOperation::subtract: return static_cast<std::int32_t>(a - b);
    case ScoreOperation::multiply: return static_cast<std::int32_t>(a * b);
    case ScoreOperation::minimum: return std::min(target, source);
    case ScoreOperation::maximum: return std::max(target, source);
    case ScoreOperation::divide:
    case ScoreOperation::modulo: {
        if (!b) return std::unexpected(division_by_zero);
        const auto quotient = a / b - (a % b != 0 && (a < 0) != (b < 0));
        return static_cast<std::int32_t>(op == ScoreOperation::divide ? quotient : a - b * quotient);
    }
    }
    return std::unexpected(syntax);
}

// String.hashCode counts UTF-16 code units. Call only with validated UTF-8.
std::uint32_t holder_hash(Text name) {
    std::uint32_t hash = 0;
    for (std::size_t i = 0; i < name.size();) {
        const auto lead = static_cast<unsigned char>(name[i++]);
        std::uint32_t code = lead;
        if (lead >= 0xc0) {
            int remaining = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
            code &= 0x3fU >> remaining;
            while (remaining-- > 0) code = (code << 6) | (name[i++] & 0x3fU);
        }
        if (code >= 0x10000) {
            code -= 0x10000;
            hash = 31 * hash + 0xd800 + (code >> 10);
            code = 0xdc00 + (code & 0x3ff);
        }
        hash = 31 * hash + code;
    }
    const auto mixed = hash * 0x9e3779b9U;
    return mixed ^ (mixed >> 16);
}

bool valid(ScoreRef ref) {
    return Scoreboard::valid_holder(ref.holder) && Scoreboard::valid_objective(ref.objective);
}
} // namespace

// Both protocol versions present a projection of one global holder order.
// The model below matches observed collisions, removals and capacity changes.
// It is independent of std::map traversal and the standard library's hash.
std::vector<std::string> Scoreboard::holders() const {
    std::vector<std::string> result;
    result.reserve(holder_count_);
    for (auto it = holders_.rbegin(); it != holders_.rend(); ++it)
        if (it->records) result.push_back(it->name);
    return result;
}

std::size_t Scoreboard::find_holder(Text name, std::uint32_t hash) const {
    const auto mask = holders_.size() - 1;
    std::size_t slot = hash & mask;
    while (holders_[slot].records && holders_[slot].name != name) slot = (slot + 1) & mask;
    return slot;
}

void Scoreboard::resize_holders(std::size_t slots) {
    std::vector<Holder> old(slots);
    holders_.swap(old);
    for (auto it = old.rbegin(); it != old.rend(); ++it)
        if (it->records) holders_[find_holder(it->name, it->hash)] = std::move(*it);
}

void Scoreboard::retain(Text name) {
    const auto hash = holder_hash(name);
    auto& holder = holders_[find_holder(name, hash)];
    if (holder.records) {
        ++holder.records;
        return;
    }
    holder = {std::string(name), hash, 1};
    if (++holder_count_ > holders_.size() / 2) resize_holders(holders_.size() * 2);
}

void Scoreboard::release(Text name) {
    auto gap = find_holder(name, holder_hash(name));
    if (--holders_[gap].records) return;
    // Move entries whose probe path crosses the gap. Distances wrap at the
    // end of the table, including when the original gap was the last slot.
    const auto mask = holders_.size() - 1;
    for (auto i = (gap + 1) & mask; holders_[i].records; i = (i + 1) & mask) {
        const auto home = holders_[i].hash & mask;
        if (((gap - home) & mask) < ((i - home) & mask)) {
            holders_[gap] = std::move(holders_[i]);
            gap = i;
        }
    }
    holders_[gap] = {};
    if (--holder_count_ < holders_.size() / 8 && holders_.size() > initial_slots)
        resize_holders(holders_.size() / 2);
}

bool Scoreboard::valid_objective(Text s) {
    constexpr Text chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.+-";
    return !s.empty() && s.size() <= max_name_bytes && s.find_first_not_of(chars) == s.npos;
}

bool Scoreboard::valid_holder(Text s) {
    if (s.empty() || s.size() > max_name_bytes || s.starts_with('@') || s == "*") return false;
    return std::ranges::none_of(s, [](unsigned char ch) { return ch <= 0x20 || ch == 0x7f; }) &&
           protocol::utf16_units(s).has_value();
}

bool Scoreboard::valid_display(Text s) {
    return s.size() <= max_display_bytes && protocol::utf16_units(s).has_value();
}

ScoreResult Scoreboard::create(Text name, std::optional<Text> display) {
    if (!valid_objective(name)) return std::unexpected(invalid_name);
    if (display && !valid_display(*display)) return std::unexpected(invalid_text);
    if (objectives_.contains(name)) return std::unexpected(duplicate_objective);
    if (objectives_.size() >= max_objectives) return std::unexpected(capacity);
    objectives_.emplace(name, Objective{std::string(display.value_or(name))});
    return static_cast<std::int32_t>(objectives_.size());
}

ScoreResult Scoreboard::remove(Text name) {
    const auto it = objectives_.find(name);
    if (it == objectives_.end()) return std::unexpected(unknown_objective);
    for (auto& slot : slots_) if (slot == it->first) slot.clear();
    for (const auto& [holder, _] : it->second.scores) release(holder);
    size_ -= it->second.scores.size();
    objectives_.erase(it);
    return static_cast<std::int32_t>(objectives_.size());
}

ScoreResult Scoreboard::rename(Text name, Text display) {
    if (!valid_display(display)) return std::unexpected(invalid_text);
    const auto it = objectives_.find(name);
    if (it == objectives_.end()) return std::unexpected(unknown_objective);
    it->second.display = display;
    return 0;
}

ScoreResult Scoreboard::render(Text name, bool hearts) {
    const auto it = objectives_.find(name);
    if (it == objectives_.end()) return std::unexpected(unknown_objective);
    it->second.hearts = hearts;
    return 0;
}

ScoreResult Scoreboard::display(std::size_t slot, std::optional<Text> name) {
    if (slot >= slots_.size()) return std::unexpected(invalid_slot);
    if (name && !objectives_.contains(*name)) return std::unexpected(unknown_objective);
    const auto next = name.value_or("");
    if (slots_[slot] == next) return std::unexpected(unchanged_slot);
    slots_[slot] = next;
    return name ? 1 : 0;
}

ScoreResult Scoreboard::get(ScoreRef ref) const {
    if (!valid(ref)) return std::unexpected(invalid_name);
    const auto obj = objectives_.find(ref.objective);
    if (obj == objectives_.end()) return std::unexpected(unknown_objective);
    const auto& values = obj->second.scores;
    const auto it = values.find(ref.holder);
    if (it == values.end()) return std::unexpected(missing_score);
    return it->second;
}

ScoreResult Scoreboard::set(ScoreRef ref, std::int32_t score) {
    if (!valid(ref)) return std::unexpected(invalid_name);
    const auto obj = objectives_.find(ref.objective);
    if (obj == objectives_.end()) return std::unexpected(unknown_objective);
    auto& values = obj->second.scores;
    if (size_ >= max_scores && !values.contains(ref.holder)) return std::unexpected(capacity);
    const auto [it, added] = values.insert_or_assign(std::string(ref.holder), score);
    if (added) {
        retain(it->first);
        ++size_;
    }
    return score;
}

ScoreResult Scoreboard::add(ScoreRef ref, std::int32_t delta) {
    const auto current = get(ref);
    if (!current && current.error() != missing_score) return current;
    return set(ref, static_cast<std::int32_t>(std::int64_t{current.value_or(0)} + delta));
}

ScoreResult Scoreboard::operate(ScoreRef target, ScoreOperation op, ScoreRef source) {
    const auto a = get(target);
    if (!a && a.error() != missing_score) return a;
    const auto b = get(source);
    if (!b && b.error() != missing_score) return b;
    const auto result = calculate(a.value_or(0), op, b.value_or(0));
    if (!result && result.error() != division_by_zero) return result;
    const bool same = target.objective == source.objective && target.holder == source.holder;
    const std::size_t needed = (a ? 0u : 1u) + (same || b ? 0u : 1u);
    if (needed > max_scores - size_) return std::unexpected(capacity);

    // Both supported versions create missing records before attempting
    // division. The error has no live update, but a later query or initial
    // display includes those zeros. Capacity and syntax errors stay atomic.
    if (result || !a) (void)set(target, result.value_or(0));
    if (!same && (!b || op == ScoreOperation::swap))
        (void)set(source, op == ScoreOperation::swap ? a.value_or(0) : 0);
    return result;
}

ScoreResult Scoreboard::reset(Text holder, std::optional<Text> name) {
    if (!valid_holder(holder)) return std::unexpected(invalid_name);
    const std::string key(holder);
    const auto erase = [&](Objective& obj) {
        if (obj.scores.erase(key)) {
            release(key);
            --size_;
        }
    };
    if (name) {
        const auto it = objectives_.find(*name);
        if (it == objectives_.end()) return std::unexpected(unknown_objective);
        erase(it->second);
    } else {
        for (auto& [_, obj] : objectives_) erase(obj);
    }
    return 1;
}
} // namespace circuit::server
