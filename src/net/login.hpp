// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "listener.hpp"
#include "../server/wire.hpp"
#include <circuit/contracts/version.hpp>
#include <string_view>

namespace circuit::net {

// The frame decoder and the two continuous cipher streams belong to the
// connection. The last plaintext packet may share a read with ciphertext.
class LoginStream {
public:
    explicit LoginStream(pace::tcp::stream& socket) : socket_(socket) {}
    void enable_encryption(std::span<const std::byte> secret);
    pace::task<std::optional<Bytes>> read() { return read_packet(socket_, decoder, in_ ? &*in_ : nullptr); }
    pace::task<void> write(const Bytes& frames);
    protocol::FrameDecoder decoder;

private:
    pace::tcp::stream& socket_;
    std::optional<auth::Cfb8> in_, out_;
};

// Immutable for one listener. Each negotiation has its own decoder and
// identity. Public-table configuration frames are shared across connections.
class Login {
public:
    Login(const contracts::VersionBundle& bundle, std::int32_t threshold, VerifySession verify);
    [[nodiscard]] std::int32_t protocol_number() const { return wire_.protocol(); }
    pace::task<std::optional<JoinRequest>> run(pace::tcp::stream& socket, protocol::FrameDecoder& handshake,
                                               std::int32_t client_protocol) const;

private:
    pace::task<std::optional<Identity>> verify_online(LoginStream& stream, const std::string& name) const;

    VerifySession verify_;
    std::optional<auth::RsaKeyPair> keys_;
    server::Wire wire_;
    std::string_view release_;
    std::int32_t threshold_;
    Bytes compression_, offer_, shared_core_, with_data_;
};

} // namespace circuit::net
