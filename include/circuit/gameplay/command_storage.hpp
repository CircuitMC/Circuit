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
    // A draft: reads fall through to `base`, which has to outlive it, and
    // writes stay in the draft. Making one copies nothing.
    [[nodiscard]] static CommandStore over(const CommandStore& base);
    // Whether this store itself holds or removed the entry.
    [[nodiscard]] bool owns(std::string_view id) const { return entries_.contains(id); }

private:
    [[nodiscard]] std::size_t count() const noexcept;
    [[nodiscard]] std::size_t bytes() const noexcept;

    const CommandStore* base_{};
    std::map<std::string, contracts::StorageValue, std::less<>> entries_; // empty: removed from the base
    std::ptrdiff_t count_{}, bytes_{}; // with a base: the difference to it
};

using StorageSnapshot = SharedSnapshot<CommandStore::Image>;

} // namespace circuit::gameplay
