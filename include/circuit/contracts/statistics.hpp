// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/statistic_names.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>

namespace circuit::contracts {

// Statistics use persistent resource names. Numeric registry IDs are only
// needed when forming a packet for one of the two protocol versions.
class Statistics {
public:
    using Group = std::map<std::string, std::int32_t, std::less<>>;
    static constexpr std::size_t groups = static_cast<unsigned>(StatisticKind::custom) + 1;
    static constexpr std::size_t max_entries = 16384, max_name = 128;

    [[nodiscard]] bool empty() const noexcept { return !data_; }
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] const Group& group(StatisticKind) const noexcept;
    [[nodiscard]] std::int32_t get(StatisticKind, std::string_view id) const noexcept;
    // An explicit zero is observable, including on a full statistics request.
    [[nodiscard]] bool set(std::int32_t protocol, StatisticKind, std::string_view id, std::int32_t value);
    [[nodiscard]] bool add(std::int32_t protocol, StatisticKind, std::string_view id, std::int32_t amount);
    [[nodiscard]] bool valid(std::int32_t protocol) const noexcept;
    bool operator==(const Statistics&) const noexcept;
private:
    // Detach just the category that changed. The play clock need never
    // clone a player's entire mining or crafting history.
    struct Data {
        std::array<std::shared_ptr<Group>, groups> categories{};
        std::size_t size{};
    };
    std::shared_ptr<Data> data_{};
};

} // namespace circuit::contracts
