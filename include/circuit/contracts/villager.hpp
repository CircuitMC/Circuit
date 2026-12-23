// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace circuit::contracts {

// Stable indices for native records. Registry-facing code maps by name.
enum class VillagerType : std::uint8_t { plains, desert, jungle, savanna, snow, swamp, taiga };
enum class Profession : std::uint8_t {
    none, armorer, butcher, cartographer, cleric, farmer, fisherman, fletcher,
    leatherworker, librarian, mason, nitwit, shepherd, toolsmith, weaponsmith
};

inline constexpr std::string_view villager_types[]{
    "plains", "desert", "jungle", "savanna", "snow", "swamp", "taiga"
};
inline constexpr std::string_view professions[]{
    "none", "armorer", "butcher", "cartographer", "cleric", "farmer", "fisherman", "fletcher",
    "leatherworker", "librarian", "mason", "nitwit", "shepherd", "toolsmith", "weaponsmith"
};

template<class Enum, std::size_t N>
[[nodiscard]] constexpr std::optional<Enum> villager_key(
    std::string_view name, const std::string_view (&keys)[N]) noexcept {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    for (std::size_t i = 0; i < N; ++i)
        if (name == keys[i]) return static_cast<Enum>(i);
    return {};
}
[[nodiscard]] constexpr auto villager_type(std::string_view name) noexcept {
    return villager_key<VillagerType>(name, villager_types);
}
[[nodiscard]] constexpr auto profession(std::string_view name) noexcept {
    return villager_key<Profession>(name, professions);
}

struct VillageSite {
    contracts::DimensionId dimension{};
    contracts::BlockPos position{};
    [[nodiscard]] bool valid() const noexcept {
        return static_cast<unsigned>(dimension) < contracts::dimension_count &&
               contracts::within_border(position) && position.y >= -4096 && position.y <= 4095;
    }
    bool operator==(const VillageSite&) const = default;
};

enum class GossipType : std::uint8_t {
    major_negative, minor_negative, minor_positive, major_positive, trading
};
inline constexpr std::string_view gossip_types[]{
    "major_negative", "minor_negative", "minor_positive", "major_positive", "trading"
};

struct VillageGossip {
    contracts::PlayerKey target{};
    GossipType type{};
    std::int32_t value{};
    bool operator==(const VillageGossip&) const = default;
};

// Persistent state accepted by explicit summons. Compact spawn requests
// without this data retain their original replay representation.
struct ResidentHistory {
    std::vector<ItemStack> inventory{};
    std::vector<VillageGossip> gossips{};
    std::optional<VillageSite> home{}, work{}, meeting{}, potential_job{};
    std::optional<std::int64_t> last_work{}, last_slept{}, last_woken{};
    std::int64_t restock{}, decay{};
    std::uint8_t restocks{};
    bool operator==(const ResidentHistory&) const = default;

    [[nodiscard]] bool empty() const noexcept {
        return inventory.empty() && gossips.empty() && !home && !work && !meeting && !potential_job &&
               !last_work && !last_slept && !last_woken && !restock && !decay && !restocks;
    }
    [[nodiscard]] bool valid(bool infected) const noexcept {
        if (inventory.size() > 8 || gossips.size() > 256 || restocks > 2) return false;
        if (infected && (!inventory.empty() || home || work || meeting || potential_job ||
                         last_work || last_slept || last_woken || restock || decay || restocks)) return false;
        for (const auto& s : inventory)
            if (s.empty() || s.count > max_stack_size) return false;
        for (const auto* site : {&home, &work, &meeting, &potential_job})
            if (*site && !(**site).valid()) return false;
        for (std::size_t i = 0; i < gossips.size(); ++i) {
            const auto& entry = gossips[i];
            if (entry.target == PlayerKey{} || entry.value <= 0 ||
                static_cast<unsigned>(entry.type) >= std::size(gossip_types)) return false;
            for (std::size_t j = 0; j < i; ++j)
                if (entry.target == gossips[j].target && entry.type == gossips[j].type) return false;
        }
        return true;
    }
};
struct VillagerData {
    VillagerType type{VillagerType::plains};
    Profession job{};
    std::uint8_t level{1};
    std::int32_t xp{};
    [[nodiscard]] constexpr bool valid() const noexcept {
        return static_cast<unsigned>(type) < std::size(villager_types) &&
               static_cast<unsigned>(job) < std::size(professions) &&
               level >= 1 && level <= 5 && xp >= 0;
    }
    [[nodiscard]] constexpr bool worker() const noexcept {
        return job != Profession::none && job != Profession::nitwit;
    }
    bool operator==(const VillagerData&) const = default;
};

// A merchant keeps the quoted price separate from the inventory result.
// The second cost is absent only when the entire stack is empty.
struct MerchantOffer {
    ItemStack buy{}, second{}, sell{};
    std::int32_t uses{}, max_uses{4}, xp{1}, demand{}, special_price{};
    float price_multiplier{};
    bool reward{true};

    [[nodiscard]] bool valid() const noexcept {
        const auto stack = [](const ItemStack& s) { return !s.empty() && s.count <= max_stack_size; };
        return stack(buy) && stack(sell) && (second == ItemStack{} || stack(second)) &&
               buy.components.removed().empty() && second.components.removed().empty() &&
               uses >= 0 && max_uses > 0 && uses <= max_uses && xp >= 0 &&
               std::isfinite(price_multiplier) && !std::signbit(price_multiplier);
    }
    bool operator==(const MerchantOffer&) const = default;
};

inline constexpr std::size_t max_merchant_offers = 255;

struct VillageProfile {
    VillagerData data{};
    std::vector<MerchantOffer> offers{};
    [[nodiscard]] bool valid() const noexcept {
        if (!data.valid() || offers.size() > max_merchant_offers) return false;
        for (const auto& trade : offers) if (!trade.valid()) return false;
        return true;
    }
    bool operator==(const VillageProfile&) const = default;
};

} // namespace circuit::contracts
