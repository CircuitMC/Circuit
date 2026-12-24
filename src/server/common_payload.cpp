// SPDX-License-Identifier: AGPL-3.0-only
#include "common_payload.hpp"

namespace circuit::server::common {
using protocol::CodecError;

protocol::Decoded<Cookie> cookie(protocol::Reader& fields) {
    auto key = fields.identifier();
    if (!key) return std::unexpected(key.error());
    const auto present = fields.boolean();
    if (!present) return std::unexpected(present.error());
    Cookie result{std::move(*key), {}};
    if (*present) {
        const auto size = fields.varint();
        if (!size) return std::unexpected(size.error());
        if (*size < 0) return std::unexpected(CodecError::malformed);
        if (static_cast<std::size_t>(*size) > cookie_limit) return std::unexpected(CodecError::too_large);
        const auto bytes = fields.raw(*size);
        if (!bytes) return std::unexpected(bytes.error());
        result.value = *bytes;
    }
    if (fields.remaining()) return std::unexpected(CodecError::malformed);
    return result;
}

protocol::Decoded<Payload> payload(protocol::Reader& fields) {
    auto name = fields.identifier();
    if (!name) return std::unexpected(name.error());
    if (fields.remaining() > serverbound_limit) return std::unexpected(CodecError::too_large);
    const auto data = fields.rest();
    if (*name == "minecraft:brand" || *name == "brand" || *name == ":brand") {
        if (const auto brand = fields.string(); !brand) return std::unexpected(brand.error());
        if (fields.remaining()) return std::unexpected(CodecError::malformed);
    } else {
        // Unknown channels are opaque and consume the rest of this packet.
        (void)fields.raw(data.size());
    }
    return Payload{std::move(*name), data};
}

protocol::Decoded<Click> click(protocol::Reader& fields) {
    auto action = fields.identifier();
    if (!action) return std::unexpected(action.error());
    const auto present = fields.boolean();
    if (!present) return std::unexpected(present.error());
    Click result{std::move(*action), {}};
    if (*present) {
        auto tag = protocol::nbt::read_network(fields, {.max_depth = 64, .max_bytes = 2 * 1024 * 1024,
                                                       .max_tags = 65536, .max_fields = 4096});
        if (!tag) return std::unexpected(tag.error());
        if (tag->type() == protocol::nbt::TagType::end) return std::unexpected(CodecError::malformed);
        result.payload = std::move(*tag);
    }
    if (fields.remaining()) return std::unexpected(CodecError::malformed);
    return result;
}
} // namespace circuit::server::common
