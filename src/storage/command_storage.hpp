// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/command_storage.hpp>
#include <circuit/protocol/codec.hpp>
#include <utility>

namespace circuit::storage::detail {

inline void encode_command_storage(protocol::Writer& out, const gameplay::CommandStore::Image& entries) {
    static_assert(gameplay::CommandStore::max_entries <= UINT16_MAX && contracts::max_storage_id_bytes <= UINT16_MAX);
    static_assert(contracts::StorageValue::max_bytes <= INT32_MAX);
    out.u16(static_cast<std::uint16_t>(entries.size()));
    for (const auto& [id, value] : entries) {
        out.u16(static_cast<std::uint16_t>(id.size())).raw(protocol::as_bytes(id));
        out.i32(static_cast<std::int32_t>(value.bytes().size())).raw(value.bytes());
    }
}

inline bool decode_command_storage(protocol::Reader& in, gameplay::StorageSnapshot& snapshot) {
    const auto count = in.u16();
    if (!count || !*count || *count > gameplay::CommandStore::max_entries) return false;
    gameplay::CommandStore::Image image;
    image.reserve(*count);
    std::size_t remaining = gameplay::CommandStore::max_bytes;
    for (std::size_t i = 0; i < *count; ++i) {
        const auto size = in.u16();
        if (!size || !*size || *size > contracts::max_storage_id_bytes) return false;
        const auto key = in.raw(*size);
        if (!key) return false;
        std::string id(reinterpret_cast<const char*>(key->data()), key->size());
        if (!contracts::valid_storage_id(id) || (!image.empty() && id <= image.back().id)) return false;
        const auto length = in.i32();
        if (!length || *length < 0 || static_cast<std::size_t>(*length) > remaining) return false;
        const auto data = in.raw(static_cast<std::size_t>(*length));
        if (!data) return false;
        auto value = contracts::StorageValue::read(*data);
        if (!value || value->empty()) return false;
        remaining -= data->size();
        image.push_back({std::move(id), std::move(*value)});
    }
    snapshot = gameplay::StorageSnapshot(std::move(image));
    return true;
}

} // namespace circuit::storage::detail
