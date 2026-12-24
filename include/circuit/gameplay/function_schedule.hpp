// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/command_storage.hpp>
#include <circuit/contracts/time.hpp>
#include <circuit/contracts/world_operation.hpp>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay {
// The functions waiting for a game time (/schedule). They belong to the
// world, not to a level, and hold ids only: the pack in use when an entry
// falls due decides what runs.
class FunctionSchedule {
public:
    struct Entry {
        std::int64_t due{};
        bool tag{};
        std::string id;
        [[nodiscard]] bool names(std::string_view other, bool other_tag) const noexcept {
            return tag == other_tag && id == other;
        }
        bool operator==(const Entry&) const = default;
    };
    // By due time, then in the order they were scheduled.
    [[nodiscard]] const std::vector<Entry>& entries() const noexcept { return entries_; }
    [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }

    // Whether the request fits. The same id at the same time is one entry.
    [[nodiscard]] bool accepts(const Entry& entry, bool append) const {
        if (!valid(entry)) return false;
        if (append) return entries_.size() < contracts::max_scheduled_functions || contains(entry);
        return entries_.size() - count(entry.id, entry.tag) < contracts::max_scheduled_functions;
    }
    bool add(Entry entry, bool append) {
        if (!accepts(entry, append)) return false;
        if (!append) remove(entry.id, entry.tag);
        if (contains(entry)) return true;
        const auto at = std::ranges::upper_bound(entries_, entry.due, {}, &Entry::due);
        entries_.insert(at, std::move(entry));
        return true;
    }
    std::size_t remove(std::string_view id, bool tag) {
        return std::erase_if(entries_, [&](const Entry& e) { return e.names(id, tag); });
    }
    [[nodiscard]] std::size_t count(std::string_view id, bool tag) const {
        return static_cast<std::size_t>(std::ranges::count_if(entries_, [&](const Entry& e) { return e.names(id, tag); }));
    }
    // The first entry due at or before a time, removed. An entry run from
    // here may schedule or clear others.
    [[nodiscard]] std::optional<Entry> take_due(std::int64_t now) {
        if (entries_.empty() || entries_.front().due > now) return {};
        auto entry = std::move(entries_.front());
        entries_.erase(entries_.begin());
        return entry;
    }
    [[nodiscard]] static bool valid(const Entry& entry) noexcept {
        return entry.due >= 0 && contracts::valid_storage_id(entry.id);
    }
    [[nodiscard]] static std::optional<FunctionSchedule> restore(std::vector<Entry> entries) {
        FunctionSchedule result;
        if (entries.size() > contracts::max_scheduled_functions || !std::ranges::all_of(entries, valid) ||
            !std::ranges::is_sorted(entries, {}, &Entry::due)) return {};
        for (auto& entry : entries) {
            if (result.contains(entry)) return {};
            result.entries_.push_back(std::move(entry));
        }
        return result;
    }
    bool operator==(const FunctionSchedule&) const = default;

private:
    [[nodiscard]] bool contains(const Entry& entry) const {
        const auto [first, last] = std::ranges::equal_range(entries_, entry.due, {}, &Entry::due);
        return std::find(first, last, entry) != last;
    }
    std::vector<Entry> entries_;
};
} // namespace circuit::gameplay
