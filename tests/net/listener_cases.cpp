// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/net/listener.hpp"
#include "../../src/net/server.hpp"
#include "../../src/server/server_icon.hpp"
#include "../support/check.hpp"
#include <pace/runtime/operation.hpp>
#include <pace/runtime/run.hpp>
#include <arpa/inet.h>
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
#include <utility>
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
    auto watchdog = io.call_after(30s, [&] { timed_out = true; io.stop(); });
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

CIRCUIT_TEST("secure chat is advertised by verified listeners on both releases") {
    for (const auto version : {769, 772}) {
        const auto release = version == 769 ? "1.21.4" : "1.21.8";
        net::ListenerConfig config{.version = std::format("java-{}", release), .max_players = 4};
        config.verify_session = [](const auth::login_request&) -> pace::task<std::expected<net::Identity, auth::error>> {
            co_return std::unexpected(auth::error::unavailable);
        };
        config.secure_chat = true;
        loopback(config, [&](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
            auto socket = co_await pace::tcp::connect(endpoint);
            const auto query = Writer().raw(handshake(version)).raw(request()).take();
            co_await socket.write_all(query);
            const auto json = std::format(
                R"({{"version":{{"name":"{}","protocol":{}}},"description":"A Circuit server",)"
                R"("players":{{"max":4,"online":0,"sample":[]}},"enforcesSecureChat":true}})", release, version);
            co_await expect_reply(socket, protocol::encode_frame(Writer().varint(0).string(json).bytes()));
        });
    }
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
                R"({{"version":{{"name":"{}","protocol":{}}},"description":"A \"server\"\n\\\u0001",)"
                R"("players":{{"max":42,"online":0,"sample":[]}}}})", release, version);
            co_await expect_reply(socket, protocol::encode_frame(Writer().varint(0).string(json).bytes()));
            const auto echo = ping(-0x102030405060708LL);
            co_await socket.write_all(echo);
            co_await expect_reply(socket, echo);
            co_await expect_closed(socket);
        });
    }
}

// The bytes come from tools/probe/topics/join/early.py on 1.21.8.
CIRCUIT_TEST("clients older than 1.7 get the status in their own form") {
    const auto wide = [](std::u16string_view text) {
        Writer w;
        w.u8(0xff).u16(static_cast<std::uint16_t>(text.size()));
        for (const auto unit : text) w.u16(unit);
        return w.take();
    };
    const auto host = Writer().u8(0xfe).u8(1).u8(0xfa).u16(11).u16(u'M').take();
    for (const auto& sent : std::vector<Bytes>{Writer().u8(0xfe).take(), Writer().u8(0xfe).u8(1).take(), host}) {
        const bool modern = sent.size() > 1;
        loopback({.version = "java-1.21.8", .motd = "A Minecraft Server", .max_players = 20},
                 [&](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
            auto socket = co_await pace::tcp::connect(endpoint);
            co_await socket.write_all(sent);
            using namespace std::string_view_literals;
            co_await expect_reply(socket, wide(modern ? u"\u00a71\0" "127\0" "1.21.8\0" "A Minecraft Server\0" "0\0" "20"sv : u"A Minecraft Server\u00a70\u00a720"sv));
            co_await expect_closed(socket);
        });
    }
    // A first packet of 254 bytes begins with the same two bytes.
    loopback({.version = "java-1.21.8"}, [&](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
        auto socket = co_await pace::tcp::connect(endpoint);
        const auto hello = handshake(772, 1, std::string(246, 'a'));
        require(hello.size() == 256 && hello[0] == std::byte{0xfe} && hello[1] == std::byte{1}, "a packet of 254 bytes");
        const auto echo = ping(7);
        co_await socket.write_all(Writer().raw(hello).raw(echo).take());
        co_await expect_reply(socket, echo);
        co_await expect_closed(socket);
    });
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
                    R"({{"version":{{"name":"{}","protocol":{}}},"description":"A Circuit server",)"
                    R"("players":{{"max":128,"online":{},"sample":[]}}}})", release, version, online);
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

namespace {
const net::ListedPlayer listed{{0x17980f09aaa93deb, 0x976ff6fd8307fb96}, "List01"};
constexpr std::string_view public_json = R"({"id":"17980f09-aaa9-3deb-976f-f6fd8307fb96","name":"List01"})";
constexpr std::string_view anonymous_json = R"({"id":"00000000-0000-0000-0000-000000000000","name":"Anonymous Player"})";

std::string listing_json(int version, unsigned online, std::string_view entries = {}, std::string_view motd = "A Circuit server") {
    return std::format(
        R"({{"version":{{"name":"{}","protocol":{}}},"description":"{}",)"
        R"("players":{{"max":20,"online":{}{}}}}})",
        version == 769 ? "1.21.4" : "1.21.8", version, motd, online,
        entries.empty() ? "" : std::format(R"(,"sample":[{}])", entries));
}

pace::task<std::string> read_status(pace::tcp::stream& socket) {
    protocol::FrameDecoder decoder;
    const auto bytes = co_await net::read_packet(socket, decoder);
    require(bytes.has_value(), "status reply received");
    auto packet = protocol::open_packet(*bytes);
    require(packet && packet->id == 0, "status response");
    auto json = packet->fields.string();
    require(json && !packet->fields.remaining(), "complete status JSON");
    co_return std::move(*json);
}

pace::task<std::string> query_status(pace::tcp::endpoint endpoint, int version) {
    auto socket = co_await pace::tcp::connect(endpoint);
    const auto probe = Writer().raw(handshake(version)).raw(request()).take();
    co_await socket.write_all(probe);
    co_return co_await read_status(socket);
}
} // namespace

CIRCUIT_TEST("server listing status refreshes same-count profiles and hides empty or absent samples") {
    for (const int version : {769, 772}) {
        auto source = std::make_shared<net::PlayerListingSource>();
        auto count = std::make_shared<std::atomic_uint32_t>(3);
        net::ListenerConfig config{.version = version == 769 ? "java-1.21.4" : "java-1.21.8",
                                   .online_players = count, .player_listing = source};
        loopback(config, [&](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
            require(co_await query_status(endpoint, version) == listing_json(version, 3), "no published snapshot");
            const auto publish = [&](net::PlayerListing value) {
                source->store(std::make_shared<const net::PlayerListing>(std::move(value)));
            };
            publish({2, {std::nullopt, listed}});
            const auto mixed = listing_json(version, 2, std::format("{},{}", anonymous_json, public_json));
            require(co_await query_status(endpoint, version) == mixed, "sample order, canonical UUID and anonymous sentinel");
            count->store(2);
            require(co_await query_status(endpoint, version) == mixed, "unchanged snapshot despite a capacity update");
            publish({2, {std::nullopt, net::ListedPlayer{{0, 1}, "Ada"}}});
            constexpr auto ada = R"({"id":"00000000-0000-0000-0000-000000000001","name":"Ada"})";
            const auto replacement = listing_json(version, 2, std::format("{},{}", anonymous_json, ada));
            require(co_await query_status(endpoint, version) == replacement, "new participant at the same count");
            publish({2, {std::nullopt, std::nullopt}});
            const auto both = listing_json(version, 2, std::format("{0},{0}", anonymous_json));
            require(co_await query_status(endpoint, version) == both, "opt-out with the same count");
            publish({2, {}});
            require(co_await query_status(endpoint, version) == listing_json(version, 2), "hidden sample omitted");
            publish({2, {listed}});
            require(co_await query_status(endpoint, version) == listing_json(version, 2, public_json), "selected subset");
            source->store(nullptr);
            require(co_await query_status(endpoint, version) == listing_json(version, 2), "null publication drops cached identities");
            publish({0, {}});
            require(co_await query_status(endpoint, version) == listing_json(version, 0), "empty population");
        });
    }
}

CIRCUIT_TEST("server listing status escapes names and rejects inconsistent or malformed samples as a unit") {
    auto source = std::make_shared<net::PlayerListingSource>();
    loopback({.player_listing = source}, [&](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
        const auto publish = [&](net::PlayerListing value) {
            source->store(std::make_shared<const net::PlayerListing>(std::move(value)));
        };
        publish({1, {net::ListedPlayer{{0, 1}, "雪\"\\\n\x01"}}});
        constexpr auto escaped = R"({"id":"00000000-0000-0000-0000-000000000001","name":"雪\"\\\n\u0001"})";
        require(co_await query_status(endpoint, 772) == listing_json(772, 1, escaped), "escaped JSON and leading UUID zeroes");
        std::string twelve;
        for (int i = 0; i < 12; ++i) {
            if (i) twelve += ',';
            twelve += anonymous_json;
        }
        net::PlayerListing populated{16, {}};
        populated.sample.resize(12);
        publish(populated);
        require(co_await query_status(endpoint, 772) == listing_json(772, 16, twelve), "twelve selected from sixteen");
        populated.sample.push_back(listed);
        publish(populated);
        require(co_await query_status(endpoint, 772) == listing_json(772, 16), "more than twelve entries");
        publish({0, {listed}});
        require(co_await query_status(endpoint, 772) == listing_json(772, 0), "stale profile with no players");
        publish({1, {listed, std::nullopt}});
        require(co_await query_status(endpoint, 772) == listing_json(772, 1), "more entries than online");
        const std::array invalid{net::ListedPlayer{{}, "NoId"}, net::ListedPlayer{{0, 1}, ""},
                                 net::ListedPlayer{{0, 1}, "\xff"}, net::ListedPlayer{{0, 1}, std::string(17, 'x')}};
        for (const auto& profile : invalid) {
            publish({2, {listed, profile}});
            require(co_await query_status(endpoint, 772) == listing_json(772, 2), "bad profile omits the entire sample");
        }
    });
}

CIRCUIT_TEST("server listing status respects the UTF-16 limit without losing the base response") {
    const auto source = std::make_shared<net::PlayerListingSource>();
    const auto visible = std::make_shared<const net::PlayerListing>(net::PlayerListing{1, {listed}});
    source->store(visible);
    std::string motd = "雪🌲";
    const auto used = protocol::utf16_units(listing_json(772, 1, public_json, motd)).value();
    motd.append(protocol::max_string_units - used, 'x');
    for (const bool fits : {true, false}) {
        if (!fits) motd += 'x';
        loopback({.motd = motd, .player_listing = source}, [&](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
            const auto expected = listing_json(772, 1, fits ? public_json : std::string_view{}, motd);
            require(co_await query_status(endpoint, 772) == expected, "include the complete sample exactly when it fits");
            source->store(std::make_shared<const net::PlayerListing>(net::PlayerListing{UINT32_MAX, {}}));
            require(co_await query_status(endpoint, 772) == listing_json(772, UINT32_MAX, {}, motd), "widest count fits");
            source->store(visible);
        });
    }
    net::ListenerConfig config{.player_listing = source};
    config.motd.assign(protocol::max_string_units - listing_json(772, UINT32_MAX, {}, "").size(), 'x');
    pace::io_context io;
    FakeHost host;
    { net::Listener fits(io, {"127.0.0.1", 0}, host, config); }
    config.motd += 'x';
    bool rejected = false;
    try { net::Listener too_long(io, {"127.0.0.1", 0}, host, config); }
    catch (const std::length_error&) { rejected = true; }
    require(rejected, "startup reserves the widest count even without a capacity source");
}

CIRCUIT_TEST("server listing updates across reactors never mix a population and another batch's profiles") {
    const auto source = std::make_shared<net::PlayerListingSource>();
    const auto one = std::make_shared<const net::PlayerListing>(net::PlayerListing{1, {listed}});
    const auto two = std::make_shared<const net::PlayerListing>(net::PlayerListing{2, {std::nullopt}});
    net::BoundedInbox inbox;
    net::Server server(std::vector<pace::tcp::endpoint>(2), inbox, {.player_listing = source});
    server.start();
    pace::run(pace::with_deadline(pace::deadline::after(8s), [&](pace::io_context&) -> pace::task<void> {
        const auto a = listing_json(772, 1, public_json), b = listing_json(772, 2, anonymous_json);
        const auto probe = Writer().raw(handshake(772)).raw(request()).take();
        for (int step = 0; step < 8; ++step) {
            for (const auto& endpoint : server.endpoints()) {
                source->store(one);
                auto socket = co_await pace::tcp::connect(endpoint);
                co_await socket.write_all(probe);
                source->store(two);
                const auto response = co_await read_status(socket);
                require(response == a || response == b, "one coherent batch even during publication");
                require(co_await query_status(endpoint, 772) == b, "the next request sees the new publication");
            }
        }
    }));
    server.stop();
    require(!inbox.pending(), "status queries do not join");
}

CIRCUIT_TEST("status shows the picture of the server") {
    const auto bytes = [](std::string_view hex) {
        std::vector<std::byte> out;
        for (std::size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(std::byte(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
        return out;
    };
    // A plain picture of 64 by 64 pixels.
    const auto png = bytes("89504e470d0a1a0a0000000d4948445200000040000000400802000000250be6890000006449444154785eedcf310d002010c040768c6103ff2610"
                           "8080e6934b6eead6b5cf1d6dfd69160335033503350335033503350335033503350335033503350335033503350335033503350335033503350335"
                           "0335033503350335033503350335033503b507b7ee40a62ed0e5b90000000049454e44ae426082");
    const auto picture = server::read_icon(png);
    require(picture && std::ranges::equal(*picture, png), "the file as it is");
    const auto uri = server::icon_uri(png);
    require(uri.starts_with("data:image/png;base64,iVBORw0KGgo") && uri.size() == 22 + 212 && uri.ends_with("rkJggg=="), "as in the recording");
    // What official servers take and refuse (tools/probe/topics/admin/icons).
    auto other = png;
    require(server::read_icon(std::span(png).first(png.size() - 12)) == picture, "a missing end");
    const auto cut = server::read_icon(std::span(png).first(png.size() - 20));
    require(cut && server::read_icon(*cut) == cut && std::to_integer<int>((*cut)[cut->size() - 5]) == 'D', "a sum is missing too");
    other.push_back(std::byte{1});
    require(server::read_icon(other) == picture, "more behind the end");
    require(!server::read_icon(std::span(png).first(33)) && !server::read_icon(std::span(png).first(20)) && !server::read_icon({}), "no pixels");
    other = png;
    other[19] = std::byte{32};
    require(!server::read_icon(other), "another size");
    other = png;
    other[0] = std::byte{1};
    require(!server::read_icon(other), "no picture");
    for (const auto version : {769, 772}) {
        net::ListenerConfig config{.version = std::format("java-{}", version == 769 ? "1.21.4" : "1.21.8"), .favicon = uri};
        loopback(config, [&](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
            const auto text = co_await query_status(endpoint, version);
            require(text.contains(std::format(R"(}},"favicon":"{}","description":"A Circuit server","players":)", uri)), "behind the version");
        });
    }
}

CIRCUIT_TEST("status reserves the longest online count at startup after escaping the MOTD") {
    for (const auto release : {"1.21.4", "1.21.8"}) {
        const auto protocol_id = std::string_view(release) == "1.21.4" ? 769 : 772;
        const auto json = std::format(
            R"({{"version":{{"name":"{}","protocol":{}}},"description":"\n",)"
            R"("players":{{"max":10,"online":4294967295,"sample":[]}}}})", release, protocol_id);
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
        // An empty frame is no fault (join/inputs, "raw length 0").
        const std::array invalid{Writer().varint(2097152).take(), Writer().varint(1025).take(),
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

CIRCUIT_TEST("waiting connections of one address leave half of the slots to others") {
    loopback({.max_connections = 8, .max_waiting_per_address = 2},
             [](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
        const auto answered = [&](pace::tcp::stream& socket) -> pace::task<void> {
            const auto echo = Writer().raw(handshake(772)).raw(ping(5)).take();
            co_await socket.write_all(echo);
            co_await expect_reply(socket, ping(5));
        };
        const auto from = [&](const char* address) {
            pace::client_options options;
            options.transport.pre_connect = [address](int fd) {
                sockaddr_in local{};
                local.sin_family = AF_INET;
                require(inet_pton(AF_INET, address, &local.sin_addr) == 1 &&
                        bind(fd, reinterpret_cast<const sockaddr*>(&local), sizeof local) == 0, "another loopback address");
            };
            return pace::tcp::connect(endpoint, options);
        };
        std::vector<pace::tcp::stream> idle;
        for (int i = 0; i < 4; ++i) idle.push_back(co_await pace::tcp::connect(endpoint));
        auto fifth = co_await pace::tcp::connect(endpoint);
        co_await expect_closed(fifth);
        // Each other address still has its own share.
        for (const auto* address : {"127.0.0.2", "127.0.0.3"}) {
            auto other = co_await from(address);
            co_await answered(other);
            co_await expect_closed(other);
        }
        // A connection that ends makes room again.
        co_await idle.back().close_gracefully();
        idle.pop_back();
        auto next = co_await pace::tcp::connect(endpoint);
        co_await answered(next);
    });
    require(net::address_group("192.0.2.7") == net::address_group("::ffff:192.0.2.7") &&
            net::address_group("192.0.2.7") != net::address_group("192.0.2.8"), "IPv4 addresses count alone");
    require(net::address_group("2001:db8:1:2::1") == net::address_group("2001:db8:1:2:ffff::9") &&
            net::address_group("2001:db8:1:2::1") != net::address_group("2001:db8:1:3::1"), "an IPv6 client has a /64 network");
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
    loopback({.timeout = 2400ms}, [](pace::io_context& io, auto endpoint, net::Listener&) -> pace::task<void> {
        auto socket = co_await pace::tcp::connect(endpoint);
        const auto probe = Writer().raw(handshake(772)).raw(request()).take();
        co_await socket.write_all(probe);
        protocol::FrameDecoder decoder;
        const auto response = co_await net::read_packet(socket, decoder);
        require(response.has_value(), "the handshake and status request completed");
        // Spend half the original budget before starting an incomplete ping.
        // A fresh timeout would keep the connection open for another 2400 ms.
        // The original budget ends 800 ms before the bound, for a busy machine.
        co_await io.sleep_for(1200ms);
        const auto progress = std::chrono::steady_clock::now();
        const auto incomplete = Writer().u8(9).u8(1).take();
        co_await socket.write_all(incomplete);
        co_await expect_closed(socket);
        require(std::chrono::steady_clock::now() - progress < 2000ms, "bounded by the original deadline");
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
    auto watchdog = io.call_after(30s, [&] { timed_out = true; io.stop(); });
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

CIRCUIT_TEST("a server with its status disabled closes status requests in silence") {
    loopback({.status = false}, [](pace::io_context&, auto endpoint, net::Listener&) -> pace::task<void> {
        auto socket = co_await pace::tcp::connect(endpoint);
        co_await socket.write_all(handshake(772));
        co_await expect_closed(socket);
    });
}
