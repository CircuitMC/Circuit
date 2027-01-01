// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/scoreboard.hpp>
#include <circuit/contracts/commands.hpp>
#include <algorithm>
#include <bit>
#include <set>

namespace circuit::gameplay {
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
    if (holders_.empty()) holders_.resize(initial_slots);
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
    if (--holder_count_ == 0)
        std::vector<Holder>().swap(holders_);
    else if (holder_count_ < holders_.size() / 8 && holders_.size() > initial_slots)
        resize_holders(holders_.size() / 2);
}

bool Scoreboard::valid_objective(Text s) { return contracts::valid_score_objective(s); }
bool Scoreboard::valid_holder(Text s) { return contracts::valid_score_holder(s); }
bool Scoreboard::valid_display(Text s) { return contracts::valid_score_display(s); }

ScoreResult Scoreboard::create(Text name, std::optional<Text> display, Text criterion, const contracts::BossTitle& style) {
    if (!contracts::valid_score_criterion(criterion) || !style.styles(display.value_or(name)))
        return std::unexpected(syntax);
    if (!valid_objective(name)) return std::unexpected(invalid_name);
    if (display && !valid_display(*display)) return std::unexpected(invalid_text);
    if (objectives_.contains(name)) return std::unexpected(duplicate_objective);
    if (objectives_.size() >= max_objectives) return std::unexpected(capacity);
    Objective objective{std::string(display.value_or(name)), criterion == "health"};
    objective.settings.criterion = criterion;
    objective.settings.style = style;
    objectives_.emplace(name, std::move(objective));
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
    it->second.settings.style = {};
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
    return 0; // recorded: a slot has no number to tell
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

bool Scoreboard::forget_entity(entity::Uuid uuid) {
    if ((!holder_count_ && membership_.empty()) || uuid == entity::Uuid{}) return false;
    const auto bytes = contracts::uuid_chars(uuid.high, uuid.low);
    const Text holder{bytes.data(), bytes.size()};
    // Most destroyed entities never owned a score. Check the existing
    // holder index before allocating a key or scanning the objectives.
    const bool departed = leave_team(holder);
    if (!holder_count_ || !holders_[find_holder(holder, holder_hash(holder))].records) return departed;
    return reset(holder).has_value() || departed;
}

ScoreResult Scoreboard::reset(Text holder, std::optional<Text> name) {
    if (!valid_holder(holder)) return std::unexpected(invalid_name);
    const std::string key(holder);
    const auto erase = [&](Objective& obj) {
        if (obj.scores.erase(key)) {
            obj.settings.rows.erase(key);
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

bool Scoreboard::writable(std::string_view id) const noexcept {
    const auto obj = objectives_.find(id);
    return obj == objectives_.end() || !contracts::readonly_score(obj->second.settings.criterion);
}

bool Scoreboard::enabled(ScoreRef ref) const noexcept {
    const auto obj = objectives_.find(ref.objective);
    if (obj == objectives_.end()) return false;
    const auto& settings = obj->second.settings;
    const auto row = settings.rows.find(ref.holder);
    return row != settings.rows.end() && row->second.enabled;
}

bool Scoreboard::bind_display(ScoreRef ref, contracts::PlayerKey identity) {
    const auto obj = objectives_.find(ref.objective);
    if (obj == objectives_.end() || !obj->second.scores.contains(ref.holder) ||
        identity == contracts::PlayerKey{} || !contracts::BindPlayerName::legal(ref.holder)) return false;
    auto& label = obj->second.settings.rows[std::string(ref.holder)];
    label.display.reset();
    label.profile = identity;
    return true;
}

ScoreResult Scoreboard::control(const contracts::ScoreControl& op) {
    using Action = contracts::ScoreControl::Action;
    if (!op.valid()) return std::unexpected(syntax);
    const auto found = objectives_.find(op.objective);
    if (found == objectives_.end()) return std::unexpected(unknown_objective);
    auto& target = found->second;
    auto& settings = target.settings;
    if (op.action == Action::title) {
        target.display = op.display->text;
        settings.style = *op.display;
        settings.style.text.clear();
        return 0;
    }
    if (op.action == Action::automatic) {
        settings.automatic = op.number != 0;
        return 0;
    }
    if (op.action == Action::format) {
        settings.format = op.format;
        return 0;
    }
    const ScoreRef ref{op.holder, op.objective};
    const bool trigger = op.action <= Action::set;
    if (trigger && settings.criterion != "trigger") return std::unexpected(denied);
    if (trigger && op.action != Action::enable) {
        if (!enabled(ref)) return std::unexpected(denied);
        const auto result = op.action == Action::set ? set(ref, op.number) :
                            add(ref, op.action == Action::trigger ? 1 : op.number);
        if (!result) return result;
        auto& row = settings.rows.at(op.holder);
        row.enabled = false;
        if (row == RowStyle{}) settings.rows.erase(op.holder);
        return result;
    }
    if (!target.scores.contains(op.holder)) {
        const auto made = set(ref, 0);
        if (!made) return made;
    }
    auto& row = settings.rows[op.holder];
    if (op.action == Action::enable) {
        if (row.enabled) return std::unexpected(unchanged_slot);
        row.enabled = true;
    } else if (op.action == Action::name) {
        row.display = op.display;
        row.profile = {};
    } else row.format = op.format;
    if (row == RowStyle{}) settings.rows.erase(op.holder);
    return 1;
}

ScoreResult Scoreboard::apply(const contracts::ScoreMutation& command) {
    using Mutation = contracts::ScoreMutation;
    if (!command.valid()) return std::unexpected(syntax);
    const auto ref = [](const contracts::ScoreKey& key) { return ScoreRef{key.holder(), key.objective()}; };
    return std::visit([&]<class T>(const T& data) -> ScoreResult {
        if constexpr (std::is_same_v<T, Mutation::Create>) return create(data.objective, data.display, data.criterion, data.style);
        else if constexpr (std::is_same_v<T, Mutation::Remove>) return remove(data.objective);
        else if constexpr (std::is_same_v<T, Mutation::Rename>) return rename(data.objective, data.display);
        else if constexpr (std::is_same_v<T, Mutation::Render>) return render(data.objective, data.hearts);
        else if constexpr (std::is_same_v<T, Mutation::Display>) return display(data.slot, data.objective);
        else if constexpr (std::is_same_v<T, Mutation::Set>) {
            if (!writable(data.key.objective())) return std::unexpected(denied);
            return set(ref(data.key), data.value);
        }
        else if constexpr (std::is_same_v<T, Mutation::Add>) {
            if (!writable(data.key.objective())) return std::unexpected(denied);
            return add(ref(data.key), data.delta);
        }
        else if constexpr (std::is_same_v<T, Mutation::Reset>) return reset(data.holder, data.objective);
        else if constexpr (std::is_same_v<T, contracts::TeamWrite>) return change_team(data);
        else if constexpr (std::is_same_v<T, contracts::ScoreControl>) return control(data);
        else {
            if (!writable(data.target.objective()) || (data.op == ScoreOperation::swap && !writable(data.source.objective())))
                return std::unexpected(denied);
            return operate(ref(data.target), data.op, ref(data.source));
        }
    }, command.write);
}

Scoreboard::Image Scoreboard::image() const {
    static_assert(max_objectives <= UINT8_MAX && slot_count <= UINT8_MAX);
    static_assert(max_scores * 2 <= UINT32_MAX);
    Image state;
    state.teams = teams_;
    state.capacity = static_cast<std::uint32_t>(holders_.size());
    state.holders.reserve(holder_count_);
    // A sorted lookup avoids walking a long collision run for each score.
    std::map<Text, std::size_t, std::less<>> rows;
    for (std::size_t i = 0; i < holders_.size(); ++i) {
        const auto& holder = holders_[i];
        if (!holder.records) continue;
        rows.emplace(holder.name, state.holders.size());
        auto& row = state.holders.emplace_back(static_cast<std::uint32_t>(i), holder.name);
        row.scores.reserve(holder.records);
    }
    for (const auto& [name, obj] : objectives_) {
        const auto index = static_cast<std::uint8_t>(state.objectives.size());
        state.objectives.push_back({name, obj.display, obj.hearts, obj.settings});
        for (const auto& [holder, value] : obj.scores)
            state.holders[rows.at(holder)].scores.emplace_back(index, value);
    }
    for (std::size_t i = 0; i < slots_.size(); ++i)
        if (!slots_[i].empty())
            state.slots.emplace_back(i, std::distance(objectives_.begin(), objectives_.find(slots_[i])));
    return state;
}

std::expected<Scoreboard, ScoreError> Scoreboard::restore(const Image& state) {
    const auto bad = std::unexpected(invalid_image);
    if (state.objectives.size() > max_objectives || state.slots.size() > slot_count) return bad;
    Scoreboard board;
    if (!board.restore_teams(state.teams)) return bad;
    for (const auto& def : state.objectives) {
        if (!board.objectives_.empty() && def.name <= board.objectives_.rbegin()->first) return bad;
        if (!board.create(def.name, def.display, def.settings.criterion, def.settings.style) ||
            !def.settings.format.valid() || def.settings.rows.size() > state.holders.size()) return bad;
        board.objectives_.rbegin()->second.settings = def.settings;
        board.objectives_.rbegin()->second.hearts = def.hearts;
    }
    int previous_slot = -1;
    for (const auto& [slot, id] : state.slots) {
        if (slot <= previous_slot || id >= state.objectives.size()) return bad;
        if (!board.display(slot, state.objectives[id].name)) return bad;
        previous_slot = slot;
    }
    const auto count = state.holders.size();
    const auto n = state.capacity;
    if (!n && !count) return board;
    if (!count || n < initial_slots || n > 2 * max_scores || !std::has_single_bit(n) ||
        count > n / 2 || (n > initial_slots && count < n / 8)) return bad;
    board.holders_.resize(n);
    board.holder_count_ = count;
    std::set<Text> names;
    std::size_t next = 0;
    for (const auto& row : state.holders) {
        if (row.position < next || row.position >= n || row.scores.empty() ||
            row.scores.size() > state.objectives.size() || row.scores.size() > max_scores - board.size_) return bad;
        if (!valid_holder(row.holder) || !names.insert(row.holder).second) return bad;
        int previous_id = -1;
        for (const auto& [id, score] : row.scores) {
            if (id <= previous_id || id >= state.objectives.size()) return bad;
            board.objectives_.at(state.objectives[id].name).scores.emplace(row.holder, score);
            previous_id = id;
        }
        board.holders_[row.position] = {row.holder, holder_hash(row.holder), row.scores.size()};
        board.size_ += row.scores.size();
        next = row.position + 1;
    }

    // Check every probe path in one pass. Start after a gap so runs spanning
    // the last and first slots are checked together. At most half are occupied.
    for (const auto& [_, obj] : board.objectives_) {
        for (const auto& [name, row] : obj.settings.rows) {
            if (!obj.scores.contains(name) || row == RowStyle{} || !row.format.valid() ||
                (row.enabled && obj.settings.criterion != "trigger") || (row.display && !row.display->valid()) ||
                (row.profile != contracts::PlayerKey{} && (row.display || !contracts::BindPlayerName::legal(name)))) return bad;
        }
    }
    std::size_t gap = 0;
    while (board.holders_[gap].records) ++gap;
    std::size_t run = 0;
    for (std::size_t step = 1; step < n; ++step) {
        const auto i = (gap + step) & (n - 1);
        const auto& holder = board.holders_[i];
        if (!holder.records) {
            run = 0;
            continue;
        }
        if (((i - holder.hash) & (n - 1)) > run) return bad;
        ++run;
    }
    return board;
}
} // namespace circuit::gameplay
