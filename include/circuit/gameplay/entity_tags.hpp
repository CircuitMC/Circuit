// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/projectile.hpp>
#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay {
// Preserve the stored order of unique command tags. Copies of a moving
// entity can share the strings until its tag list changes.
class EntityTags {
public:
    static constexpr std::size_t max_count = contracts::max_projectile_tags;
    static constexpr std::size_t max_bytes = contracts::max_projectile_tag_bytes;
    static constexpr std::size_t max_string = contracts::max_projectile_tag_string;
    [[nodiscard]] static std::optional<EntityTags> make(std::vector<std::string> names);
    [[nodiscard]] std::span<const std::string> values() const noexcept {
        return data_ ? std::span<const std::string>(*data_) : std::span<const std::string>{};
    }
    // The list after /tag add or remove, or nothing when it would exceed a
    // limit. The order is the one both target versions save: the buckets of
    // a hash set, then the order of insertion within one bucket.
    [[nodiscard]] std::optional<EntityTags> with(std::string_view name) const;
    [[nodiscard]] std::optional<EntityTags> without(std::string_view name) const;
    bool operator==(const EntityTags& other) const noexcept {
        return data_ == other.data_ || std::ranges::equal(values(), other.values());
    }
private:
    std::shared_ptr<const std::vector<std::string>> data_;
};
} // namespace circuit::gameplay
