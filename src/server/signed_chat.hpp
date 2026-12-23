// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/chat_key.hpp>
#include <circuit/protocol/codec.hpp>
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace circuit::server::signed_chat {
using Signature = std::array<std::byte, 256>;
using Reference = std::shared_ptr<const Signature>;
struct Profile {
    protocol::Uuid session;
    std::int64_t expires_ms;
    protocol::Bytes public_key, certificate;
    bool operator==(const Profile&) const = default;
};
struct Acknowledgement {
    std::int32_t offset{};
    std::uint32_t mask{};
    std::uint8_t checksum{};
    bool operator==(const Acknowledgement&) const = default;
};
struct SignedPart {
    std::string name;
    Signature signature;
};
struct Envelope {
    std::int64_t timestamp_ms{}, salt{};
    Acknowledgement ack;
    Reference signature;
    std::vector<SignedPart> arguments;
};

struct Delivery {
    std::string text;
    std::int32_t index{};
    std::int64_t timestamp_ms{}, salt{};
    Reference signature;
    std::vector<Reference> previous;
};

class History {
public:
    // Only delivered signatures enter the recipient's acknowledgement window.
    bool deliver(const Reference& signature);
    bool advance(std::int32_t count);
    [[nodiscard]] std::optional<std::vector<Reference>> apply(Acknowledgement ack);
    [[nodiscard]] static std::uint8_t checksum(std::span<const Reference> seen);

private:
    struct Entry { Reference signature; bool confirmed{}; };
    static constexpr std::size_t window = 20;
    std::deque<Entry> entries_{window};
};

class Chain {
public:
    [[nodiscard]] static std::optional<Chain> start(const auth::ChatTrust& roots, protocol::Uuid owner,
        Profile profile, std::int64_t now_ms, auth::ChatTrust::Clock::time_point now);
    [[nodiscard]] const Profile& profile() const { return profile_; }
    [[nodiscard]] std::optional<std::int32_t> accept(std::string_view text, std::int64_t timestamp_ms,
        std::int64_t salt, std::span<const Reference> seen, const Signature& signature, std::int64_t now_ms);

private:
    Chain(protocol::Uuid owner, Profile profile, auth::ChatKey key)
        : owner_(owner), profile_(std::move(profile)), key_(std::move(key)) {}
    protocol::Uuid owner_;
    Profile profile_;
    auth::ChatKey key_;
    std::int32_t index_{};
    std::int64_t last_time_{};
};

[[nodiscard]] protocol::Decoded<Profile> read_profile(protocol::Reader&);
[[nodiscard]] protocol::Decoded<Envelope> read_envelope(protocol::Reader&, bool command, bool modern);
} // namespace circuit::server::signed_chat
