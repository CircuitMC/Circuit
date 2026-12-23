// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <map>
#include <optional>
#include <utility>

namespace circuit::runtime::detail {

// A map whose values change only through edit() and obtain(), which keep the
// value of the last publish. Closing a tick then visits the borrowed values
// and not the rest. A mutable reference is valid until publish().
template <class Key, class Value>
class TrackedMap {
public:
    using Map = std::map<Key, Value>;
    [[nodiscard]] const Map& read() const noexcept { return values_; }
    operator const Map&() const noexcept { return values_; }
    [[nodiscard]] auto begin() const noexcept { return values_.begin(); }
    [[nodiscard]] auto end() const noexcept { return values_.end(); }
    [[nodiscard]] bool empty() const noexcept { return values_.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return values_.size(); }

    [[nodiscard]] const Value* find(const Key& key) const {
        const auto it = values_.find(key);
        return it == values_.end() ? nullptr : &it->second;
    }

    // Restores a saved value, which counts as published.
    bool restore(const Key& key, Value value) { return values_.emplace(key, std::move(value)).second; }

    [[nodiscard]] Value* edit(const Key& key) {
        const auto it = values_.find(key);
        if (it == values_.end()) return nullptr;
        before_.try_emplace(key, it->second);
        return &it->second;
    }

    // The value to edit, added as `fresh` when absent.
    [[nodiscard]] Value& obtain(const Key& key, Value fresh) {
        if (auto* value = edit(key)) return *value;
        before_.try_emplace(key, std::nullopt);
        return values_.emplace(key, std::move(fresh)).first->second;
    }

    // Calls out(before, now) for each borrowed value; before is null for a
    // new one. Then the current values count as published.
    template <class Out>
    void publish(Out out) {
        for (const auto& [key, old] : before_) out(old ? &*old : nullptr, &values_.at(key));
        before_.clear();
    }

private:
    Map values_;
    std::map<Key, std::optional<Value>> before_;
};

} // namespace circuit::runtime::detail
