// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/command_storage.hpp>
#include <circuit/protocol/codec.hpp>
#include <filesystem>
#include <functional>

namespace circuit::server::anvil::command_data {

using Read = std::expected<protocol::Bytes, std::string> (*)(const std::filesystem::path&);
// Told of each file that cannot be read, and of why. Without it such a file
// is an error.
using Lost = std::function<void(const std::string& file, const std::string& why)>;
using Write = std::expected<void, std::string> (*)(const std::filesystem::path&, std::span<const std::byte>);

std::expected<gameplay::StorageSnapshot, std::string> load(const std::filesystem::path& dir,
                                                            std::int32_t version, Read read, const Lost& lost = {});
std::expected<void, std::string> save(const std::filesystem::path& dir, std::int32_t version,
                                      const gameplay::StorageSnapshot& snapshot, Write write);

} // namespace circuit::server::anvil::command_data
