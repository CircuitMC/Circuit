// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth.hpp>
#include <circuit/auth/crypto.hpp>
#include <circuit/net/link.hpp>
#include <circuit/protocol/framing.hpp>
#include <pace/tcp.hpp>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace circuit::net {

class BoundedInbox;
class Login;
class PacketStream;

// The provider is awaited under the connection's existing deadline and
// cancellation token. The request is valid until that operation completes.
using VerifySession = std::function<pace::task<std::expected<Identity, auth::error>>(const auth::login_request&)>;

struct ListenerConfig {
    std::string version{"java-1.21.8"};
    std::string motd{"A Circuit server"};
    std::uint32_t max_players{20};
    std::chrono::milliseconds timeout{30'000}; // absolute deadline from accept through configuration
    bool offline_login{}; // explicit opt-in, incompatible with online verification
    std::int32_t compression_threshold{256}; // negative disables compression
    VerifySession verify_session{}; // enables online login, otherwise status only unless offline_login
    bool play_input{}; // keep admitted connections open and forward raw play packets
};

// Start and stop on the owning reactor. Both calls are idempotent and
// stop is final. The listener and its play host must outlive io.run().
class Listener {
public:
    Listener(pace::io_context& io, pace::tcp::endpoint endpoint, PlayHost& host, const ListenerConfig& config);
    ~Listener();
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;
    [[nodiscard]] pace::tcp::endpoint local_endpoint() const { return listener_.local_endpoint(); }
    void start();
    void stop();

private:
    pace::task<void> accept();
    pace::task<void> connection(pace::tcp::stream socket, pace::deadline deadline);
    pace::task<std::optional<JoinRequest>> negotiate(PacketStream& stream);
    class ConnectionPeer;
    pace::task<void> play(PacketStream stream, std::shared_ptr<ConnectionPeer> peer);
    pace::task<bool> read_batch(PacketStream& stream, ConnId id);

    pace::tcp::listener listener_;
    pace::cancellation_source stopping_;
    bool started_{};
    PlayHost& host_;
    BoundedInbox* inbox_;
    std::unique_ptr<Login> login_;
    bool play_input_;
    std::uint32_t next_slot_{1};
    std::vector<ConnId> free_slots_;
    std::chrono::milliseconds timeout_;
    std::int32_t intention_, request_, ping_, pong_;
    Bytes response_;
};

// Keeps unread input in the decoder across packet and compression boundaries.
// EOF and malformed or oversized frames both end the connection.
pace::task<std::optional<Bytes>> read_packet(pace::tcp::stream& socket, protocol::FrameDecoder& decoder,
                                             auth::Cfb8* decrypt = nullptr);

} // namespace circuit::net
