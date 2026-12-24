// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_error.hpp"
#include <circuit/gameplay/command_storage.hpp>
#include <functional>
#include <set>

// Resolve a single /data command with a storage target. Read other targets
// via the caller's published view, never from a second mutable world.
namespace circuit::view {
// A reload rebuilds compound iteration order. Remember which entries
// still come from disk without changing their replay or checkpoint bytes.
class StorageView {
public:
    [[nodiscard]] gameplay::StorageResult restore(const gameplay::CommandStore::Image& image);
    // Read a store that outlives this view, as restored, without a copy.
    // Writes to the view leave it alone.
    void follow(const gameplay::CommandStore& live);
    [[nodiscard]] gameplay::StorageResult apply(const contracts::CommandStorage& write,
                                               const std::optional<contracts::StorageValue>& live = {});
    [[nodiscard]] std::optional<protocol::nbt::Tag> read(std::string_view id) const;
    [[nodiscard]] std::vector<std::string> names() const;

private:
    gameplay::CommandStore values_;
    std::set<std::string, std::less<>> restored_;
    bool follows_{}; // then everything not written through the view is restored
};

using StorageLookup = std::function<std::expected<protocol::nbt::Tag, command_feedback::CommandError>(
    std::span<const std::string_view> source, std::string_view root_field)>;
struct StorageAnswer {
    protocol::nbt::Tag message;
    std::optional<contracts::CommandStorage> write{};
    std::optional<contracts::StorageValue> live{};
    std::int32_t modified{};
};
[[nodiscard]] std::expected<StorageAnswer, command_feedback::CommandError> storage_command(
    std::string_view text, std::span<const std::string_view> words, bool modern,
    const StorageView& current, const StorageLookup& lookup);
} // namespace circuit::view
