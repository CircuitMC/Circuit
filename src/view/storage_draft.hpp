// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "storage_path.hpp"
#include "../server/functions.hpp"
#include <algorithm>

namespace circuit::view {
// One synchronous command expansion. Reads see prior assignments, but a
// later rejection leaves both the session and admission queue untouched.
class StorageDraft {
public:
    StorageDraft(const StorageView& source, bool modern, std::size_t retained)
        : source_(source), modern_(modern), budget_(limit - std::min(limit, retained)) {}

    [[nodiscard]] std::optional<protocol::nbt::Tag> read(std::string_view id) const {
        return values().read(id);
    }

    [[nodiscard]] server::CommandSource::StorageWrite assign(std::string_view id, std::string_view token,
                                                              protocol::nbt::Tag value, std::uint64_t admission) {
        const auto root = read(id);
        const auto path = storage::parse_path(token);
        if (!root || !path) return std::unexpected("Storage target unavailable.");
        storage::Edit edit{storage::Operation::set};
        edit.values.push_back(std::move(value));
        auto result = storage::change(*root, std::string(id), *path, edit, modern_, true);
        if (!result) return std::unexpected("Unsupported storage assignment.");
        return record(*result, admission);
    }

    [[nodiscard]] const StorageView& values() const noexcept { return staged ? *staged : source_; }

    [[nodiscard]] bool reserve_reply(std::size_t size) noexcept {
        if (size > budget_ - bytes) return false;
        budget_ -= size;
        return true;
    }

    [[nodiscard]] server::CommandSource::StorageWrite record(StorageAnswer& result, std::uint64_t admission) {
        if (!result.write) return std::nullopt;
        const auto size = result.write->value.bytes().size() + (result.live ? result.live->bytes().size() : 0);
        if (size > budget_ - bytes) return std::unexpected("Storage assignment limit exceeded.");
        if (!staged) staged = source_;
        if (!staged->apply(*result.write, result.live)) return std::unexpected("Storage capacity exceeded.");
        bytes += size;
        updates.push_back({admission, *result.write, std::move(result.live)});
        return std::move(result.write);
    }

    struct Entry {
        std::uint64_t admission;
        contracts::CommandStorage expected;
        std::optional<contracts::StorageValue> live;
    };
    std::optional<StorageView> staged;
    std::vector<Entry> updates;
    std::size_t bytes{};

private:
    static constexpr auto limit = gameplay::CommandStore::max_bytes;
    const StorageView& source_;
    bool modern_;
    std::size_t budget_;
};
} // namespace circuit::view
