// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <cstdint>
#include <string_view>

// Records saved by Java Edition 1.21.4 in the form that 1.21.8 gives them when it opens the world. The rules follow
// pairs of saves: one world before and after the official 1.21.8 server rewrote it (tests/fixtures/anvil/README.md).
namespace circuit::server::anvil::upgrade {

inline constexpr std::int32_t from = 4189, to = 4440;

enum class Record : std::uint8_t {
    level,      // the root of level.dat
    chunk,      // a record of a region file
    entities,   // a record of an entity file
    player,     // playerdata/<uuid>.dat, or Data.Player
    saved_data, // a file under data; its name tells the kind
};

// Whether a record of this version can be rewritten for a world of the other one.
[[nodiscard]] constexpr bool known(std::int64_t version, std::int32_t wanted) noexcept { return version == from && wanted == to; }

// The record with the new fields and the new data version. `file` is the name of a saved data file without its folder.
[[nodiscard]] protocol::nbt::Tag raise(const protocol::nbt::Tag& root, Record kind, std::string_view file = {});

// Parts of records, for data packs and tests.
[[nodiscard]] protocol::nbt::Tag text(const protocol::nbt::Tag& json);
[[nodiscard]] protocol::nbt::Tag item(const protocol::nbt::Tag& stack);
[[nodiscard]] protocol::nbt::Tag entity(const protocol::nbt::Tag& saved);
[[nodiscard]] protocol::nbt::Tag block_entity(const protocol::nbt::Tag& saved);

} // namespace circuit::server::anvil::upgrade
