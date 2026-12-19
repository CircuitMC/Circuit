// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/command_storage.hpp>
#include <utility>

namespace circuit::gameplay {

contracts::StorageValue CommandStore::get(std::string_view id) const {
    const auto pos = entries_.find(id);
    return pos == entries_.end() ? contracts::StorageValue{} : pos->second;
}

StorageResult CommandStore::apply(const contracts::CommandStorage& write) {
    if (!write.valid()) return std::unexpected(StorageError::invalid_command);
    const auto old = entries_.find(write.id);
    const bool missing = old == entries_.end();
    if (missing ? write.value.empty() : old->second == write.value)
        return std::unexpected(StorageError::unchanged);

    const auto retained = bytes_ - (missing ? 0 : old->second.bytes().size());
    if (write.value.empty()) {
        entries_.erase(old);
        bytes_ = retained;
        return {};
    }
    const auto size = write.value.bytes().size();
    if (size > max_bytes - retained || (missing && entries_.size() == max_entries))
        return std::unexpected(StorageError::capacity);
    entries_.insert_or_assign(write.id, write.value);
    bytes_ = retained + size;
    return {};
}

CommandStore::Image CommandStore::image() const {
    Image out;
    out.reserve(entries_.size());
    for (const auto& [id, value] : entries_) out.push_back({id, value});
    return out;
}

StorageResult CommandStore::restore(const Image& image) {
    if (image.size() > max_entries) return std::unexpected(StorageError::invalid_image);
    CommandStore next;
    std::string_view previous;
    for (const auto& write : image) {
        if (write.id <= previous || write.value.empty() || !next.apply(write))
            return std::unexpected(StorageError::invalid_image);
        previous = write.id;
    }
    *this = std::move(next);
    return {};
}

} // namespace circuit::gameplay
