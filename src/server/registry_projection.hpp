// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "registries.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/nbt.hpp>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::server {

// Project one core resource using the observed network field types and
// order of its registry. The resulting tag owns its keys and values.
std::expected<protocol::nbt::Tag, std::string> project_registry_entry(
    std::int32_t protocol, std::string_view registry, std::string_view entry, std::string_view json);
// The same for the definition of an external pack: other texts, lists and
// effects than the jar's own, fields nobody reads and omitted defaults.
std::expected<protocol::nbt::Tag, std::string> project_pack_entry(
    std::int32_t protocol, std::string_view registry, std::string_view entry, std::string_view json);

// For a single verified operator jar, in the same order as the named
// registries. Each result owns an unframed packet starting at the packet ID.
// No pack or registry references survive this call. Framing and compression
// remain the responsibility of the connection.
std::expected<std::vector<protocol::Bytes>, std::string> project_registries(
    std::int32_t protocol, const data::DataPacks& packs, std::span<const RegistryEntries> registries);

// The explicit selection must match the verified built-in stack. Inspection
// with additional user packs cannot produce a standard configuration.
std::expected<std::vector<protocol::Bytes>, std::string> project_registries(
    std::int32_t protocol, const data::DataPacks& packs, std::span<const RegistryEntries> registries, std::string_view experiment);

// The configuration of a stack with external packs. A client that knows the
// game's own pack gets only the definitions it cannot know.
struct PackRegistries {
    std::string fingerprint;
    std::vector<RegistryEntries> ids;
    std::vector<protocol::Bytes> shared, full; // unframed, in configuration order
};
// `dialogs` is the packet of the dialog registry, `own_dialogs` the one for a
// client that knows those of the game.
std::expected<PackRegistries, std::string> project_pack_registries(
    std::int32_t protocol, const data::DataPacks& packs, std::span<const RegistryEntries> registries,
    std::span<const std::byte> dialogs, std::span<const std::byte> own_dialogs);

} // namespace circuit::server
