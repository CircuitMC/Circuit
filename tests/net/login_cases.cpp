// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/net/listener.hpp"
#include "../../src/net/login.hpp"
#include "../../src/server/registries.hpp"
#include "../support/check.hpp"
#include <pace/operation.hpp>
#include <pace/run.hpp>
#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace circuit;
using namespace std::chrono_literals;
using test::require;
using protocol::Bytes;
using protocol::Writer;

// A protocol probe that records the play boundary without simulating a game.
struct Host final : net::PlayHost {
    std::vector<net::JoinRequest> joins;
    std::vector<net::ConnId> leaves;
    void admit(net::JoinRequest join) override {
        require(join.peer && !join.peer->closed(), "live transport at the handoff");
        joins.push_back(std::move(join));
    }
    void receive(net::ConnId, Bytes) override { require(false, "no play input during configuration"); }
    void leave(net::ConnId id) override {
        require(joins.size() == leaves.size() + 1 && joins.back().peer->id() == id && joins.back().peer->closed(),
                "the admitted transport closed exactly once");
        leaves.push_back(id);
    }
};

template<class Test>
void probe(net::ListenerConfig config, Test client) {
    Host host;
    pace::io_context io;
    net::Listener server(io, {"127.0.0.1", 0}, host, config);
    bool timed_out = false;
    std::exception_ptr failure;
    auto watchdog = io.call_after(5s, [&] { timed_out = true; io.stop(); });
    auto run = [&]() -> pace::task<void> {
        try {
            co_await client(io, server.local_endpoint(), host);
        } catch (...) {
            failure = std::current_exception();
        }
        server.stop();
        io.stop();
    };
    server.start();
    io.spawn(run());
    io.run();
    require(!timed_out, "login completed before the watchdog");
    if (failure) std::rethrow_exception(failure);
    require(host.joins.size() == host.leaves.size(), "balanced lifecycle");
}

Bytes bytes(std::initializer_list<unsigned> values) {
    Bytes data;
    for (const auto value : values) data.push_back(static_cast<std::byte>(value));
    return data;
}

Bytes hello(int version, std::string_view name = "Steve") {
    const auto handshake = Writer().varint(0).varint(version).string("localhost").u16(25565).varint(2).take();
    const auto login = Writer().varint(0).string(name).uuid({42, 7}).take();
    return Writer().raw(protocol::encode_frame(handshake)).raw(protocol::encode_frame(login)).take();
}

struct Client {
    pace::tcp::stream socket;
    int threshold;
    protocol::FrameDecoder decoder{};

    pace::task<Bytes> next() {
        auto data = co_await net::read_packet(socket, decoder);
        require(data.has_value(), "complete server packet");
        co_return std::move(*data);
    }
    Bytes frame(const Writer& writer) const { return protocol::encode_frame(writer.bytes(), threshold); }

    pace::task<void> login(int version, bool pipeline = false) {
        auto start = hello(version);
        const auto acknowledge = frame(Writer().varint(3));
        if (pipeline) start.insert(start.end(), acknowledge.begin(), acknowledge.end());
        co_await socket.write_all(start);
        if (threshold >= 0) {
            // Raw frame bytes, independent of the server's packet and frame writers.
            const auto expected = threshold == 256 ? bytes({3, 3, 0x80, 2}) : bytes({2, 3, static_cast<unsigned>(threshold)});
            Bytes compression(expected.size());
            co_await socket.read_exact(compression);
            require(compression == expected, "Set Compression is itself uncompressed");
            decoder.set_compression(threshold);
        }
        // Name-based UUID for OfflinePlayer:Steve, not the claimed UUID.
        const auto success = bytes({2, 0x56, 0x27, 0xdd, 0x98, 0xe6, 0xbe, 0x3c, 0x21, 0xb8, 0xa8, 0xe9, 0x23,
                                    0x44, 0x18, 0x36, 0x41, 5, 'S', 't', 'e', 'v', 'e', 0});
        require(co_await next() == success, "offline Login Success with no properties");
        if (!pipeline) co_await socket.write_all(acknowledge);
        const auto brand = Writer().u8(1).string("minecraft:brand").string("circuit").take();
        const auto features = Writer().u8(12).u8(1).string("minecraft:vanilla").take();
        const auto packs = Writer().u8(14).u8(1).string("minecraft").string("core").string(version == 769 ? "1.21.4" : "1.21.8").take();
        require(co_await next() == brand, "brand");
        require(co_await next() == features, "feature flags");
        require(co_await next() == packs, "offered the server's core pack");
    }

    pace::task<void> registries(int version, bool core) {
        const auto& names = *server::synced_registries(version);
        const auto& data = *server::registries_with_data(version);
        const auto count = core ? names.size() : data.size();
        require(core ? count == (version == 769 ? 11 : 17) : count == 3, "the two different registry sets");
        for (std::size_t i = 0; i < count; ++i) {
            const auto packet = co_await next();
            protocol::Reader reader(packet);
            require(reader.u8() == 7 && reader.string().value() == (core ? names[i].registry : data[i].registry), "registry in order");
            const auto entries = core ? names[i].entries.size() : data[i].entries.size();
            require(reader.varint() == static_cast<int>(entries), "entry count");
            for (std::size_t j = 0; j < entries; ++j) {
                require(reader.string().value() == (core ? names[i].entries[j] : data[i].entries[j].first), "entry id");
                require(reader.boolean() == !core, "data present only without core");
                if (!core) require(protocol::nbt::read_network(reader).value() == data[i].entries[j].second, "full entry data");
            }
            require(!reader.remaining(), "complete registry");
        }
        if (core && version == 769) {
            const auto tags = co_await next();
            protocol::Reader reader(tags);
            require(reader.u8() == 13 && reader.varint() == 1 && reader.string() == "minecraft:worldgen/biome" && reader.varint() == 3,
                    "1.21.4 wolf variants need biome tags");
            for (const auto& [name, ids] : std::array{
                     std::pair{"minecraft:is_badlands", std::array{1, 20, 64}},
                     std::pair{"minecraft:is_jungle", std::array{2, 29, 50}},
                     std::pair{"minecraft:is_savanna", std::array{42, 43, 63}}}) {
                require(reader.string() == name && reader.varint() == 3, "biome tag");
                for (const int id : ids) require(reader.varint() == id, "numeric biome id");
            }
            require(!reader.remaining(), "complete tag packet");
        }
        const auto finish = bytes({3});
        require(co_await next() == finish, "server finished configuration");
    }

    pace::task<void> closed() {
        std::array<std::byte, 1> extra;
        require(!decoder.buffered() && co_await socket.read_some(extra) == 0, "closed without play packets");
    }
};

Bytes settings(int hand) {
    return Writer().varint(0).string("fr_fr").i8(12).varint(0).boolean(true).u8(0x42).varint(hand)
                   .boolean(false).boolean(true).varint(0).take();
}
} // namespace

CIRCUIT_TEST("offline configuration negotiates core and fallback registries on both protocols") {
    for (const int version : {769, 772}) {
        for (const int threshold : {1, 256, -1}) {
            const auto release = version == 769 ? "1.21.4" : "1.21.8";
            net::ListenerConfig config{.version = std::string("java-") + release, .offline_login = true,
                                       .compression_threshold = threshold};
            probe(config, [=](pace::io_context& io, auto endpoint, Host& host) -> pace::task<void> {
                Client client{co_await pace::tcp::connect(io, endpoint), threshold};
                co_await client.login(version, threshold == 1);
                Writer selection;
                selection.varint(7).varint(threshold == 256 ? 0 : 1);
                if (threshold != 256) selection.string("minecraft").string("core").string(threshold == 1 ? release : "wrong");
                const auto information = protocol::encode_frame(settings(0), threshold);
                const auto request = threshold < 0
                    ? Writer().raw(client.frame(selection)).raw(client.frame(Writer().varint(2).string("minecraft:brand").string("probe")))
                        .raw(information).take()
                    : Writer().raw(information).raw(client.frame(selection)).take();
                co_await client.socket.write_all(request);
                co_await client.registries(version, threshold == 1);
                require(host.joins.empty(), "the server's finish packet does not admit");
                const auto finish = client.frame(Writer().varint(3));
                const auto duplicate = Writer().raw(finish).raw(finish).take();
                co_await client.socket.write_all(duplicate);
                co_await client.closed();
                require(host.joins.size() == 1 && host.leaves.size() == 1, "only one handoff");
                const auto& join = host.joins.front();
                require(join.peer->protocol() == version && join.identity.name == "Steve" && !join.identity.verified &&
                        join.identity.uuid == "5627dd98-e6be-3c21-b8a8-e92344183641" && join.identity.properties.empty(), "identity");
                require(join.locale == "fr_fr" && join.main_hand == 0 && join.skin_parts == 0x42 && join.view_distance == 12,
                        "initial settings");
            });
        }
    }
}

CIRCUIT_TEST("invalid or incomplete configuration never admits a player") {
    probe({.offline_login = true, .compression_threshold = 0}, [](pace::io_context& io, auto endpoint, Host& host) -> pace::task<void> {
        for (int stage = 0; stage < 6; ++stage) {
            Client client{co_await pace::tcp::connect(io, endpoint), 0};
            co_await client.login(772);
            const auto packs = client.frame(Writer().varint(7).varint(0));
            if (stage == 0) {
                co_await client.socket.close_gracefully();
            } else if (stage == 1) {
                co_await client.socket.write_all(packs);
                co_await client.registries(772, false);
                co_await client.socket.close_gracefully();
            } else {
                Bytes invalid;
                if (stage == 2) invalid = client.frame(Writer().varint(3)); // finish before selection
                if (stage == 3) invalid = protocol::encode_frame(settings(2), 0);
                if (stage == 4) invalid = client.frame(Writer().varint(7).varint(65));
                if (stage == 5) invalid = client.frame(Writer().varint(7).varint(1).string("minecraft"));
                co_await client.socket.write_all(invalid);
                const auto error = co_await client.next();
                protocol::Reader reader(error);
                require(reader.u8() == 2 && protocol::nbt::read_network(reader).has_value() && !reader.remaining(), "configuration disconnect");
                co_await client.closed();
            }
        }
        require(host.joins.empty() && host.leaves.empty(), "no partial session published");
    });
}

CIRCUIT_TEST("offline mode rejects invalid names and mismatched versions before compression") {
    probe({.offline_login = true}, [](pace::io_context& io, auto endpoint, Host& host) -> pace::task<void> {
        const std::array requests{hello(769), hello(772, "bad name!")};
        for (const auto& request : requests) {
            Client client{co_await pace::tcp::connect(io, endpoint), -1};
            co_await client.socket.write_all(request);
            const auto failure = co_await client.next();
            protocol::Reader reader(failure);
            require(reader.u8() == 0 && !reader.string().value().empty() && !reader.remaining(), "Login Disconnect");
            co_await client.closed();
        }
        require(host.joins.empty(), "no player delivered");
    });
}

CIRCUIT_TEST("a status-only listener does not silently enable offline identities") {
    probe({}, [](pace::io_context& io, auto endpoint, Host& host) -> pace::task<void> {
        Client client{co_await pace::tcp::connect(io, endpoint), -1};
        const auto request = hello(772);
        co_await client.socket.write_all(request);
        co_await client.closed();
        require(host.joins.empty(), "offline login is opt-in");
    });
}

CIRCUIT_TEST("observed client configuration bytes survive a reconnect on both releases") {
    // Configuration packets observed on loopback with both client versions.
    // No compression here, so these also pin the independent frame lengths.
    for (const int version : {769, 772}) {
        const auto release = version == 769 ? "java-1.21.4" : "java-1.21.8";
        probe({.version = release, .offline_login = true, .compression_threshold = -1},
              [=](pace::io_context& io, auto endpoint, Host& host) -> pace::task<void> {
            const auto information = bytes({15, 0, 5, 'e', 'n', '_', 'u', 's', 3, 0, 1, 127, 1, 0, 1, 0});
            const auto brand = protocol::as_bytes("\x18\x02\x0fminecraft:brand\x06" "fabric");
            const auto packs = protocol::as_bytes(version == 769 ? "\x18\x07\x01\x09minecraft\x04" "core\x06" "1.21.4"
                                                                 : "\x18\x07\x01\x09minecraft\x04" "core\x06" "1.21.8");
            const auto batch = Writer().raw(brand).raw(information).raw(packs).take();
            const auto ack = bytes({1, 3});
            for (std::size_t i = 0; i < 2; ++i) {
                Client client{co_await pace::tcp::connect(io, endpoint), -1};
                co_await client.login(version);
                co_await client.socket.write_all(batch);
                co_await client.registries(version, true);
                require(host.joins.size() == i, "still waiting for the client's finish");
                co_await client.socket.write_all(ack);
                co_await client.closed();
                require(host.joins.size() == i + 1, "one new admission");
                const auto& join = host.joins.back();
                require(join.locale == "en_us" && join.view_distance == 3 && join.skin_parts == 127 && join.main_hand == 1,
                        "observed client settings");
            }
            require(host.leaves.size() == 2 && host.leaves[0] != host.leaves[1], "distinct connection ids on reconnect");
        });
    }
}

CIRCUIT_TEST("offline login requires an exact login acknowledgement before configuration") {
    probe({.offline_login = true, .compression_threshold = -1}, [](pace::io_context& io, auto endpoint, Host& host) -> pace::task<void> {
        const auto start = hello(772);
        const auto invalid_ack = bytes({2, 3, 1});
        for (const bool send_invalid : {false, true}) {
            Client client{co_await pace::tcp::connect(io, endpoint), -1};
            co_await client.socket.write_all(start);
            const auto success = co_await client.next();
            require(!success.empty() && success.front() == std::byte{2}, "login succeeded");
            if (send_invalid) {
                co_await client.socket.write_all(invalid_ack);
                const auto failure = co_await client.next();
                require(!failure.empty() && failure.front() == std::byte{0}, "Login Disconnect for a malformed acknowledgement");
                co_await client.closed();
            } else {
                co_await client.socket.close_gracefully();
            }
        }
        require(host.joins.empty(), "no admission without configuration");
    });
}

CIRCUIT_TEST("the original deadline still applies while the client holds the configuration acknowledgement") {
    probe({.timeout = 500ms, .offline_login = true}, [](pace::io_context& io, auto endpoint, Host& host) -> pace::task<void> {
        Client client{co_await pace::tcp::connect(io, endpoint), 256};
        co_await client.login(772);
        const auto packs = client.frame(Writer().varint(7).varint(0));
        co_await client.socket.write_all(packs);
        co_await client.registries(772, false);
        co_await client.closed();
        require(host.joins.empty(), "timed out before handoff");
    });
}

CIRCUIT_TEST("a finish already read with the pack selection cannot acknowledge the server finish") {
    // Pre-feed this transcript to avoid assumptions about TCP read boundaries.
    pace::run(pace::with_deadline(pace::deadline::after(5s), [](pace::io_context& io) -> pace::task<void> {
        const auto* bundle = contracts::BundleRegistry::find("java-1.21.8").value();
        net::OfflineLogin login(*bundle, -1);
        auto listener = pace::tcp::listen(io, {"127.0.0.1", 0});
        auto client = co_await pace::tcp::connect(io, listener.local_endpoint());
        auto socket = co_await listener.accept();
        protocol::FrameDecoder handshake;
        const auto transcript = Writer().raw(hello(772))
            .raw(protocol::encode_frame(Writer().varint(3).bytes()))
            .raw(protocol::encode_frame(Writer().varint(7).varint(0).bytes()))
            .raw(protocol::encode_frame(settings(0)))
            .raw(protocol::encode_frame(Writer().varint(3).bytes())).take();
        require(handshake.feed(transcript).has_value() && handshake.next().value().has_value(), "consumed only the handshake");
        const auto request = co_await login.run(socket, handshake, 772);
        require(!request, "the client never received our finish");
    }));
}
