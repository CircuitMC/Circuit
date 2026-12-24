// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "listener.hpp"
#include <circuit/auth/chat_key.hpp>

namespace circuit::net {

struct SessionOptions {
    std::string host{"sessionserver.mojang.com"};
    std::uint16_t port{443};
    std::chrono::milliseconds timeout{5'000};
    std::size_t max_concurrent{32};
    // An empty trust bundle selects the system roots. A custom resolver
    // returns numeric addresses and must observe the current PACE deadline.
    // The certificate is always checked against host.
    std::string trust_pem{};
    std::function<pace::task<std::vector<std::string>>(std::string)> resolve{};
};

// Supply to ListenerConfig::verify_session to enable HTTPS verification.
// All copies share a TLS context and a limit on outstanding verifications.
// Overload fails closed immediately, without queueing more login attempts.
// A supplied trust object also requires a valid player certificate
// directory. Its HTTPS origin is independent of hasJoined.
[[nodiscard]] VerifySession session_verifier(SessionOptions options = {},
    std::shared_ptr<auth::ChatTrust> directory = {}, std::optional<SessionOptions> key_service = {});

} // namespace circuit::net
