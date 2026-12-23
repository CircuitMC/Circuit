// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/statistics.hpp>
#include <algorithm>
#include <limits>

namespace circuit::contracts {
namespace {
bool valid_name(std::int32_t protocol, StatisticKind kind, std::string_view key) noexcept {
    constexpr std::string_view prefix = "minecraft:";
    if (static_cast<unsigned>(kind) >= Statistics::groups || key.size() > Statistics::max_name ||
        !key.starts_with(prefix) || key.size() == prefix.size()) return false;
    const auto table = statistic_names(protocol);
    if (table.kinds.empty()) return false;
    if (kind == StatisticKind::custom) return std::ranges::find(table.custom, key) != table.custom.end();
    // The item, block and entity registries all use single-segment names.
    return std::ranges::all_of(key.substr(prefix.size()), [](char c) {
        return ('a' <= c && c <= 'z') || ('0' <= c && c <= '9') || c == '_';
    });
}
} // namespace

std::size_t Statistics::size() const noexcept { return data_ ? data_->size : 0; }

const Statistics::Group& Statistics::group(StatisticKind kind) const noexcept {
    static const Group none;
    const auto i = static_cast<unsigned>(kind);
    if (!data_ || i >= groups || !data_->categories[i]) return none;
    return *data_->categories[i];
}

std::int32_t Statistics::get(StatisticKind kind, std::string_view id) const noexcept {
    const auto& values = group(kind);
    const auto it = values.find(id);
    return it == values.end() ? 0 : it->second;
}

bool Statistics::set(std::int32_t protocol, StatisticKind kind, std::string_view id, std::int32_t value) {
    if (!valid_name(protocol, kind, id)) return false;
    const auto& old = group(kind);
    const auto found = old.find(id);
    if (found != old.end() && found->second == value) return true;
    if (found == old.end() && size() == max_entries) return false;
    if (!data_) data_ = std::make_shared<Data>();
    else if (!data_.unique()) data_ = std::make_shared<Data>(*data_);
    auto& values = data_->categories[static_cast<unsigned>(kind)];
    if (!values) values = std::make_shared<Group>();
    else if (!values.unique()) values = std::make_shared<Group>(*values);
    const auto it = values->find(id);
    if (it == values->end()) {
        values->emplace(id, value);
        ++data_->size;
    } else it->second = value;
    return true;
}

bool Statistics::add(std::int32_t protocol, StatisticKind kind, std::string_view id, std::int32_t amount) {
    if (amount <= 0) return false;
    const auto sum = std::int64_t{get(kind, id)} + amount;
    const auto capped = std::min<std::int64_t>(sum, std::numeric_limits<std::int32_t>::max());
    return set(protocol, kind, id, static_cast<std::int32_t>(capped));
}

bool Statistics::valid(std::int32_t protocol) const noexcept {
    if (!data_) return true;
    if (!size() || size() > max_entries) return false;
    const auto& values = group(StatisticKind::custom);
    return std::ranges::all_of(values, [protocol](const auto& item) {
        return valid_name(protocol, StatisticKind::custom, item.first);
    }) && !statistic_names(protocol).kinds.empty();
}

bool Statistics::operator==(const Statistics& other) const noexcept {
    if (data_ == other.data_) return true;
    if (size() != other.size()) return false;
    for (unsigned i = 0; i < groups; ++i) {
        const auto kind = static_cast<StatisticKind>(i);
        const auto& a = group(kind);
        const auto& b = other.group(kind);
        if (&a != &b && a != b) return false;
    }
    return true;
}
} // namespace circuit::contracts
