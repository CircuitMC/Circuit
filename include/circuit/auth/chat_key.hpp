// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace circuit::auth {

// Profile certificates and player messages have different issuers and
// fixed algorithms. Keep the two verification paths separate.
class ChatKey {
public:
    using Bytes = std::span<const std::byte>;
    [[nodiscard]] static std::optional<ChatKey> player(Bytes der);
    [[nodiscard]] bool message(Bytes body, Bytes signature) const;

private:
    friend class ChatTrust;
    struct Key;
    std::shared_ptr<Key> key_;
    explicit ChatKey(std::shared_ptr<Key> key) : key_(std::move(key)) {}
    static std::optional<ChatKey> parse(Bytes der);
    bool certificate(Bytes body, Bytes signature) const;
};

// The listener publishes a complete validated set from the HTTPS key
// directory. Readers take one consistent snapshot during session updates.
class ChatTrust {
public:
    using Clock = std::chrono::steady_clock;
    [[nodiscard]] bool update(std::string_view directory, Clock::time_point now);
    [[nodiscard]] bool fresh(Clock::time_point now) const;
    // The lifetime decides when a login reads the directory again. The last
    // verified set stays in force until then, because connected players
    // renew their keys at any time.
    [[nodiscard]] bool certificate(ChatKey::Bytes body, ChatKey::Bytes signature) const;

private:
    struct Directory;
    std::atomic<std::shared_ptr<const Directory>> current_;
};
} // namespace circuit::auth
