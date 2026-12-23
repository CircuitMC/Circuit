// SPDX-License-Identifier: AGPL-3.0-only
#include "signed_chat.hpp"
#include <algorithm>
#include <limits>
#include <ranges>

namespace circuit::server::signed_chat {
using protocol::CodecError;

std::optional<Chain> Chain::start(const auth::ChatTrust& roots, protocol::Uuid owner, Profile profile,
                                  std::int64_t now_ms, auth::ChatTrust::Clock::time_point now) {
    if (profile.expires_ms <= now_ms || profile.public_key.empty() || profile.public_key.size() > 4096 ||
        profile.certificate.empty() || profile.certificate.size() > 4096) return {};
    protocol::Writer certificate;
    certificate.uuid(owner).i64(profile.expires_ms).raw(profile.public_key);
    if (!roots.certificate(certificate.bytes(), profile.certificate, now)) return {};
    auto key = auth::ChatKey::player(profile.public_key);
    if (!key) return {};
    return Chain(owner, std::move(profile), std::move(*key));
}

std::optional<std::int32_t> Chain::accept(std::string_view text, std::int64_t timestamp_ms, std::int64_t salt,
        std::span<const Reference> seen, const Signature& signature, std::int64_t now_ms) {
    if (now_ms >= profile_.expires_ms || timestamp_ms < last_time_ || text.size() > 32767 * 3 ||
        seen.size() > 20 || index_ == std::numeric_limits<std::int32_t>::max()) return {};
    protocol::Writer data;
    data.i32(1).uuid(owner_).uuid(profile_.session).i32(index_).i64(salt).i64(timestamp_ms / 1000)
        .i32(static_cast<std::int32_t>(text.size())).raw(std::as_bytes(std::span(text)))
        .i32(static_cast<std::int32_t>(seen.size()));
    for (const auto& previous : seen) {
        if (!previous) return {};
        data.raw(*previous);
    }
    if (!key_.message(data.bytes(), signature)) return {};
    last_time_ = timestamp_ms;
    return index_++;
}

protocol::Decoded<Profile> read_profile(protocol::Reader& r) {
    const auto session = r.uuid();
    const auto expires = r.i64();
    if (!session || !expires) return std::unexpected(CodecError::incomplete);
    auto public_key = r.prefixed_bytes(4096);
    if (!public_key) return std::unexpected(public_key.error());
    auto signature = r.prefixed_bytes(4096);
    if (!signature) return std::unexpected(signature.error());
    if (public_key->empty() || signature->empty() || r.remaining()) return std::unexpected(CodecError::malformed);
    return Profile{*session, *expires, std::move(*public_key), std::move(*signature)};
}

protocol::Decoded<Envelope> read_envelope(protocol::Reader& r, bool command, bool modern) {
    Envelope result;
    const auto time = r.i64(), salt = r.i64();
    if (!time || !salt) return std::unexpected(CodecError::incomplete);
    result.timestamp_ms = *time;
    result.salt = *salt;
    if (command) {
        const auto count = r.length(8, 257);
        if (!count) return std::unexpected(count.error());
        for (std::size_t i = 0; i < *count; ++i) {
            auto name = r.string(16);
            if (!name) return std::unexpected(name.error());
            auto signature = r.raw(256);
            if (!signature) return std::unexpected(signature.error());
            if (std::ranges::find(result.arguments, *name, &SignedPart::name) != result.arguments.end())
                return std::unexpected(CodecError::malformed);
            auto& part = result.arguments.emplace_back();
            part.name = std::move(*name);
            std::ranges::copy(*signature, part.signature.begin());
        }
    } else {
        const auto present = r.boolean();
        if (!present) return std::unexpected(present.error());
        if (*present) {
            const auto bytes = r.raw(256);
            if (!bytes) return std::unexpected(bytes.error());
            auto value = std::make_shared<Signature>();
            std::ranges::copy(*bytes, value->begin());
            result.signature = std::move(value);
        }
    }
    const auto offset = r.varint();
    if (!offset) return std::unexpected(offset.error());
    if (*offset < 0) return std::unexpected(CodecError::malformed);
    result.ack.offset = *offset;
    for (int shift : {0, 8, 16}) {
        const auto part = r.u8();
        if (!part) return std::unexpected(part.error());
        result.ack.mask |= static_cast<std::uint32_t>(*part) << shift;
    }
    if (modern) {
        const auto checksum = r.u8();
        if (!checksum) return std::unexpected(checksum.error());
        result.ack.checksum = *checksum;
    }
    if (r.remaining()) return std::unexpected(CodecError::malformed);
    return result;
}
} // namespace circuit::server::signed_chat
