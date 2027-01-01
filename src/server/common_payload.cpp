// SPDX-License-Identifier: AGPL-3.0-only
#include "common_payload.hpp"

namespace circuit::server::common {
using protocol::CodecError;

namespace {
// What a value takes of the budget. tools/probe/topics/join/limits.py
// measures the largest values that official servers still read.
std::size_t weight(const protocol::nbt::Tag& tag, std::size_t depth = 0) {
    using protocol::nbt::TagType;
    const auto text = [](const std::string& value) { return 2 * protocol::utf16_units(value).value_or(value.size()); };
    const bool holds = tag.type() == TagType::list || tag.type() == TagType::compound;
    if (holds && depth == click_depth) return click_budget + 1;
    switch (tag.type()) {
    case TagType::end: return 8;
    case TagType::byte_: return 9;
    case TagType::short_: return 10;
    case TagType::int_: case TagType::float_: return 12;
    case TagType::long_: case TagType::double_: return 16;
    case TagType::byte_array: return 24 + tag.array().size();
    case TagType::int_array: return 24 + 4 * tag.array().size();
    case TagType::long_array: return 24 + 8 * tag.array().size();
    case TagType::string: return 36 + text(tag.text());
    case TagType::list: {
        std::size_t sum = 36 + 4 * tag.items().size();
        for (const auto& item : tag.items()) sum += weight(item, depth + 1);
        return sum;
    }
    case TagType::compound: {
        std::size_t sum = 48;
        for (std::size_t i = 0; i < tag.items().size(); ++i) sum += 28 + text(tag.keys()[i]) + 36 + weight(tag.items()[i], depth + 1);
        return sum;
    }
    }
    return 0;
}
} // namespace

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
    // The value follows with its length in bytes. An end tag means none.
    const auto length = fields.varint();
    if (!length) return std::unexpected(length.error());
    if (*length <= 0 || *length > click_limit) return std::unexpected(CodecError::malformed);
    const auto bytes = fields.raw(static_cast<std::size_t>(*length));
    if (!bytes) return std::unexpected(bytes.error());
    Click result{std::move(*action), {}};
    if (bytes->size() != 1 || bytes->front() != std::byte{}) {
        protocol::Reader value(*bytes);
        auto tag = protocol::nbt::read_network(value, {.max_depth = click_depth, .max_bytes = 2 * 1024 * 1024,
                                                       .max_tags = click_budget, .max_fields = click_budget});
        if (!tag) return std::unexpected(tag.error());
        if (weight(*tag) > click_budget) return std::unexpected(CodecError::too_large);
        if (tag->type() == protocol::nbt::TagType::end || value.remaining()) return std::unexpected(CodecError::malformed);
        result.payload = std::move(*tag);
    }
    return result;
}
} // namespace circuit::server::common
