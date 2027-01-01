// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <charconv>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace circuit::net {

// One operator-provided pack. The server advertises the URL without fetching
// it. A prompt is literal UTF-8 text, or a component in its network form.
struct ResourcePackOffer {
    protocol::Uuid id{};
    std::string url, sha1;
    bool required{};
    std::optional<std::string> prompt{};
    std::optional<protocol::nbt::Tag> component{}; // instead of a literal prompt
};

// Validate both factory results and directly constructed listener options.
// The caller is responsible for URL scheme and text component policy.
inline void validate_resource_pack_offer(const ResourcePackOffer& offer) {
    if (offer.id == protocol::Uuid{}) throw std::invalid_argument("resource-pack-id must be nonzero");
    const auto units = protocol::utf16_units(offer.url);
    if (offer.url.empty() || !units || *units > protocol::max_string_units)
        throw std::invalid_argument("resource-pack requires a nonempty UTF-8 URL within the protocol string limit");
    if (!offer.sha1.empty() &&
        (offer.sha1.size() != 40 || offer.sha1.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos))
        throw std::invalid_argument("resource-pack-sha1 must have 40 hexadecimal digits");
    if (offer.prompt && (offer.prompt->size() > 65535 || !protocol::utf16_units(*offer.prompt) ||
                         protocol::nbt::to_modified_utf8(*offer.prompt).size() > 65535))
        throw std::invalid_argument("resource-pack-prompt must fit a single UTF-8 NBT string");
}

// An omitted id uses the raw URL bytes, without a namespace or player prefix.
// Explicit ids use Circuit's nonzero lower-case canonical spelling.
[[nodiscard]] inline ResourcePackOffer make_resource_pack_offer(
    std::string url, std::string_view id = {}, std::string sha1 = {}, bool required = false,
    std::optional<std::string> prompt = {}) {
    protocol::Uuid uuid;
    if (id.empty()) {
        if (url.size() > 3 * protocol::max_string_units)
            throw std::invalid_argument("resource-pack URL exceeds the protocol string limit");
        auto bytes = auth::md5(url);
        bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0f) | 0x30);
        bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3f) | 0x80);
        uuid = *protocol::Reader(std::as_bytes(std::span{bytes})).uuid();
    } else {
        if (id.size() != 36) throw std::invalid_argument("expected a canonical resource-pack-id UUID");
        std::string compact(id);
        std::erase(compact, '-');
        if (compact.size() != 32) throw std::invalid_argument("expected a canonical resource-pack-id UUID");
        const auto* p = compact.data();
        const auto hi = std::from_chars(p, p + 16, uuid.high, 16);
        const auto lo = std::from_chars(p + 16, p + 32, uuid.low, 16);
        if (hi.ec != std::errc{} || lo.ec != std::errc{} || hi.ptr != p + 16 || lo.ptr != p + 32 || id != uuid.text())
            throw std::invalid_argument("expected a lower-case canonical resource-pack-id UUID");
    }
    ResourcePackOffer result{uuid, std::move(url), std::move(sha1), required, std::move(prompt)};
    validate_resource_pack_offer(result);
    return result;
}

} // namespace circuit::net
