// SPDX-License-Identifier: AGPL-3.0-only
#include "listener.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/protocol/packets.hpp>
#include <pace/operation.hpp>
#include <array>
#include <format>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

namespace circuit::net {
namespace {
using protocol::Bound;
using protocol::State;
using protocol::Writer;

std::string escape_motd(std::string_view text) {
    std::string out;
    for (const auto c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) out += std::format("\\u{:04x}", static_cast<unsigned>(c));
            else out += c;
        }
    }
    return out;
}
} // namespace

Listener::Listener(pace::io_context& io, pace::tcp::endpoint endpoint, PlayHost& host, const ListenerConfig& config)
    : listener_(io, std::move(endpoint)), host_(host), timeout_(config.timeout) {
    const auto bundle = contracts::BundleRegistry::find(config.version);
    const auto* ids = bundle ? protocol::PacketIds::for_protocol((*bundle)->protocol) : nullptr;
    if (!ids) throw std::invalid_argument("no packet table for " + config.version);
    if (timeout_.count() <= 0) throw std::invalid_argument("connection timeout must be positive");
    intention_ = ids->id(State::handshaking, Bound::serverbound, "intention");
    request_ = ids->id(State::status, Bound::serverbound, "status_request");
    ping_ = ids->id(State::status, Bound::serverbound, "ping_request");
    pong_ = ids->id(State::status, Bound::clientbound, "pong_response");
    const auto response = ids->id(State::status, Bound::clientbound, "status_response");
    const auto json = std::format(
        R"({{"version":{{"name":"{}","protocol":{}}},"players":{{"max":{},"online":0,"sample":[]}},)"
        R"("description":{{"text":"{}"}},"enforcesSecureChat":false}})",
        (*bundle)->game_version, ids->protocol(), config.max_players, escape_motd(config.motd));
    response_ = protocol::encode_frame(Writer().varint(response).string(json).bytes());
}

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
    try {
        co_await pace::with_options(status(socket), {.cancellation = stopping_.token(), .deadline = deadline});
    } catch (const std::system_error&) {
        // Read/write failure, deadline or shutdown affects only this client.
    }
}

pace::task<std::optional<Bytes>> read_packet(pace::tcp::stream& socket, protocol::FrameDecoder& decoder) {
    std::array<std::byte, 1024> buffer;
    // Every successful read advances by at least one byte. No legal frame
    // needs more reads than its body plus a three-byte length prefix.
    auto next = decoder.next();
    constexpr auto max_reads = protocol::FrameLimits{}.max_frame + 3;
    for (std::size_t reads = 0; next && !*next && reads < max_reads; ++reads) {
        if (reads && reads % 16 == 0) co_await socket.context().yield();
        const auto count = co_await socket.read_some(buffer);
        if (count == 0 || !decoder.feed(std::span(buffer).first(count))) co_return std::nullopt;
        next = decoder.next();
    }
    if (!next) co_return std::nullopt;
    co_return std::move(*next);
}

pace::task<void> Listener::status(pace::tcp::stream& socket) {
    // A 255-unit address takes at most 765 bytes. Leave room for the packet
    // id, protocol number, length, port and intention, even if overencoded.
    protocol::FrameDecoder decoder({.max_frame = 1024, .max_buffered = 4096});
    auto hello = co_await read_packet(socket, decoder);
    if (!hello) co_return;
    auto handshake = protocol::open_packet(*hello);
    if (!handshake || handshake->id != intention_) co_return;
    auto& fields = handshake->fields;
    // A status probe can use a different protocol number (including -1).
    if (!fields.varint() || !fields.string(255) || !fields.u16()) co_return;
    const auto intent = fields.varint();
    if (!intent || fields.remaining() || *intent != 1) co_return; // login and transfer are not served yet

    // One optional status request, then a ping. A ping can also arrive
    // directly after the handshake.
    for (unsigned step = 0; step < 2; ++step) {
        auto packet = co_await read_packet(socket, decoder);
        if (!packet) co_return;
        auto view = protocol::open_packet(*packet);
        if (!view) co_return;
        if (step == 0 && view->id == request_ && !view->fields.remaining()) {
            co_await socket.write_all(response_);
            continue;
        }
        if (view->id != ping_) co_return;
        const auto value = view->fields.i64();
        if (!value || view->fields.remaining()) co_return;
        const auto reply = protocol::encode_frame(Writer().varint(pong_).i64(*value).bytes());
        co_await socket.write_all(reply);
        co_await socket.close_gracefully();
        co_return;
    }
}

} // namespace circuit::net
