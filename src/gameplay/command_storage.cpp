// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/command_storage.hpp>
#include <algorithm>
#include <utility>

namespace circuit::gameplay {

CommandStore CommandStore::over(const CommandStore& base) {
    CommandStore out;
    out.base_ = &base;
    return out;
}

std::size_t CommandStore::count() const noexcept {
    return static_cast<std::size_t>(count_ + (base_ ? static_cast<std::ptrdiff_t>(base_->count()) : 0));
}

std::size_t CommandStore::bytes() const noexcept {
    return static_cast<std::size_t>(bytes_ + (base_ ? static_cast<std::ptrdiff_t>(base_->bytes()) : 0));
}

contracts::StorageValue CommandStore::get(std::string_view id) const {
    const auto pos = entries_.find(id);
    if (pos != entries_.end()) return pos->second;
    return base_ ? base_->get(id) : contracts::StorageValue{};
}

StorageResult CommandStore::apply(const contracts::CommandStorage& write) {
    if (!write.valid()) return std::unexpected(StorageError::invalid_command);
    const auto old = get(write.id);
    if (old == write.value) return std::unexpected(StorageError::unchanged);

    const auto size = [](const contracts::StorageValue& v) { return v.empty() ? std::size_t{} : v.bytes().size(); };
    const auto before = size(old), after = size(write.value);
    if (after && (after > max_bytes - (bytes() - before) || (old.empty() && count() == max_entries)))
        return std::unexpected(StorageError::capacity);
    if (after || base_) entries_.insert_or_assign(write.id, write.value);
    else entries_.erase(write.id);
    count_ += static_cast<int>(after != 0) - static_cast<int>(before != 0);
    bytes_ += static_cast<std::ptrdiff_t>(after) - static_cast<std::ptrdiff_t>(before);
    return {};
}

CommandStore::Image CommandStore::image() const {
    Image out = base_ ? base_->image() : Image{};
    for (const auto& [id, value] : entries_) {
        const auto at = base_ ? std::ranges::lower_bound(out, id, {}, &contracts::CommandStorage::id) : out.end();
        const bool known = at != out.end() && at->id == id;
        if (value.empty()) {
            if (known) out.erase(at);
        } else if (known) at->value = value;
        else out.insert(at, {id, value});
    }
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
