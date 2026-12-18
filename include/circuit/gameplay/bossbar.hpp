// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/bossbar.hpp>
#include <circuit/gameplay/bossbar_order.hpp>
#include <circuit/gameplay/shared_snapshot.hpp>
#include <expected>
#include <map>
#include <utility>

namespace circuit::gameplay {

enum class BossError : std::uint8_t { invalid_command, duplicate, missing, unchanged, capacity, invalid_image };
using BossResult = std::expected<void, BossError>;

struct BossBar {
    contracts::BossTitle name;
    std::int32_t value{}, maximum{100};
    contracts::BossColor color{contracts::BossColor::white};
    contracts::BossOverlay overlay{contracts::BossOverlay::progress};
    bool visible{true}, darken_screen{}, play_music{}, create_fog{};
    std::vector<contracts::PlayerKey> players{};
    bool operator==(const BossBar&) const = default;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool shown_to(contracts::PlayerKey player) const noexcept {
        return visible && std::ranges::binary_search(players, player);
    }
    // A maximum change does not rewrite the raw value.
    [[nodiscard]] float progress() const noexcept {
        return value >= maximum ? 1.f : static_cast<float>(value) / static_cast<float>(maximum);
    }
};

class BossBars {
public:
    // Local capacity over all bars, including hidden and offline memberships.
    static constexpr std::size_t max_bars = 128;
    static constexpr std::size_t max_memberships = 65536;
    struct Image {
        std::vector<std::pair<std::string, BossBar>> entries;
        // Omit the extension when the keys alone imply the exact same order
        // and capacity. The old image then remains byte-for-byte usable.
        std::optional<BossOrder> order{};
        [[nodiscard]] bool valid_order() const noexcept;
        bool operator==(const Image&) const = default;
    };

    [[nodiscard]] const auto& entries() const noexcept { return entries_; }
    [[nodiscard]] const BossOrder& order() const noexcept { return order_; }
    [[nodiscard]] std::size_t memberships() const noexcept { return memberships_; }
    [[nodiscard]] const BossBar* find(std::string_view id) const;
    [[nodiscard]] BossResult apply(const contracts::BossMutation& command);
    [[nodiscard]] Image image() const;
    [[nodiscard]] BossResult restore(const Image& image);

private:
    std::map<std::string, BossBar, std::less<>> entries_;
    std::size_t memberships_{};
    BossOrder order_;
};

using BossSnapshot = SharedSnapshot<BossBars::Image>;

} // namespace circuit::gameplay
