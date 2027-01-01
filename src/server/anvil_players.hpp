// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_player_items.hpp"
#include <circuit/gameplay/raid_state.hpp>
#include <circuit/protocol/codec.hpp>
#include <functional>
#include <span>

namespace circuit::server::anvil::players {

// Vehicle callbacks share the dimension importer/exporter's entity codecs
// and UUID registry. A player file can never introduce a second live copy.
using ReadRoot = std::function<std::expected<void, std::string>(
    gameplay::PlayerInventory&, const protocol::nbt::Tag&)>;
using WriteRoot = std::function<std::expected<std::optional<protocol::nbt::Tag>, std::string>(
    const gameplay::PlayerInventory&)>;

// Reading a file spends decoded bytes even if the gzip trailer is bad.
// A limit stops conversion even when a damaged file could be skipped.
struct ReadBudget {
    std::size_t remaining;
    bool over{};
};
using Read = std::expected<protocol::Bytes, std::string> (*)(
    const std::filesystem::path&, std::size_t, bool compressed, ReadBudget&);
using Write = std::expected<void, std::string> (*)(
    const std::filesystem::path&, std::span<const std::byte>, std::size_t, bool compressed);

// Told of what a file or a player lost, and of why. Without it each is an
// error. An empty kind is a remark: nothing is lost.
using Lost = std::function<void(const std::string& place, const std::string& kind, const std::string& why)>;

// Whose files stand in playerdata, readable or not.
[[nodiscard]] std::vector<contracts::PlayerKey> identities(const std::filesystem::path& world);
[[nodiscard]] std::expected<std::vector<gameplay::PlayerInventory>, std::string>
load(const std::filesystem::path& world, const contracts::VersionBundle&, const PlayerFiles&, const Items&, Read,
     const std::optional<protocol::nbt::Tag>& embedded, const ReadRoot& = {}, gameplay::RaidState* = nullptr,
     const Lost& lost = {});
[[nodiscard]] std::expected<void, std::string>
save(const std::filesystem::path& world, std::span<const gameplay::PlayerInventory>,
     const contracts::VersionBundle&, const PlayerFiles&, const Items&, Write, std::optional<protocol::nbt::Tag>& embedded,
     const WriteRoot& = {}, const gameplay::RaidState* = nullptr);

} // namespace circuit::server::anvil::players
