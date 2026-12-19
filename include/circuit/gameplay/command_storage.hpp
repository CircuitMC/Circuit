// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/command_storage.hpp>
#include <circuit/gameplay/shared_snapshot.hpp>
#include <cstdint>
#include <expected>
#include <map>

namespace circuit::gameplay {

enum class StorageError : std::uint8_t { invalid_command, unchanged, capacity, invalid_image };
using StorageResult = std::expected<void, StorageError>;

class CommandStore {
public:
    static constexpr std::size_t max_entries = 4096;
    static constexpr std::size_t max_bytes = 8u << 20;
    // Strictly increasing resource ids, each with a nonempty compound.
    using Image = std::vector<contracts::CommandStorage>;

    [[nodiscard]] contracts::StorageValue get(std::string_view id) const;
    [[nodiscard]] StorageResult apply(const contracts::CommandStorage& write);
    [[nodiscard]] Image image() const;
    [[nodiscard]] StorageResult restore(const Image& image);

private:
    std::map<std::string, contracts::StorageValue, std::less<>> entries_;
    std::size_t bytes_{};
};

using StorageSnapshot = SharedSnapshot<CommandStore::Image>;

} // namespace circuit::gameplay
