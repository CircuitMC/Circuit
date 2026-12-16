// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/net/listener.hpp"
#include "../../src/net/server.hpp"
#include "../support/check.hpp"
#include <pace/runtime/operation.hpp>
#include <pace/runtime/run.hpp>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <exception>
#include <format>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace {
using namespace circuit;
using test::require;
using protocol::Bytes;
using protocol::Writer;
using namespace std::chrono_literals;

struct FakeHost final : net::PlayHost {
    void admit(net::JoinRequest) override { ++calls; }
    void receive(net::ConnId, Bytes) override { ++calls; }
    void leave(net::ConnId) override { ++calls; }
    int calls{};
};

Bytes handshake(std::int32_t version, std::int32_t intent = 1, std::string_view address = "localhost") {
    return protocol::encode_frame(Writer().varint(0).varint(version).string(address).u16(25565).varint(intent).bytes());
}
Bytes request() { return protocol::encode_frame(Writer().varint(0).bytes()); }
Bytes ping(std::int64_t value) { return protocol::encode_frame(Writer().varint(1).i64(value).bytes()); }

pace::task<void> expect_closed(pace::tcp::stream& socket) {
    std::array<std::byte, 1> extra;
    require(co_await socket.read_some(extra) == 0, "EOF without any extra response");
}

pace::task<void> expect_reply(pace::tcp::stream& socket, Bytes expected) {
    Bytes received(expected.size());
    co_await socket.read_exact(received);
    require(received == expected, "exact reply including frame length and packet id");
}

template<class Test>
void loopback(net::ListenerConfig config, Test test_client) {
    FakeHost host;
    pace::io_context io;
    net::Listener server(io, {"127.0.0.1", 0}, host, config);
    const auto endpoint = server.local_endpoint();
    std::exception_ptr failure;
    bool timed_out = false;
    auto watchdog = io.call_after(5s, [&] { timed_out = true; io.stop(); });
    auto run = [&]() -> pace::task<void> {
        try {
            co_await test_client(io, endpoint, server);
        } catch (...) {
            failure = std::current_exception();
        }
        server.stop();
        io.stop();
    };
    server.start();
    io.spawn(run());
    io.run();
    require(!timed_out, "loopback client finished before the test watchdog");
    if (failure) std::rethrow_exception(failure);
    require(host.calls == 0, "no status or malformed connection enters play");
}
} // namespace

CIRCUIT_TEST("reactor numbers are exclusive under concurrent allocation and reusable after destruction") {
    constexpr std::size_t count = 8;
    for (const bool automatic : {false, true}) {
        std::array<std::optional<std::uint16_t>, count> owners;
        std::array<std::exception_ptr, count> failures;
        std::barrier together(count);
        std::vector<std::jthread> workers;
        for (std::size_t i = 0; i < count; ++i) {
            workers.emplace_back([&, i] {
                std::optional<net::ConnectionIds> ids;
                together.arrive_and_wait();
                try {
                    ids.emplace(automatic ? std::nullopt : std::optional<std::uint16_t>{65535});
                    owners[i] = ids->reactor();
                } catch (const std::invalid_argument&) {
                    if (automatic) failures[i] = std::current_exception();
                } catch (...) {
                    failures[i] = std::current_exception();
                }
                together.arrive_and_wait(); // retain all winners through the race
            });
        }
        workers.clear();
        std::set<std::uint16_t> unique;
        for (std::size_t i = 0; i < count; ++i) {
            if (failures[i]) std::rethrow_exception(failures[i]);
            if (owners[i]) require(unique.insert(*owners[i]).second, "exclusive reactor number");
        }
        if (automatic) require(unique.size() == count && *unique.begin() == 0 && *unique.rbegin() == count - 1,
                               "automatic numbers fill the lowest available range");
        else require(unique.size() == 1 && *unique.begin() == 65535, "one explicit owner");
    }
}

CIRCUIT_TEST("reactor number exhaustion cannot wrap onto a live owner") {
    std::vector<std::unique_ptr<net::ConnectionIds>> all;
    for (unsigned i = 0; i <= 65535; ++i)
        all.push_back(std::make_unique<net::ConnectionIds>(static_cast<std::uint16_t>(i)));
    bool exhausted = false;
    try { net::ConnectionIds extra(std::nullopt); }
    catch (const std::length_error&) { exhausted = true; }
    require(exhausted, "all numbers held");
    all.back().reset();
    require(net::ConnectionIds(std::nullopt).reactor() == 65535, "final free number found");
}

CIRCUIT_TEST("reactor ownership survives stop and rolls back failed listener construction") {
    pace::io_context io;
    FakeHost host;
    const net::ListenerConfig config{.reactor = 0};
    {
        net::Listener first(io, {}, host, config);
        net::Listener other(io, {}, host, {});
        require(first.reactor() == 0 && other.reactor() == 1, "automatic number skips explicit owner");
        for (const bool stopping : {false, true}) {
            if (stopping) first.stop();
            bool rejected = false;
            try { net::Listener duplicate(io, {}, host, config); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "stop retains the number until draining is complete");
        }
    }
    bool rejected = false;
    try { net::Listener invalid(io, {}, host, {.timeout = 0ms, .reactor = 0}); }
    catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "invalid config");
    net::Listener reused(io, {}, host, config);
    require(reused.reactor() == 0, "number released on destruction and construction failure");
}

CIRCUIT_TEST("reactor listeners exclusively bind their endpoints and recover from a busy port") {
    loopback({.reactor = 17}, [](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
        FakeHost host;
        const net::ListenerConfig config{.reactor = 18};
        const auto busy = [](auto bind) {
            try { bind(); }
            catch (const std::system_error& error) { return error.code() == std::errc::address_in_use; }
            return false;
        };
        require(busy([&] { net::Listener duplicate(io, endpoint, host, config); }), "second listener refused");
        require(busy([&] { pace::tcp::listener other(io, endpoint, {.reuse_port = true}); }),
                "a foreign reuse-port listener cannot share the endpoint");
        auto socket = co_await pace::tcp::connect(endpoint);
        const auto probe = Writer().raw(handshake(772)).raw(ping(72)).take();
        co_await socket.write_all(probe);
        co_await expect_reply(socket, ping(72));
        co_await expect_closed(socket);
        server.stop();
        net::Listener replacement(io, endpoint, host, config);
        require(replacement.local_endpoint().port == endpoint.port, "released port and rolled-back number");
    });
}

CIRCUIT_TEST("status advertises the configured release and echoes a signed ping on both versions") {
    for (const auto version : {769, 772}) {
        const auto release = version == 769 ? "1.21.4" : "1.21.8";
        net::ListenerConfig config{.version = std::format("java-{}", release), .motd = "A \"server\"\n\\\x01", .max_players = 42};
        loopback(config, [&](pace::io_context& io, auto endpoint, net::Listener&) -> pace::task<void> {
            auto socket = co_await pace::tcp::connect(endpoint);
            auto hello = handshake(version);
            co_await socket.write_all(std::span(hello).first(1));
            co_await io.yield();
            const auto rest = Writer().raw(std::span(hello).subspan(1)).raw(request()).take();
            co_await socket.write_all(rest);
            const auto json = std::format(
                R"({{"version":{{"name":"{}","protocol":{}}},"players":{{"max":42,"online":0,"sample":[]}},)"
                R"("description":{{"text":"A \"server\"\n\\\u0001"}},"enforcesSecureChat":false}})", release, version);
            co_await expect_reply(socket, protocol::encode_frame(Writer().varint(0).string(json).bytes()));
            const auto echo = ping(-0x102030405060708LL);
            co_await socket.write_all(echo);
            co_await expect_reply(socket, echo);
            co_await expect_closed(socket);
        });
    }
}

CIRCUIT_TEST("status reports the published player count independently of concurrent probe connections") {
    for (const auto version : {769, 772}) {
        const auto release = version == 769 ? "1.21.4" : "1.21.8";
        auto count = std::make_shared<std::atomic_uint32_t>(0);
        net::ListenerConfig config{.version = std::format("java-{}", release), .max_players = 128, .online_players = count};
        loopback(config, [&](pace::io_context& io, auto endpoint, net::Listener&) -> pace::task<void> {
            const auto probe = Writer().raw(handshake(-1)).raw(request()).take();
            auto stalled = co_await pace::tcp::connect(endpoint);
            co_await stalled.write_all(handshake(version));
            for (auto online : {0u, 1u, 2u, 1u, 0u, 128u, 128u, 9u}) {
                count->store(online, std::memory_order_relaxed);
                auto socket = co_await pace::tcp::connect(endpoint);
                co_await socket.write_all(probe);
                const auto json = std::format(
                    R"({{"version":{{"name":"{}","protocol":{}}},"players":{{"max":128,"online":{},"sample":[]}},)"
                    R"("description":{{"text":"A Circuit server"}},"enforcesSecureChat":false}})", release, version, online);
                co_await expect_reply(socket, protocol::encode_frame(Writer().varint(0).string(json).bytes()));
                co_await io.yield();
            }
            const auto echo = ping(51);
            co_await stalled.write_all(echo);
            co_await expect_reply(stalled, echo);
            co_await expect_closed(stalled);
        });
    }
}

CIRCUIT_TEST("status listeners on separate reactors publish the same simulation population") {
    auto count = std::make_shared<std::atomic_uint32_t>(0);
    net::ListenerConfig config{.version = "java-1.21.8", .max_players = 42, .online_players = count};
    net::BoundedInbox inbox;
    net::Server server(std::vector<pace::tcp::endpoint>(2), inbox, config);
    server.start();
    pace::run(pace::with_deadline(pace::deadline::after(8s), [&](pace::io_context&) -> pace::task<void> {
        const auto probe = Writer().raw(handshake(772)).raw(request()).take();
        for (auto online : {0u, 11u, 1u, 0u}) {
            count->store(online, std::memory_order_relaxed);
            for (const auto& endpoint : server.endpoints()) {
                auto socket = co_await pace::tcp::connect(endpoint);
                co_await socket.write_all(probe);
                protocol::FrameDecoder decoder;
                const auto bytes = co_await net::read_packet(socket, decoder);
                require(bytes.has_value(), "received a status frame");
                auto frame = protocol::open_packet(*bytes);
                require(frame && frame->id == 0, "status reply");
                const auto json = frame->fields.string(32767);
                require(json && !frame->fields.remaining() &&
                        json->contains(std::format(R"("players":{{"max":42,"online":{},)", online)), "global player count");
            }
        }
    }));
    server.stop();
    require(!inbox.pending(), "probes do not create player sessions");
}

CIRCUIT_TEST("status reserves the longest online count at startup after escaping the MOTD") {
    for (const auto release : {"1.21.4", "1.21.8"}) {
        const auto protocol_id = std::string_view(release) == "1.21.4" ? 769 : 772;
        const auto json = std::format(
            R"({{"version":{{"name":"{}","protocol":{}}},"players":{{"max":10,"online":4294967295,"sample":[]}},)"
            R"("description":{{"text":"\n"}},"enforcesSecureChat":false}})", release, protocol_id);
        net::ListenerConfig config{.version = std::format("java-{}", release), .motd = "\n", .max_players = 10,
                                   .online_players = std::make_shared<std::atomic_uint32_t>(0)};
        config.motd.append(protocol::max_string_units - json.size(), 'x');
        pace::io_context io;
        FakeHost host;
        { net::Listener fits(io, {"127.0.0.1", 0}, host, config); }
        config.motd += 'x';
        bool rejected = false;
        try { net::Listener oversized(io, {"127.0.0.1", 0}, host, config); }
        catch (const std::length_error&) { rejected = true; }
        require(rejected, "reject a status that can overflow once the count grows");
        config.online_players.reset();
        net::Listener fixed(io, {"127.0.0.1", 0}, host, config);
    }
}

CIRCUIT_TEST("a stalled handshake does not block direct ping and stopping closes the stalled connection") {
    loopback({}, [](pace::io_context&, auto endpoint, net::Listener& server) -> pace::task<void> {
        auto stalled = co_await pace::tcp::connect(endpoint);
        const auto prefix = Writer().u8(6).take();
        co_await stalled.write_all(prefix);
        auto other = co_await pace::tcp::connect(endpoint);
        const auto probe = Writer().raw(handshake(-1)).raw(ping(123456789)).take();
        co_await other.write_all(probe);
        co_await expect_reply(other, ping(123456789));
        co_await expect_closed(other);
        server.stop();
        co_await expect_closed(stalled);
    });
}

CIRCUIT_TEST("status rejects invalid states and malformed fields without disturbing the next connection") {
    loopback({}, [](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
        const auto hello = handshake(772);
        const auto extra = protocol::encode_frame(Writer().varint(0).varint(772).string("localhost").u16(25565).varint(1).u8(1).bytes());
        const std::array invalid{
            request(), ping(7), handshake(772, 0), handshake(772, 4), handshake(772, 1, std::string(256, 'a')), extra,
            Writer().raw(hello).raw(protocol::encode_frame(Writer().varint(2).bytes())).take(),
            Writer().raw(hello).raw(protocol::encode_frame(Writer().varint(0).u8(1).bytes())).take(),
            Writer().raw(hello).raw(protocol::encode_frame(Writer().varint(1).i32(12).bytes())).take(),
            Writer().raw(hello).raw(protocol::encode_frame(Writer().varint(1).i64(12).u8(1).bytes())).take(),
        };
        for (const auto& bytes : invalid) {
            auto socket = co_await pace::tcp::connect(endpoint);
            co_await socket.write_all(bytes);
            co_await expect_closed(socket);
        }
        auto socket = co_await pace::tcp::connect(endpoint);
        const auto probe = Writer().raw(hello).raw(ping(9)).take();
        co_await socket.write_all(probe);
        co_await expect_reply(socket, ping(9));
        co_await expect_closed(socket);
    });
}

CIRCUIT_TEST("invalid lengths close before the client has sent a body") {
    loopback({}, [](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
        const std::array invalid{Writer().varint(0).take(), Writer().varint(2097152).take(), Writer().varint(1025).take(),
                                 Writer().u8(0x81).u8(0x80).u8(0x80).u8(0).u8(0).take()};
        for (const auto& bytes : invalid) {
            auto socket = co_await pace::tcp::connect(endpoint);
            co_await socket.write_all(bytes);
            co_await expect_closed(socket);
        }
    });
}

CIRCUIT_TEST("connection limit counts idle and status sockets before reading and recovers after refusal") {
    pace::io_context context;
    FakeHost host;
    bool rejected = false;
    try { net::Listener invalid(context, {}, host, {.max_connections = 0}); }
    catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "zero connection limit rejected");

    loopback({.max_connections = 2}, [](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
        auto idle = co_await pace::tcp::connect(endpoint);
        auto status = co_await pace::tcp::connect(endpoint);
        const auto probe = Writer().raw(handshake(772)).raw(request()).take();
        co_await status.write_all(probe);
        protocol::FrameDecoder decoder;
        const auto response = co_await net::read_packet(status, decoder);
        require(response.has_value(), "status admitted alongside idle socket");
        auto excess = co_await pace::tcp::connect(endpoint);
        co_await expect_closed(excess); // no client bytes sent, well before the 30-second deadline

        co_await idle.close_gracefully();
        auto replacement = co_await pace::tcp::connect(endpoint);
        const auto echo = Writer().raw(handshake(769)).raw(ping(17)).take();
        co_await replacement.write_all(echo);
        co_await expect_reply(replacement, ping(17));
        co_await expect_closed(replacement);
        const auto last = ping(18);
        co_await status.write_all(last);
        co_await expect_reply(status, last);
        co_await expect_closed(status);
    });
}

CIRCUIT_TEST("connection limit releases timed out handshakes") {
    loopback({.timeout = 100ms, .max_connections = 1},
             [](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
        auto idle = co_await pace::tcp::connect(endpoint);
        co_await expect_closed(idle);
        auto replacement = co_await pace::tcp::connect(endpoint);
        const auto echo = Writer().raw(handshake(772)).raw(ping(23)).take();
        co_await replacement.write_all(echo);
        co_await expect_reply(replacement, ping(23));
    });
}

CIRCUIT_TEST("a partial frame times out both before and after the handshake") {
    loopback({.timeout = 50ms}, [](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
        for (const bool handshaken : {false, true}) {
            const auto start = std::chrono::steady_clock::now();
            auto socket = co_await pace::tcp::connect(endpoint);
            Writer bytes;
            if (handshaken) bytes.raw(handshake(772));
            bytes.u8(2).u8(1);
            co_await socket.write_all(bytes.bytes());
            co_await expect_closed(socket);
            require(std::chrono::steady_clock::now() - start >= 45ms, "did not reject a partial frame immediately");
        }
    });
}

CIRCUIT_TEST("additional input does not renew the connection deadline") {
    loopback({.timeout = 800ms}, [](pace::io_context& io, auto endpoint, net::Listener&) -> pace::task<void> {
        auto socket = co_await pace::tcp::connect(endpoint);
        const auto probe = Writer().raw(handshake(772)).raw(request()).take();
        co_await socket.write_all(probe);
        protocol::FrameDecoder decoder;
        const auto response = co_await net::read_packet(socket, decoder);
        require(response.has_value(), "the handshake and status request completed");
        // Spend half the original budget before starting an incomplete ping.
        // A fresh timeout would keep the connection open for another 800 ms.
        co_await io.sleep_for(400ms);
        const auto progress = std::chrono::steady_clock::now();
        const auto incomplete = Writer().u8(9).u8(1).take();
        co_await socket.write_all(incomplete);
        co_await expect_closed(socket);
        require(std::chrono::steady_clock::now() - progress < 650ms, "bounded by the original deadline");
    });
}

CIRCUIT_TEST("starting twice keeps a single accept operation and stop is idempotent") {
    loopback({}, [](pace::io_context&, auto endpoint, net::Listener& server) -> pace::task<void> {
        server.start();
        auto socket = co_await pace::tcp::connect(endpoint);
        const auto probe = Writer().raw(handshake(772)).raw(ping(17)).take();
        co_await socket.write_all(probe);
        co_await expect_reply(socket, ping(17));
        co_await expect_closed(socket);
        server.stop();
        server.stop();
    });
}

CIRCUIT_TEST("a listener stopped before the reactor starts stays closed") {
    FakeHost host;
    pace::io_context io;
    net::Listener server(io, {"127.0.0.1", 0}, host, {});
    const auto endpoint = server.local_endpoint();
    server.start();
    server.stop();
    server.start();
    auto check = [&]() -> pace::task<void> {
        try {
            auto unexpected = co_await pace::tcp::connect(endpoint);
            throw std::runtime_error("connected after stop");
        } catch (const std::system_error& e) {
            require(e.code() == std::errc::connection_refused, "closed port refused connection");
        }
        io.stop();
    };
    bool timed_out = false;
    auto watchdog = io.call_after(5s, [&] { timed_out = true; io.stop(); });
    io.spawn(check());
    io.run();
    require(!timed_out, "stop-before-run check completed");
}

CIRCUIT_TEST("the listener keeps accepting across batches after clients abandon a frame") {
    loopback({}, [](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
        const auto prefix = Writer().u8(6).take();
        for (int i = 0; i < 40; ++i) {
            auto socket = co_await pace::tcp::connect(endpoint);
            co_await socket.write_all(prefix);
            socket.close();
        }
        auto socket = co_await pace::tcp::connect(endpoint);
        const auto probe = Writer().raw(handshake(769)).raw(ping(41)).take();
        co_await socket.write_all(probe);
        co_await expect_reply(socket, ping(41));
        co_await expect_closed(socket);
    });
}

CIRCUIT_TEST("a repeated status request yields only one reply") {
    loopback({}, [](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
        auto socket = co_await pace::tcp::connect(endpoint);
        const auto probe = Writer().raw(handshake(-1)).raw(request()).raw(request()).take();
        co_await socket.write_all(probe);
        protocol::FrameDecoder decoder;
        const auto reply = co_await net::read_packet(socket, decoder);
        require(decoder.buffered() == 0 && reply && protocol::open_packet(*reply).value().id == 0, "a status response");
        co_await expect_closed(socket);
    });
}

CIRCUIT_TEST("the connection reader applies the decompressed limit only after compression is enabled") {
    // Keep the handshake and status in the uncompressed protocol. Exercise
    // the same reader across a threshold change with frames already in flight.
    pace::run(pace::with_deadline(pace::deadline::after(5s), [](pace::io_context& io) -> pace::task<void> {
        auto listener = pace::tcp::listen(io, {"127.0.0.1", 0});
        auto client = co_await pace::tcp::connect(listener.local_endpoint());
        auto socket = co_await listener.accept();
        protocol::FrameDecoder decoder({.max_uncompressed = 64});
        const Bytes exact(64, std::byte{7}), oversized(65, std::byte{8});
        const auto stream = Writer().raw(protocol::encode_frame(oversized))
                                    .raw(protocol::encode_frame(exact, 8)).raw(protocol::encode_frame(oversized, 8)).take();
        co_await client.write_all(stream);
        require(co_await net::read_packet(socket, decoder) == oversized, "compression is off");
        decoder.set_compression(8);
        require(co_await net::read_packet(socket, decoder) == exact, "exactly at the limit");
        require(!co_await net::read_packet(socket, decoder), "above the decompressed limit");
    }));
}
