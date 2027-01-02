// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "connection_ids.hpp"
#include "resource_pack.hpp"
#include <circuit/auth.hpp>
#include <circuit/auth/crypto.hpp>
#include <circuit/net/link.hpp>
#include <circuit/protocol/framing.hpp>
#include <pace/net/tcp.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <system_error>

namespace circuit::server { struct ServerData; namespace access { class Book; } }

namespace circuit::net {

class BoundedInbox;
class Login;
class PacketStream;
class Output;

// The provider is awaited under the connection's existing deadline and
// cancellation token. The request is valid until that operation completes.
using VerifySession = std::function<pace::task<std::expected<Identity, auth::error>>(const auth::login_request&)>;

// One immutable snapshot per publication. Each status request can retain
// a single load across concurrent updates from the simulation.
using PlayerListingSource = std::atomic<std::shared_ptr<const PlayerListing>>;

struct ListenerConfig {
    std::string version{"java-1.21.8"};
    std::string motd{"A Circuit server"};
    std::string favicon{}; // a data URI for the status; empty for no picture
    std::uint32_t max_players{20};
    std::chrono::milliseconds timeout{30'000}; // from accept to the end of the login; then the silence allowed in the configuration
    bool offline_login{}; // explicit opt-in, incompatible with online verification
    std::int32_t compression_threshold{256}; // negative disables compression
    VerifySession verify_session{}; // enables online login, otherwise status only unless offline_login
    bool play_input{}; // keep admitted connections open for play input and output
    std::size_t max_queued_bytes{16 * 1024 * 1024}; // per peer, including an outstanding write
    std::size_t max_staged_bytes{64 * 1024 * 1024}; // per producer, before flush
    std::chrono::milliseconds write_timeout{5'000}; // each write and the final drain after kick
    // Request an exclusive process-wide number or take the first available.
    std::optional<std::uint16_t> reactor{};
    // Per listener, including status, login, configuration and play.
    std::size_t max_connections{256};
    // Connections of one address (IPv6: one /64 network) that have not joined
    // yet, once half of max_connections is in use. Zero disables the limit.
    std::size_t max_waiting_per_address{};
    // Data loaded for this version, shared with simulation and view.
    // Omit it to use the bundle's public tables alone.
    std::shared_ptr<const server::ServerData> data{};
    // Published by the simulation after processing input and publishing updates.
    std::shared_ptr<const std::atomic_uint32_t> online_players{};
    // Optional status data. Admission continues to use online_players.
    std::shared_ptr<const PlayerListingSource> player_listing{};
    // Independent of the server data packs selected during configuration.
    std::optional<ResourcePackOffer> resource_pack{};
    // False closes a status request without a reply.
    bool status{true};
    // Average packets per second above which a player leaves. Zero disables it.
    std::uint32_t rate_limit{};
    bool accepts_transfers{};
    bool secure_chat{};
    std::shared_ptr<const server::access::Book> access{};
    bool local_operators{}; // offline login on a loopback listener
    std::string bug_report_link{};
    std::optional<std::uint16_t> query_port{};
    std::string query_map{"world"};
};

// Whether an accept error means that the listening socket itself is unusable.
[[nodiscard]] bool ends_accepting(const std::error_code&);
// The part of a numeric address that one client can be expected to hold: an
// IPv4 address, or the /64 network of an IPv6 address.
[[nodiscard]] std::string address_group(const std::string& address);

// Start and stop on the owning reactor. Both calls are idempotent and
// stop is final. The listener and its play host must outlive io.run().
class Listener {
public:
    Listener(pace::io_context& io, pace::tcp::endpoint endpoint, PlayHost& host, const ListenerConfig& config);
    ~Listener();
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;
    [[nodiscard]] std::uint16_t reactor() const { return ids_.reactor(); }
    [[nodiscard]] pace::tcp::endpoint local_endpoint() const { return listener_.local_endpoint(); }
    // One producer per calling thread. Flush orders all producers for
    // this listener. A full staging area is flushed early. Exceeding a peer's
    // queue limit, or a packet too large for any frame, closes that
    // connection on flush.
    [[nodiscard]] std::unique_ptr<Outbox> outbox() const;
    void start();
    void stop();
    // On the owning loop, give already-admitted clients a final disconnect.
    pace::task<void> shutdown();

private:
    void end_accept();
    pace::task<void> accept();
    struct Permit;
    struct Waiting;
    pace::task<void> connection(Permit permit, Waiting waiting, pace::tcp::stream socket, pace::deadline deadline);
    pace::task<std::optional<JoinRequest>> negotiate(PacketStream& stream);
    struct Session;
    pace::task<void> play(std::shared_ptr<Session> session);
    pace::task<void> write(std::shared_ptr<Session> session);
    void finish(Session& session);
    // The mean moves a quarter of the way to each second's count.
    struct PacketRate {
        std::chrono::steady_clock::time_point since{std::chrono::steady_clock::now()};
        double mean{};
        std::uint32_t count{};
        [[nodiscard]] double received(std::chrono::steady_clock::time_point now);
    };
    pace::task<bool> read_batch(PacketStream& stream, ConnId id, PacketRate& rate);

    std::shared_ptr<const Bytes> status_response();

    ConnectionIds ids_;
    pace::tcp::listener listener_;
    pace::cancellation_source accepting_, stopping_;
    pace::io_context::timer_handle retry_;
    bool started_{};
    PlayHost& host_;
    BoundedInbox* inbox_;
    std::unique_ptr<Login> login_;
    std::shared_ptr<Output> output_;
    const std::size_t capacity_;
    std::size_t available_;
    const std::size_t waiting_limit_;
    std::map<std::string, std::size_t> waiting_;
    std::chrono::milliseconds timeout_;
    bool status_;
    std::uint32_t rate_limit_;
    std::int32_t intention_, request_, ping_, pong_;
    std::int32_t response_id_;
    std::string before_online_, after_online_;
    std::string game_version_, motd_;
    std::uint32_t max_players_{};
    [[nodiscard]] Bytes legacy_response(bool modern) const;
    std::shared_ptr<const std::atomic_uint32_t> online_players_;
    std::shared_ptr<const PlayerListingSource> player_listing_;
    std::shared_ptr<const PlayerListing> last_listing_;
    std::uint32_t last_online_{};
    std::shared_ptr<const Bytes> response_;
};

// Keeps unread input in the decoder across packet and compression boundaries.
// EOF and malformed or oversized frames both end the connection.
pace::task<std::optional<Bytes>> read_packet(pace::tcp::stream& socket, protocol::FrameDecoder& decoder,
                                             auth::Cfb8* decrypt = nullptr);

} // namespace circuit::net
