// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/command_target.hpp"
#include "../server/wire.hpp"
#include "command_error.hpp"
#include <circuit/gameplay/bossbar.hpp>
#include <circuit/gameplay/bossbar_order.hpp>
#include <span>

namespace circuit::view {

// The caller supplies one authorized command source and a snapshot of eligible
// accounts. A successful parse has no effect before authoritative admission.
// Optional recipient_order contains only the transient feedback order.
[[nodiscard]] std::expected<contracts::BossMutation, command_feedback::CommandError>
boss_write(bool permitted, int protocol, std::string_view text, contracts::PlayerKey sender,
           std::span<const server::CommandPlayer> players, const gameplay::Scoreboard* scores = nullptr,
           std::vector<contracts::PlayerKey>* recipient_order = nullptr, const ResolveText* resolve = nullptr);

struct BossRead {
    enum class Field { list, value, maximum, visible, players };
    Field field{};
    std::string id;
    bool operator==(const BossRead&) const = default;
};

[[nodiscard]] std::expected<BossRead, command_feedback::CommandError>
boss_read(bool permitted, int protocol, std::string_view text);

// An online roster is only needed for the players field. The caller resolves
// the active subset at the point of the read, in display order.
[[nodiscard]] protocol::nbt::Tag boss_query(const BossRead&, const gameplay::BossBars&,
                                             const gameplay::BossOrder&, bool modern,
                                             std::span<const protocol::nbt::Tag> online = {});
[[nodiscard]] protocol::nbt::Tag boss_failure(gameplay::BossError, const contracts::BossMutation&, bool modern);

struct BossDelivery {
    std::vector<contracts::PlayerKey> recipients;
    protocol::Bytes packet;
};

// A display UUID belongs to a live bar. It is supplied by the session, not
// reconstructed from a resource identifier or stored player membership.
[[nodiscard]] std::optional<protocol::Bytes> boss_join(const server::Wire&, protocol::Uuid display,
                                                       const gameplay::BossBar&, contracts::PlayerKey);
[[nodiscard]] std::vector<BossDelivery> boss_changes(const server::Wire&, protocol::Uuid display,
                                                     const gameplay::BossBar* before, const gameplay::BossBar* after);

// Use the removed bar for removal and the new bar for other writes. Player
// display names are supplied in audience order, not sorted storage order.
[[nodiscard]] protocol::nbt::Tag boss_success(const contracts::BossMutation&, const gameplay::BossBar&,
                                               bool modern, std::span<const protocol::nbt::Tag> names = {});

} // namespace circuit::view
