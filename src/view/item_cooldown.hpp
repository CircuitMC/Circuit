// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/net/link.hpp>
#include <map>
#include <optional>
#include <string>

namespace circuit::server { class Wire; }

namespace circuit::view {

struct ItemCooldown {
    enum class Trigger { direct, projectile, bow, trident };
    std::string group;
    std::int32_t ticks{};
    Trigger trigger{Trigger::direct};

    static std::string key(const contracts::ItemStack&);
    static std::optional<ItemCooldown> for_use(const contracts::ItemStack&);
};

// A reservation prevents an input in the other hand from spending the
// same group before the first command has a verdict. Neither reservations
// nor running clocks survive a disconnect.
class ItemCooldowns {
public:
    [[nodiscard]] bool blocks(const contracts::ItemStack&) const;
    void reserve(std::uint64_t admission, const contracts::ItemStack&, ItemCooldown::Trigger);
    [[nodiscard]] std::optional<ItemCooldown> resolve(std::uint64_t admission);
    void start(net::ConnId, ItemCooldown, const server::Wire&, net::Outbox&);
    void advance(net::ConnId, const server::Wire&, net::Outbox&);

private:
    // The reported duration can exceed the remaining positive range
    // of the signed player clock. Keep the deadline as its 32-bit pattern.
    std::uint32_t turn_{};
    static constexpr std::size_t max_groups = 256;
    std::map<std::string, std::uint32_t, std::less<>> running_;
    std::map<std::uint64_t, ItemCooldown> pending_;
};

} // namespace circuit::view
