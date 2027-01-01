// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "listener.hpp"
#include "../server/wire.hpp"
#include <circuit/contracts/version.hpp>
#include <string>
#include <string_view>
#include <utility>

namespace circuit::net {

// The frame decoder and the two continuous cipher streams belong to the
// connection. The last plaintext packet may share a read with ciphertext.
class PacketStream {
public:
    explicit PacketStream(pace::tcp::stream socket) : socket_(std::move(socket)) {}
    pace::tcp::stream& socket() { return socket_; }
    void enable_encryption(std::span<const std::byte> secret);
    pace::task<std::optional<Bytes>> read() { return read_packet(socket_, decoder, in_ ? &*in_ : nullptr); }
    pace::task<void> write(const Bytes& frames);
    protocol::FrameDecoder decoder;

private:
    pace::tcp::stream socket_;
    std::optional<auth::Cfb8> in_, out_;
};

// Immutable for one listener. Each negotiation has its own decoder and
// identity. Registry and tag frames are shared across connections.
class Login {
public:
    Login(const contracts::VersionBundle& bundle, const ListenerConfig& config);
    [[nodiscard]] std::int32_t protocol_number() const { return wire_.protocol(); }
    // From the name to the acknowledged login.
    pace::task<std::optional<JoinRequest>> run(PacketStream& stream, protocol::FrameDecoder& handshake,
                                               std::int32_t client_protocol, bool transfer) const;
    // The configuration takes as long as the player needs to answer, for
    // instance to a resource pack. A silent client is asked every 15 seconds
    // whether it is still there and leaves without an answer to the last one.
    pace::task<std::optional<JoinRequest>> configure(PacketStream& stream, JoinRequest join) const;

private:
    pace::task<std::optional<Identity>> verify_online(PacketStream& stream, const std::string& name) const;

    VerifySession verify_;
    std::optional<auth::RsaKeyPair> keys_;
    server::Wire wire_;
    std::string_view release_;
    std::string experiment_;
    std::int32_t threshold_;
    std::shared_ptr<const std::atomic_uint32_t> online_;
    std::uint32_t capacity_;
    std::chrono::milliseconds question_interval_;
    bool accepts_transfers_;
    bool local_operators_;
    std::shared_ptr<const server::access::Book> access_;
    struct Configuration {
        Bytes frames;
        RegistryLayout layout{RegistryLayout::standard};
    };
    Bytes full_, compression_, offer_;
    // With a resource pack, finish is held until a terminal disposition.
    // Only a mandatory pack has a precomputed decline response.
    Bytes resource_finish_, resource_declined_;
    Configuration shared_core_, with_data_;
};

} // namespace circuit::net
