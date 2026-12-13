// SPDX-License-Identifier: AGPL-3.0-only
#include "listener.hpp"
#include "login.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/protocol/packets.hpp>
#include <pace/operation.hpp>
#include <array>
#include <atomic>
#include <format>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace circuit::net {
namespace {
using protocol::Bound;
using protocol::State;
using protocol::Writer;

// No slot reuse or outgoing play queue until play transport is attached.
class ConnectionPeer final : public Peer {
public:
    ConnectionPeer(ConnId id, std::int32_t protocol) : id_(id), protocol_(protocol) {}
    ConnId id() const override { return id_; }
    std::int32_t protocol() const override { return protocol_; }
    bool closed() const override { return closed_.load(); }
    std::size_t queued_bytes() const override { return 0; }
    void close() { closed_.store(true); }

private:
    ConnId id_;
    std::int32_t protocol_;
    std::atomic<bool> closed_{};
};
} // namespace

Listener::Listener(pace::io_context& io, pace::tcp::endpoint endpoint, PlayHost& host, const ListenerConfig& config)
    : listener_(io, std::move(endpoint)), host_(host), timeout_(config.timeout) {
    const auto bundle = contracts::BundleRegistry::find(config.version);
    const auto* ids = bundle ? protocol::PacketIds::for_protocol((*bundle)->protocol) : nullptr;
    if (!ids) throw std::invalid_argument("no packet table for " + config.version);
    if (timeout_.count() <= 0) throw std::invalid_argument("connection timeout must be positive");
    if (config.offline_login && config.verify_session) throw std::invalid_argument("conflicting login modes");
    if (config.offline_login || config.verify_session)
        login_ = std::make_unique<Login>(**bundle, config.compression_threshold, config.verify_session);
    intention_ = ids->id(State::handshaking, Bound::serverbound, "intention");
    request_ = ids->id(State::status, Bound::serverbound, "status_request");
    ping_ = ids->id(State::status, Bound::serverbound, "ping_request");
    pong_ = ids->id(State::status, Bound::clientbound, "pong_response");
    const auto response = ids->id(State::status, Bound::clientbound, "status_response");
    const auto json = std::format(
        R"({{"version":{{"name":"{}","protocol":{}}},"players":{{"max":{},"online":0,"sample":[]}},)"
        R"("description":{{"text":"{}"}},"enforcesSecureChat":false}})",
        (*bundle)->game_version, ids->protocol(), config.max_players, server::json_escape(config.motd));
    response_ = protocol::encode_frame(Writer().varint(response).string(json).bytes());
}

Listener::~Listener() = default;

void Listener::start() {
    if (started_ || stopping_.token().stop_requested()) return;
    listener_.context().spawn(accept());
    started_ = true;
}

void Listener::stop() {
    if (stopping_.request_cancellation()) listener_.close();
}

pace::task<void> Listener::accept() {
    auto& io = listener_.context();
    try {
        // Bound synchronous completions on a busy listener. A fresh root
        // gives other ready tasks a turn and bounds stack use on GCC 13.
        for (unsigned i = 0; i < 32 && !stopping_.token().stop_requested(); ++i) {
            auto socket = co_await listener_.accept();
            io.spawn(connection(std::move(socket), pace::deadline::after(timeout_)));
        }
        if (!stopping_.token().stop_requested()) io.spawn(accept());
    } catch (const std::system_error&) {
        if (!stopping_.token().stop_requested() && !io.stopped()) throw;
    }
}

pace::task<void> Listener::connection(pace::tcp::stream socket, pace::deadline deadline) {
    std::optional<JoinRequest> request;
    try {
        request = co_await pace::with_options(negotiate(socket), {.cancellation = stopping_.token(), .deadline = deadline});
    } catch (const std::system_error&) {
        // Read/write failure, deadline or shutdown affects only this client.
        co_return;
    }
    if (!request || !next_slot_) co_return;
    const auto peer = std::make_shared<ConnectionPeer>(ConnId{0, next_slot_++, 1}, login_->protocol_number());
    request->peer = peer;
    host_.admit(std::move(*request));
    // This listener currently ends at the handoff. No play packets are
    // fabricated while the play transport and outbox are absent.
    socket.close();
    peer->close();
    host_.leave(peer->id());
}

pace::task<std::optional<Bytes>> read_packet(pace::tcp::stream& socket, protocol::FrameDecoder& decoder, auth::Cfb8* decrypt) {
    std::array<std::byte, 1024> buffer;
    // Every successful read advances by at least one byte. No legal frame
    // needs more reads than its body plus a three-byte length prefix.
    auto next = decoder.next();
    constexpr auto max_reads = protocol::FrameLimits{}.max_frame + 3;
    for (std::size_t reads = 0; next && !*next && reads < max_reads; ++reads) {
        if (reads && reads % 16 == 0) co_await socket.context().yield();
        const auto count = co_await socket.read_some(buffer);
        if (count == 0) co_return std::nullopt;
        const auto input = std::span(buffer).first(count);
        if (decrypt) decrypt->apply(input);
        if (!decoder.feed(input)) co_return std::nullopt;
        next = decoder.next();
    }
    if (!next) co_return std::nullopt;
    co_return std::move(*next);
}

pace::task<std::optional<JoinRequest>> Listener::negotiate(pace::tcp::stream& socket) {
    // A 255-unit address takes at most 765 bytes. Leave room for the packet
    // id, protocol number, length, port and intention, even if overencoded.
    protocol::FrameDecoder decoder({.max_frame = 1024, .max_buffered = 4096});
    auto hello = co_await read_packet(socket, decoder);
    if (!hello) co_return std::nullopt;
    auto handshake = protocol::open_packet(*hello);
    if (!handshake || handshake->id != intention_) co_return std::nullopt;
    auto& fields = handshake->fields;
    // A status probe can use a different protocol number (including -1).
    const auto version = fields.varint();
    if (!version || !fields.string(255) || !fields.u16()) co_return std::nullopt;
    const auto intent = fields.varint();
    if (!intent || fields.remaining()) co_return std::nullopt;
    if (login_ && (*intent == 2 || *intent == 3)) co_return co_await login_->run(socket, decoder, *version);
    if (*intent != 1) co_return std::nullopt;

    // One optional status request, then a ping. A ping can also arrive
    // directly after the handshake.
    for (unsigned step = 0; step < 2; ++step) {
        auto packet = co_await read_packet(socket, decoder);
        if (!packet) co_return std::nullopt;
        auto view = protocol::open_packet(*packet);
        if (!view) co_return std::nullopt;
        if (step == 0 && view->id == request_ && !view->fields.remaining()) {
            co_await socket.write_all(response_);
            continue;
        }
        if (view->id != ping_) co_return std::nullopt;
        const auto value = view->fields.i64();
        if (!value || view->fields.remaining()) co_return std::nullopt;
        const auto reply = protocol::encode_frame(Writer().varint(pong_).i64(*value).bytes());
        co_await socket.write_all(reply);
        co_await socket.close_gracefully();
        co_return std::nullopt;
    }
    co_return std::nullopt;
}

} // namespace circuit::net
