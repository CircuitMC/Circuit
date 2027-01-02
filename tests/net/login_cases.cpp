// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/net/inbox.hpp"
#include "../../src/net/listener.hpp"
#include "../../src/net/login.hpp"
#include "../../src/net/server.hpp"
#include "../../src/server/registries.hpp"
#include "../../src/server/registry_projection.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/dialog_pack.hpp"
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include "session_fixture.hpp"
#include <circuit/server/data_report.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <pace/runtime/operation.hpp>
#include <pace/runtime/run.hpp>
#include <pace/runtime/task_group.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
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
    std::vector<std::pair<net::ConnId, Bytes>> packets;
    net::Listener* server{};
    bool stop_on_input{}, stray{};
    void admit(net::JoinRequest join) override {
        require(join.peer && !join.peer->closed(), "live transport at the handoff");
        joins.push_back(std::move(join));
    }
    void receive(net::ConnId from, Bytes packet) override {
        // An exception here would only end the connection, as any input that
        // cannot be taken.
        if (!server || std::ranges::none_of(joins, [from](const auto& join) {
                return join.peer->id() == from && !join.peer->closed();
            })) stray = true;
        packets.emplace_back(from, std::move(packet));
        if (stop_on_input) server->stop();
    }
    void leave(net::ConnId id) override {
        require(std::ranges::find(leaves, id) == leaves.end() && std::ranges::any_of(joins, [id](const auto& join) {
                    return join.peer->id() == id && join.peer->closed();
                }),
                "the admitted transport closed exactly once");
        leaves.push_back(id);
    }
};

template<class Test>
void with_listener(net::ListenerConfig config, net::PlayHost& host, Test client) {
    pace::io_context io;
    net::Listener server(io, {"127.0.0.1", 0}, host, config);
    bool timed_out = false;
    std::exception_ptr failure;
    auto watchdog = io.call_after(30s, [&] { timed_out = true; io.stop(); });
    auto run = [&]() -> pace::task<void> {
        try {
            co_await client(io, server.local_endpoint(), server);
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
}

template<class Test>
void probe(net::ListenerConfig config, Test client) {
    Host host;
    with_listener(config, host, [&](pace::io_context& io, auto endpoint, net::Listener& server) {
        if (config.play_input) host.server = &server;
        return client(io, endpoint, host);
    });
    require(host.joins.size() == host.leaves.size(), "balanced lifecycle");
    require(!host.stray, "input only from an admitted and still open peer");
}

Bytes bytes(std::initializer_list<unsigned> values) {
    Bytes data;
    for (const auto value : values) data.push_back(static_cast<std::byte>(value));
    return data;
}

Bytes hello(int version, std::string_view name = "Steve", int intent = 2) {
    const auto handshake = Writer().varint(0).varint(version).string("localhost").u16(25565).varint(intent).take();
    const auto login = Writer().varint(0).string(name).uuid({42, 7}).take();
    return Writer().raw(protocol::encode_frame(handshake)).raw(protocol::encode_frame(login)).take();
}

struct ExperimentOffer {
    std::string_view name, flags, packs_769, packs_772;
};

struct Client {
    pace::tcp::stream socket;
    int threshold;
    protocol::FrameDecoder decoder{};
    std::optional<auth::Cfb8> in{}, out{};

    pace::task<Bytes> next() {
        auto data = co_await net::read_packet(socket, decoder, in ? &*in : nullptr);
        require(data.has_value(), "complete server packet");
        co_return std::move(*data);
    }
    Bytes frame(const Writer& writer) const { return protocol::encode_frame(writer.bytes(), threshold); }

    pace::task<void> login(int version, bool pipeline = false, const ExperimentOffer* experiment = nullptr,
                           int intent = 2, std::string_view link = {}) {
        auto start = hello(version, "Steve", intent);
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
        co_await offer(version, experiment, link);
    }

    pace::task<void> offer(int version, const ExperimentOffer* experiment = nullptr, std::string_view link = {}) {
        const auto brand = Writer().u8(1).string("minecraft:brand").string("circuit").take();
        require(co_await next() == brand, "brand");
        if (!link.empty()) {
            const auto links = Writer().u8(0x10).u8(1).u8(1).u8(0).string(link).take();
            require(co_await next() == links, "observed server links position and known bug report label");
        }
        if (experiment) {
            const auto flags = co_await next();
            const auto offered = co_await next();
            require(experiment->flags.empty() || storage::sha256_hex(flags) == experiment->flags, "observed experimental feature order");
            require(experiment->packs_769.empty() || storage::sha256_hex(offered) == (version == 769 ? experiment->packs_769 : experiment->packs_772),
                    "observed ordered core and experiment tuples");
            co_return;
        }
        const auto features = Writer().u8(12).u8(1).string("minecraft:vanilla").take();
        const auto packs = Writer().u8(14).u8(1).string("minecraft").string("core").string(version == 769 ? "1.21.4" : "1.21.8").take();
        require(co_await next() == features, "feature flags");
        require(co_await next() == packs, "offered the server's core pack");
    }

    pace::task<void> registries(int version, bool core, bool expect_finish = true) {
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
                     std::pair{"minecraft:is_badlands", std::array{0, 19, 64}},
                     std::pair{"minecraft:is_jungle", std::array{1, 28, 50}},
                     std::pair{"minecraft:is_savanna", std::array{42, 43, 63}}}) {
                require(reader.string() == name && reader.varint() == 3, "biome tag");
                for (const int id : ids) require(reader.varint() == id, "numeric biome id");
            }
            require(!reader.remaining(), "complete tag packet");
        }
        if (!expect_finish) co_return;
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

CIRCUIT_TEST("transfer opt-in keeps the login gates and forwards a configured issue link before flags") {
    for (const int version : {769, 772}) {
        const auto release = version == 769 ? "1.21.4" : "1.21.8";
        net::ListenerConfig config{.version = std::string("java-") + release, .offline_login = true,
                                   .compression_threshold = 256};
        probe(config, [=](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            Client client{co_await pace::tcp::connect(endpoint), -1};
            const auto request = hello(version, "Steve", 3);
            co_await client.socket.write_all(request);
            const auto denied = Writer().u8(0).string(R"({"translate":"multiplayer.disconnect.transfers_disabled"})").take();
            require(co_await client.next() == denied && host.joins.empty(), "default rejects transfer before compression");
            co_await client.closed();
        });
        config.accepts_transfers = true;
        config.bug_report_link = "https://test.invalid/help?a=b";
        probe(config, [=](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            Client client{co_await pace::tcp::connect(endpoint), 256};
            co_await client.login(version, false, nullptr, 3, config.bug_report_link);
            const auto select = client.frame(Writer().u8(7).u8(1).string("minecraft").string("core").string(release));
            co_await client.socket.write_all(select);
            co_await client.registries(version, true);
            require(host.joins.empty(), "transfer still awaits client finish");
            const auto finish = client.frame(Writer().varint(3));
            co_await client.socket.write_all(finish);
            co_await client.closed();
            require(host.joins.size() == 1 && host.joins.front().identity.name == "Steve", "regular admission");
        });
        const server::Wire wire(version);
        using protocol::State;
        require(wire.transfer(State::play, "play.invalid", 25565) ==
                Writer().u8(0x7a).string("play.invalid").u8(0xdd).u8(0xc7).u8(1).take(), "observed default port");
        require(wire.transfer(State::configuration, "play.invalid", 65535) ==
                Writer().u8(0xb).string("play.invalid").u8(0xff).u8(0xff).u8(3).take(), "full port width");
    }
}

CIRCUIT_TEST("offline configuration negotiates core and fallback registries on both protocols") {
    for (const int version : {769, 772}) {
        for (const int threshold : {1, 256, -1, 0}) {
            const auto release = version == 769 ? "1.21.4" : "1.21.8";
            net::ListenerConfig config{.version = std::string("java-") + release, .offline_login = true,
                                       .compression_threshold = threshold};
            probe(config, [=](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
                Client client{co_await pace::tcp::connect(endpoint), threshold};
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
                require(join.registry_layout == (threshold == 1 ? net::RegistryLayout::standard : net::RegistryLayout::minimal),
                        "layout follows the selected pack, including a mismatched release and pipelined settings");
                require(join.locale == "fr_fr" && join.main_hand == 0 && join.skin_parts == 0x42 && join.view_distance == 12,
                        "initial settings");
            });
        }
    }
}

CIRCUIT_TEST("only a single exact known pack selects shared registries on both protocols") {
    for (const int version : {769, 772}) {
        const std::string release = version == 769 ? "1.21.4" : "1.21.8";
        using Pack = std::array<std::string_view, 3>;
        const Pack core{"minecraft", "core", release};
        const Pack wrong{"minecraft", "core", version == 769 ? "1.21.8" : "1.21.4"};
        const Pack name{"minecraft", "probe", release}, other{"probe", "core", release}, extra{"probe", "extra", release};
        const std::vector<std::pair<std::vector<Pack>, bool>> cases{
            {{core}, true}, {{}, false}, {{wrong}, false}, {{name}, false}, {{other}, false},
            {{core, core}, false}, {{core, wrong}, false}, {{wrong, core}, false},
            {{core, extra}, false}, {{extra, core}, false}, {{core}, true},
        };
        probe({.version = "java-" + release, .offline_login = true, .compression_threshold = 256},
              [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            for (const auto& [packs, shared] : cases) {
                Client client{co_await pace::tcp::connect(endpoint), 256};
                co_await client.login(version);
                Writer selection;
                selection.varint(7).varint(static_cast<std::int32_t>(packs.size()));
                for (const auto& [ns, id, v] : packs) selection.string(ns).string(id).string(v);
                const auto request = client.frame(selection);
                co_await client.socket.write_all(request);
                co_await client.registries(version, shared);
                const auto count = host.joins.size();
                const auto ack = client.frame(Writer().varint(3));
                co_await client.socket.write_all(ack);
                co_await client.closed();
                require(host.joins.size() == count + 1 &&
                        host.joins.back().registry_layout == (shared ? net::RegistryLayout::standard : net::RegistryLayout::minimal),
                        "each complete response selects its own registry layout");
            }
        });
    }
}

namespace {
// A user pack with the same name as the built-in pack must not qualify
// for full definitions. Its empty overlay also preserves the core IDs.
struct UserPack {
    std::filesystem::path root;

    UserPack() {
        std::string path = (std::filesystem::temp_directory_path() / "circuit-net-pack-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "temporary pack root");
        root = path;
        std::filesystem::create_directory(folder());
        std::ofstream(folder() / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})";
    }
    ~UserPack() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    std::filesystem::path folder() const { return root / "vanilla"; }
};

pace::task<void> configured(Client& client, int version, const server::ServerData& data, bool core,
                            std::span<const Bytes> definitions, bool expect_finish = true) {
    Writer registries;
    for (std::size_t index = 0; index < data.registries.size(); ++index) {
        const auto& registry = data.registries[index];
        const auto packet = co_await client.next();
        if (core) registries.raw(packet);
        else require(index < definitions.size() && packet == definitions[index], "complete definition packet in ID order");
        protocol::Reader r(packet);
        require(r.u8() == 7 && r.string() == registry.registry &&
                r.varint() == static_cast<int>(registry.entries.size()), "configured registry");
        for (const auto entry : registry.entries) {
            require(r.string() == entry && r.boolean() == !core, "entry name and data presence in ID order");
            if (!core) {
                const auto value = protocol::nbt::read_network(r);
                require(value && value->type() == protocol::nbt::TagType::compound, "complete network NBT");
            }
        }
        require(!r.remaining(), "registry ends with the last entry");
    }
    // Observed on both official servers. Concatenate unframed registry packets in wire order.
    if (core) {
        require(storage::sha256_hex(registries.bytes()) == (version == 769
                    ? "3f64a81f1e5f8cc07d183165231d767348fb53d531eb59722225b2436777758a"
                    : "9bab8d70f2c200514b4b0fa0feed08871625978e114a34892e2fbce3efb88fd9"),
                "all registry IDs and packet order match the core pack");
    }
    const auto packet = co_await client.next();
    // Registry and tag key order varies across cold boots. Normalize those two maps by key,
    // keeping the observed sequence of member IDs (6,609 and 6,775 IDs respectively).
    // The trade experiment has 14 additional enchantment tags. All its
    // member sequences are checked against both releases in content_tests.
    if (data.experiment() != "trade_rebalance")
        require(storage::sha256_hex(packet) == (version == 769
                    ? "4e9e411e4c9820d3e64de2eff70c4c2b76b49bf47ae3253d698125519327850f"
                    : "67787083afe37adfc1d41dbf651b1f670dbcc23a004e49dd654686fbfa277272"),
                "all named tags match the official ID sequences in deterministic key order");
    protocol::Reader r(packet);
    require(r.u8() == 13 && r.varint() == static_cast<int>(data.tags.size()), "all tag registries");
    for (const auto& registry : data.tags) {
        require(r.string() == registry.registry && r.varint() == static_cast<int>(registry.tags.size()),
                "configured tag registry");
        for (const auto& [name, ids] : registry.tags) {
            require(r.string() == name && r.varint() == static_cast<int>(ids.size()), "configured tag");
            for (const auto id : ids) require(r.varint() == id, "tag entry in declaration order");
        }
    }
    require(!r.remaining(), "tag packet ends with the last ID");
    if (!expect_finish) co_return;
    const auto finish = bytes({3});
    require(co_await client.next() == finish, "finished after all configured tags");
}

void check_configured_pack(int version, const std::filesystem::path& overlay) {
    const auto* jar = test::official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return;
    const auto& bundle = **contracts::BundleRegistry::find(version == 769 ? "java-1.21.4" : "java-1.21.8");
    const bool complete = overlay.empty();
    data::PackOptions options{jar, {}};
    if (!complete) options.packs.push_back(overlay);
    auto loaded = server::load_server_data(bundle, options);
    require(loaded.has_value(), loaded ? "" : loaded.error());
    const auto data = std::make_shared<server::ServerData>(std::move(*loaded));
    require(data->packs && data->registries.size() == (version == 769 ? 12 : 21) && data->tags.size() == 13,
            "the official pack extends both the registries and the tags");
    const auto projected = server::project_registries(version, *data->packs, data->registries);
    require(projected.has_value() == complete, "only the unmodified pack projects by its identity alone");
    const auto definitions = data->registry_packets();
    require(definitions.size() == data->registries.size() && (!complete || std::ranges::equal(definitions, *projected)),
            "prepared packets match the independent projection");
    // A pack that changes no definition changes no packet.
    const auto plain = server::load_server_data(bundle, {jar, {}});
    require(plain && std::ranges::equal(definitions, plain->registry_packets()), "an overlay keeps the game's own definitions");
    net::ListenerConfig config{.version = std::string(bundle.id), .offline_login = true, .data = data};
    for (const int threshold : {-1, 0, 1, 256}) {
        config.compression_threshold = threshold;
        probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            // Preserve exact, empty, empty, exact and also test duplicate
            // and mixed selections on the same listener.
            using Selection = std::vector<std::string_view>;
            const std::array<Selection, 6> choices{{{"core"}, {}, {}, {"core"}, {"core", "core"}, {"core", "extra"}}};
            for (const auto& packs : choices) {
                const bool core = packs.size() == 1;
                Client client{co_await pace::tcp::connect(endpoint), threshold};
                co_await client.login(version);
                Writer selection;
                selection.varint(7).varint(static_cast<int>(packs.size()));
                for (const auto pack : packs) selection.string("minecraft").string(pack).string(bundle.game_version);
                const auto request = client.frame(selection);
                co_await client.socket.write_all(request);
                co_await configured(client, version, *data, core, definitions);
                const auto count = host.joins.size();
                const auto ack = Writer().raw(protocol::encode_frame(settings(0), threshold))
                                         .raw(client.frame(Writer().varint(3))).take();
                co_await client.socket.write_all(ack);
                co_await client.closed();
                require(host.joins.size() == count + 1 && host.joins.back().locale == "fr_fr", "settings on both paths");
                require(host.joins.back().registry_layout == net::RegistryLayout::standard,
                        "layout follows the transmitted IDs through late settings and reconnects");
            }
        });
    }
    const auto rejected = [&] {
        try {
            net::BoundedInbox inbox;
            net::Server wrong({{}}, inbox, config);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    auto incomplete = std::make_shared<server::ServerData>();
    incomplete->registries = data->registries;
    config.data = incomplete;
    std::erase_if(incomplete->registries, [](const auto& r) { return r.registry == "minecraft:instrument"; });
    require(rejected(), "extensions cannot replace a missing final base registry");
    incomplete->registries = data->registries;
    std::swap(incomplete->registries.front().entries[0], incomplete->registries.front().entries[1]);
    require(rejected(), "a reordered base registry is rejected at startup");
    config.data = data;
    config.version = version == 769 ? "java-1.21.8" : "java-1.21.4";
    require(rejected(), "a pack loaded for the other registry schema is rejected at startup");
    {
        config.version = std::string(bundle.id);
        auto enchant = std::ranges::find(data->registries, "minecraft:enchantment", &server::RegistryEntries::registry);
        require(enchant != data->registries.end() && enchant->entries.size() > 1, "enchantment registry");
        std::swap(enchant->entries[0], enchant->entries[1]);
        require(rejected(), "a stale complete projection cannot serve reordered enchantments");
        std::swap(enchant->entries[0], enchant->entries[1]);
        if (!complete) return;
        auto experiment = data::DataPacks::load(bundle, options, {}, "trade_rebalance");
        require(experiment.has_value(), experiment ? "" : experiment.error());
        require(!server::project_registries(version, *experiment, data->registries), "experiments do not qualify as core");
        data->packs = std::move(*experiment);
        require(rejected(), "an experiment cannot use cached vanilla packets");
        data->packs.reset();
        require(rejected(), "cached definitions require their original data pack");
    }
}
} // namespace

CIRCUIT_TEST("official server data sends the configured registries and tags only with matching core on both protocols") {
    // Both official releases send complete data, also with an overlay.
    const UserPack pack;
    for (const int version : {769, 772}) check_configured_pack(version, pack.folder());
}

CIRCUIT_TEST("verified official jar sends complete registries and tags with standard IDs without core") {
    for (const int version : {769, 772}) check_configured_pack(version, {});
}

CIRCUIT_TEST("a custom 772 dialog registry reaches clients with and without the core pack") {
    const UserPack pack;
    const auto folder = pack.folder() / "data/example";
    std::filesystem::create_directories(folder / "dialog");
    std::filesystem::create_directories(folder / "tags/dialog");
    std::ofstream(folder / "dialog/home.json") << R"({"type":"dialog_list","title":"Home","dialogs":"#example:more"})";
    std::ofstream(folder / "dialog/news.json") << R"({"type":"notice","title":"News","body":{"type":"plain_message","contents":"Text"}})";
    std::ofstream(folder / "tags/dialog/more.json") << R"({"values":["example:news",{"id":"example:missing","required":false}]})";
    const auto& bundle = **contracts::BundleRegistry::find("java-1.21.8");
    auto loaded = server::load_server_data(bundle, {{}, {pack.folder()}});
    require(loaded.has_value(), loaded ? "" : loaded.error());
    const auto data = std::make_shared<server::ServerData>(std::move(*loaded));
    require(data->registry_packets().empty() && data->dialogs && data->dialogs->extended &&
            data->dialogs->names == std::vector<std::string>{"example:home", "example:news"},
            "extensions own their names without granting a standard registry layout");
    probe({.version = std::string(bundle.id), .offline_login = true, .compression_threshold = 256, .data = data},
          [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        for (bool core : {true, false}) {
            Client client{co_await pace::tcp::connect(endpoint), 256};
            co_await client.login(772);
            Writer selection;
            selection.varint(7).varint(core ? 1 : 0);
            if (core) selection.string("minecraft").string("core").string(bundle.game_version);
            const auto request = client.frame(selection);
            co_await client.socket.write_all(request);
            co_await client.registries(772, core, false);
            const auto packet = co_await client.next();
            protocol::Reader reader(packet);
            require(reader.u8() == 7 && reader.string() == "minecraft:dialog" && reader.varint() == 2 &&
                    reader.string() == "example:home" && reader.boolean() == true, "first entry includes data");
            const auto home = protocol::nbt::read_network(reader);
            require(home && home->find("dialogs") && home->find("dialogs")->text() == "#example:more" &&
                    reader.string() == "example:news" && reader.boolean() == true, "resolved tag and second entry");
            const auto news = protocol::nbt::read_network(reader);
            require(news && news->find("title") && news->find("title")->text() == "News" && !reader.remaining(),
                    "complete second definition");
            const auto tags = co_await client.next();
            protocol::Reader t(tags);
            require(t.u8() == 13 && t.varint() == 1 && t.string() == "minecraft:dialog" && t.varint() == 1 &&
                    t.string() == "example:more" && t.varint() == 1 && t.varint() == 1 && !t.remaining(),
                    "only the surviving dialog appears in the tag");
            const auto finish = bytes({3});
            require(co_await client.next() == finish, "all dialog data arrives before finishing configuration");
            const auto ack = client.frame(Writer().varint(3));
            co_await client.socket.write_all(ack);
            co_await client.closed();
            require(!host.joins.empty() && host.joins.back().registry_layout ==
                    (core ? net::RegistryLayout::standard : net::RegistryLayout::minimal), "biome layout unchanged");
        }
    });
    auto& entries = data->registries.back().entries;
    std::swap(entries.front(), entries.back());
    bool rejected = false;
    try { (void)data->registry_packets(); }
    catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "a stale dialog projection cannot be paired with reordered identifiers");
    std::ofstream(folder / "dialog/home.json") << R"({"type":"dialog_list","title":"Home","dialogs":["example:missing"]})";
    const auto invalid = server::load_server_data(bundle, {{}, {pack.folder()}});
    require(!invalid && invalid.error().contains("example:home"), "missing required references reject the resource");
}
CIRCUIT_TEST("clients get the definitions of entries that packs add or replace") {
    const UserPack pack;
    const auto folder = pack.folder() / "data";
    const auto put = [&](const char* path, const char* text) {
        std::filesystem::create_directories((folder / path).parent_path());
        std::ofstream(folder / path) << text;
    };
    constexpr auto frost = R"({"description":"Frost","supported_items":"#minecraft:enchantable/sword","weight":1,"max_level":3,
        "min_cost":{"base":1,"per_level_above_first":1},"max_cost":{"base":9,"per_level_above_first":1},"anvil_cost":1,"slots":["mainhand"]})";
    put("lab/enchantment/frost.json", frost);
    put("aaa/enchantment/zz.json", frost);
    put("lab/damage_type/hurt.json", R"({"message_id":"hurt","exhaustion":0.1,"scaling":"never","ignored":true})");
    put("minecraft/painting_variant/kebab.json", R"({"asset_id":"minecraft:kebab","width":2,"height":1})");
    put("lab/tags/enchantment/own.json", R"({"values":["lab:frost"]})");
    for (const int version : {769, 772}) {
        const auto* jar = test::official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& bundle = **contracts::BundleRegistry::find(version == 769 ? "java-1.21.4" : "java-1.21.8");
        for (const std::string experiment : {"", "minecart_improvements+trade_rebalance"}) {
            const auto load = [&](const data::PackOptions& options) {
                auto loaded = experiment.empty() ? server::load_server_data(bundle, options)
                    : server::load_experimental_server_data(bundle, options, experiment);
                require(loaded.has_value(), loaded ? "" : loaded.error());
                return std::make_shared<server::ServerData>(std::move(*loaded));
            };
            const auto data = load({jar, {pack.folder()}});
            const auto entries = [&](const server::ServerData& from, std::string_view name) {
                return std::ranges::find(from.registries, name, &server::RegistryEntries::registry)->entries;
            };
            const auto base = server::enchantment_registry().entries;
            const auto all = entries(*data, "minecraft:enchantment");
            require(all.size() == base.size() + 2 && std::ranges::equal(base, all | std::views::take(base.size())) &&
                    all[base.size()] == "lab:frost" && all.back() == "aaa:zz", "pack entries follow by path, then by name space");
            require(data->experiment() == experiment && data->game->trade_rebalance == !experiment.empty(), "the experiments stay selected");
            // A world that numbered these entries before keeps its numbers, with a stand-in for a lost one.
            const auto later = load({jar, {pack.folder()}, {}, {"enchantment old:gone", "enchantment aaa:zz"}});
            const auto kept = entries(*later, "minecraft:enchantment");
            require(kept.size() == base.size() + 3 && kept[base.size()] == "old:gone" && kept[base.size() + 1] == "aaa:zz" &&
                    kept.back() == "lab:frost", "saved numbers are stable");
            probe({.version = std::string(bundle.id), .offline_login = true, .compression_threshold = 256, .data = data},
                  [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
                for (const bool core : {true, false}) {
                    Client client{co_await pace::tcp::connect(endpoint), 256};
                    const ExperimentOffer both{experiment, {}, {}, {}}; // only alone they are compared with a recording
                    co_await client.login(version, false, experiment.empty() ? nullptr : &both);
                    Writer selection;
                    std::vector<std::string_view> known{"core"};
                    for (const auto name : data::split_experiments(experiment)) known.push_back(name);
                    if (!core) known.clear();
                    selection.varint(7).varint(static_cast<int>(known.size()));
                    for (const auto name : known) selection.string("minecraft").string(name).string(bundle.game_version);
                    const auto request = client.frame(selection);
                    co_await client.socket.write_all(request);
                    std::size_t sent = 0;
                    for (const auto& registry : data->registries) {
                        const auto packet = co_await client.next();
                        protocol::Reader r(packet);
                        require(r.u8() == 7 && r.string() == registry.registry &&
                                r.varint() == static_cast<int>(registry.entries.size()), "registry in order");
                        for (const auto name : registry.entries) {
                            const bool own = name.starts_with("lab:") || name.starts_with("aaa:") ||
                                (registry.registry == "minecraft:painting_variant" && name == "minecraft:kebab");
                            require(r.string() == name && r.boolean() == (own || !core), "only unknown definitions are sent to a client with the pack");
                            sent += own;
                            if (!own && core) continue;
                            const auto value = protocol::nbt::read_network(r);
                            require(value.has_value(), "definition");
                            if (name == "minecraft:kebab")
                                require(value->find("width")->integer() == 2, "the replaced definition wins");
                        }
                        require(!r.remaining(), "registry ends with the last entry");
                    }
                    require(sent == 4, "four definitions come from the pack");
                    (void)co_await client.next(); // tags
                    require(co_await client.next() == bytes({3}), "server finished configuration");
                    const auto ack = client.frame(Writer().varint(3));
                    co_await client.socket.write_all(ack);
                    co_await client.closed();
                    require(host.joins.back().registry_layout == net::RegistryLayout::standard, "the same numbers on both paths");
                }
            });
        }
    }
}
CIRCUIT_TEST("a user pack named vanilla cannot enable complete registry transmission") {
    const UserPack pack;
    for (const int version : {769, 772}) {
        const auto& bundle = **contracts::BundleRegistry::find(version == 769 ? "java-1.21.4" : "java-1.21.8");
        auto loaded = server::load_server_data(bundle, {{}, {pack.folder()}});
        require(loaded.has_value(), loaded ? "" : loaded.error());
        const auto data = std::make_shared<const server::ServerData>(std::move(*loaded));
        require(data->packs && data->packs->packs().size() == 1 && data->packs->packs().front().name == "vanilla",
                "synthetic user pack has the same name as the built-in pack");
        require(data->registry_packets().empty() && !server::project_registries(version, *data->packs, data->registries),
                "same name does not authenticate the pack");
        require(!server::load_server_data(bundle, {pack.folder() / "pack.mcmeta", {}}), "unknown jar identity rejected");
        probe({.version = std::string(bundle.id), .offline_login = true, .compression_threshold = 256, .data = data},
              [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            Client client{co_await pace::tcp::connect(endpoint), 256};
            co_await client.login(version);
            const auto selection = client.frame(Writer().varint(7).varint(0));
            co_await client.socket.write_all(selection);
            co_await client.registries(version, false);
            const auto ack = client.frame(Writer().varint(3));
            co_await client.socket.write_all(ack);
            co_await client.closed();
            require(host.joins.size() == 1 && host.joins.front().registry_layout == net::RegistryLayout::minimal,
                    "a user pack keeps the minimal fallback and its IDs");
        });
    }
}

CIRCUIT_TEST("experimental login shares only the ordered pair and keeps standard IDs on both protocols") {
    // SHA-256 over unframed feature and known-pack packets from independent
    // official cold starts and restarts, with one experiment at a time.
    constexpr ExperimentOffer profiles[]{
        {"minecart_improvements", "a7b489232ed4452fde7cce74ab3635574a59e401e476656c4b9ffa6af832069f",
         "58792eedec59e0167b8c27c91da33beeedd8ca8ee57da1f77562f8a94b80ccdb",
         "61b56613beeeaff91e004b86d05fcfb2cff5d5d3cf59bd69805601169b7c0600"},
        {"redstone_experiments", "9d140fbf961681b15a2d20637d3ff67ae3b33d935e20a938c154f28c4ceee687",
         "5aeeba6bd7e8cde6c474c472072985a59775e18eddaeca0facd6e4ac68380c19",
         "d0f927c95ae61be1fd4e869487e3aee4aa3c8572fb3411560b319e0eb00c1374"},
        {"trade_rebalance", "2fa5985e7be09dbd693f337d9d53dbbfb70804bc097d8bb42b17d0235f8d0124",
         "37cc7408b8840ac7088999ae0b35a00e3bf0729190e06fa1f471dd366d4efb47",
         "15f38c4a3ba9087698cd7d0d48cf0c5bbc573cf284844f8046c4040c6c5dd133"},
    };
    for (const int version : {769, 772}) {
        const auto* jar = test::official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& bundle = **contracts::BundleRegistry::find(version == 769 ? "java-1.21.4" : "java-1.21.8");
        for (const auto& profile : profiles) {
            auto loaded = server::load_experimental_server_data(bundle, {jar, {}}, profile.name);
            require(loaded.has_value(), loaded ? "" : loaded.error());
            const auto data = std::make_shared<const server::ServerData>(std::move(*loaded));
            const auto definitions = data->registry_packets();
            using Pack = std::array<std::string_view, 3>;
            const Pack core{"minecraft", "core", bundle.game_version};
            const Pack extra{"minecraft", profile.name, bundle.game_version};
            const Pack wrong{"minecraft", profile.name, version == 769 ? "1.21.8" : "1.21.4"};
            const Pack other{"probe", profile.name, bundle.game_version};
            const std::vector<std::pair<std::vector<Pack>, bool>> choices{
                {{core, extra}, true}, {{}, false}, {{core}, false}, {{extra}, false}, {{extra, core}, false},
                {{core, extra}, true}, {{core, extra}, true}, {{core, core}, false}, {{core, extra, extra}, false},
                {{core, wrong}, false}, {{core, other}, false},
            };
            for (const int threshold : {-1, 0, 1, 256}) {
                probe({.version = std::string(bundle.id), .offline_login = true, .compression_threshold = threshold, .data = data},
                      [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
                    for (const auto& [packs, shared] : choices) {
                        Client client{co_await pace::tcp::connect(endpoint), threshold};
                        co_await client.login(version, false, &profile);
                        Writer selection;
                        selection.varint(7).varint(static_cast<int>(packs.size()));
                        for (const auto& [ns, key, release] : packs) selection.string(ns).string(key).string(release);
                        const auto request = client.frame(selection);
                        co_await client.socket.write_all(request);
                        co_await configured(client, version, *data, shared, definitions);
                        const auto ack = client.frame(Writer().varint(3));
                        co_await client.socket.write_all(ack);
                        co_await client.closed();
                    }
                    require(host.joins.size() == choices.size() && std::ranges::all_of(host.joins, [](const auto& join) {
                                return join.registry_layout == net::RegistryLayout::standard;
                            }), "shared and full experimental connections use the same numeric IDs");
                });
            }
            probe({.version = std::string(bundle.id), .offline_login = true, .compression_threshold = 0, .data = data},
                  [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
                for (bool repeat : {false, true}) {
                    Client client{co_await pace::tcp::connect(endpoint), 0};
                    co_await client.login(version, false, &profile);
                    Writer selection;
                    selection.varint(7).varint(2).string("minecraft").string("core").string(bundle.game_version)
                             .string("minecraft").string(profile.name);
                    if (repeat) selection.string(bundle.game_version);
                    const auto request = client.frame(selection);
                    co_await client.socket.write_all(request);
                    if (repeat) {
                        co_await configured(client, version, *data, true, definitions);
                        co_await client.socket.write_all(request);
                    }
                    // A repeated selection is not answered with a text: after
                    // the offer to finish the client would not read it
                    // (join/early, "selected, selection").
                    if (!repeat) {
                        const auto error = co_await client.next();
                        protocol::Reader reader(error);
                        require(reader.u8() == 2 && protocol::nbt::read_network(reader) && !reader.remaining(),
                                "truncated experimental selection disconnected");
                    }
                    co_await client.closed();
                }
                require(host.joins.empty(), "malformed configuration cannot enter play");
            });
        }
    }
}

CIRCUIT_TEST("external packs and injected or stale data cannot activate an experiment") {
    const UserPack pack;
    constexpr auto name = "trade_rebalance";
    const auto folder = pack.root / name;
    std::filesystem::rename(pack.folder(), folder);
    for (const int version : {769, 772}) {
        const auto* jar = test::official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& bundle = **contracts::BundleRegistry::find(version == 769 ? "java-1.21.4" : "java-1.21.8");
        const data::PackOptions overlay{jar, {folder}};
        require(!server::load_experimental_server_data(bundle, {{}, {folder}}, name) &&
                !server::load_experimental_server_data(bundle, {folder / "pack.mcmeta", {}}, name),
                "overlays and unverified sources cannot enable an experiment");
        require(server::data_report(bundle, overlay, name).has_value(), "reports can still inspect overlays");
        auto regular = server::load_server_data(bundle, overlay);
        require(regular && regular->packs && regular->packs->packs().back().name == name &&
                regular->packs->builtin_experiment().empty() && regular->experiment().empty() &&
                !regular->experiment_protocol() && !regular->registry_packets().empty(),
                "an ordinary overlay named after an experiment stays ordinary");
        require(!server::project_registries(version, *regular->packs, regular->registries, name),
                "a same-name external pack lacks built-in provenance");
        const auto rejected = [&](const std::shared_ptr<server::ServerData>& candidate, std::string_view id = {}) {
            try {
                net::BoundedInbox inbox;
                net::Server wrong({{}}, inbox, {.version = std::string(id.empty() ? bundle.id : id),
                                                 .offline_login = true, .data = candidate});
            } catch (const std::invalid_argument&) {
                return true;
            }
            return false;
        };
        auto loaded = server::load_experimental_server_data(bundle, {jar, {}}, name);
        require(loaded.has_value(), loaded ? "" : loaded.error());
        const auto active = std::make_shared<server::ServerData>(std::move(*loaded));
        require(rejected(active, version == 769 ? "java-1.21.8" : "java-1.21.4"),
                "a verified experiment cannot be offered by a listener for the other protocol");
        std::swap(active->packs, regular->packs);
        require(rejected(active), "same-name external data cannot replace a verified experiment");
        std::swap(active->packs, regular->packs);
        const auto injected = std::make_shared<server::ServerData>();
        injected->registries = active->registries;
        injected->packs = std::move(active->packs);
        require(injected->experiment().empty() && !injected->experiment_protocol() && rejected(injected),
                "inspection data alone cannot supply a prepared experiment");
        active->packs = std::move(injected->packs);
        require(!active->tags.empty() && active->tags.front().tags.size() > 1, "two tags to reorder");
        std::swap(active->tags.front().tags[0], active->tags.front().tags[1]);
        require(rejected(active), "a stale tag layout is rejected");
        std::swap(active->tags.front().tags[0], active->tags.front().tags[1]);
        active->game = regular->game;
        require(rejected(active), "data from another selection cannot use the experiment");
    }
}

CIRCUIT_TEST("invalid or incomplete configuration never admits a player") {
    probe({.offline_login = true, .compression_threshold = 0}, [](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        for (int stage = 0; stage < 11; ++stage) {
            Client client{co_await pace::tcp::connect(endpoint), 0};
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
                if (stage == 2) {
                    // A finish before the selection is ignored ("offered, finish").
                    const auto early = client.frame(Writer().varint(3));
                    co_await client.socket.write_all(early);
                    co_await client.socket.write_all(packs);
                    co_await client.registries(772, false);
                    co_await client.socket.close_gracefully();
                    continue;
                }
                if (stage == 3) invalid = protocol::encode_frame(settings(2), 0);
                if (stage == 4) invalid = client.frame(Writer().varint(7).varint(65));
                if (stage == 5) invalid = client.frame(Writer().varint(7).varint(1).string("minecraft"));
                if (stage == 6) invalid = client.frame(Writer().varint(7).varint(1).string("minecraft").string("core").string("1.21.8").u8(0));
                if (stage == 7) {
                    co_await client.socket.write_all(packs);
                    co_await client.registries(772, false);
                    invalid = client.frame(Writer().varint(7).varint(1).string("minecraft").string("core").string("1.21.8"));
                }
                if (stage == 8) { // A valid prefix cannot hide a truncated second entry.
                    invalid = client.frame(Writer().varint(7).varint(2).string("minecraft").string("core").string("1.21.8")
                                           .string("probe").string("extra"));
                }
                if (stage == 9 || stage == 10) {
                    const auto exact = client.frame(Writer().varint(7).varint(1).string("minecraft").string("core").string("1.21.8"));
                    co_await client.socket.write_all(exact);
                    co_await client.registries(772, true);
                    invalid = stage == 9 ? exact : packs;
                }
                co_await client.socket.write_all(invalid);
                // Once the server has offered to finish, it leaves without a
                // text ("selected, selection").
                if (stage < 7 || stage == 8) {
                    const auto error = co_await client.next();
                    protocol::Reader reader(error);
                    require(reader.u8() == 2 && protocol::nbt::read_network(reader).has_value() && !reader.remaining(), "configuration disconnect");
                }
                co_await client.closed();
            }
        }
        require(host.joins.empty() && host.leaves.empty(), "no partial session published");
    });
}

CIRCUIT_TEST("offline mode rejects invalid names and mismatched versions before compression") {
    probe({.offline_login = true}, [](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        // As both official releases answer. The bound lies between 753 and 754.
        const std::pair<Bytes, std::string_view> requests[]{
            {hello(769), R"({"translate":"multiplayer.disconnect.incompatible","with":["1.21.8"]})"},
            {hello(754), R"({"translate":"multiplayer.disconnect.incompatible","with":["1.21.8"]})"},
            {hello(753), R"({"translate":"multiplayer.disconnect.outdated_client","with":["1.21.8"]})"},
            {hello(772, "bad name!"), R"({"translate":"disconnect.genericReason","with":["Internal Exception: )"
                                     R"(java.lang.IllegalStateException: Invalid characters in username"]})"}};
        for (const auto& [request, text] : requests) {
            Client client{co_await pace::tcp::connect(endpoint), -1};
            co_await client.socket.write_all(request);
            const auto failure = co_await client.next();
            protocol::Reader reader(failure);
            require(reader.u8() == 0 && reader.string() == text && !reader.remaining(), "Login Disconnect");
            co_await client.closed();
        }
        require(host.joins.empty(), "no player delivered");
    });
}

CIRCUIT_TEST("a full server rejects login before compression and accepts new logins when a player leaves") {
    for (const int version : {769, 772}) {
        const auto release = version == 769 ? "java-1.21.4" : "java-1.21.8";
        for (const int threshold : {-1, 0, 256}) {
            auto online = std::make_shared<std::atomic_uint32_t>(1);
            probe({.version = release, .max_players = 1, .offline_login = true, .compression_threshold = threshold,
                   .online_players = online}, [=](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
                for (const auto name : {"Guest", "Steve"}) {
                    Client client{co_await pace::tcp::connect(endpoint), -1};
                    const auto request = hello(version, name);
                    co_await client.socket.write_all(request);
                    const auto failure = co_await client.next();
                    protocol::Reader reader(failure);
                    require(reader.u8() == 0 && reader.string() == R"({"translate":"multiplayer.disconnect.server_full"})" &&
                            !reader.remaining(), "translated full server response must be the first login packet");
                    co_await client.closed();
                }
                require(host.joins.empty(), "no full login reached play");
                online->store(0, std::memory_order_relaxed);
                Client retry{co_await pace::tcp::connect(endpoint), threshold};
                co_await retry.login(version);
            });
        }
    }
}

CIRCUIT_TEST("a server listing snapshot never changes the admission decision") {
    for (const int version : {769, 772}) {
        const auto count = std::make_shared<std::atomic_uint32_t>(1);
        const auto source = std::make_shared<net::PlayerListingSource>();
        source->store(std::make_shared<const net::PlayerListing>());
        probe({.version = version == 769 ? "java-1.21.4" : "java-1.21.8", .max_players = 1, .offline_login = true,
               .compression_threshold = -1, .online_players = count, .player_listing = source},
              [=](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            Client first{co_await pace::tcp::connect(endpoint), -1};
            const auto request = hello(version);
            co_await first.socket.write_all(request);
            const auto reply = co_await first.next();
            protocol::Reader reader(reply);
            require(reader.u8() == 0 && reader.string() == R"({"translate":"multiplayer.disconnect.server_full"})" &&
                    !reader.remaining(), "an empty sample grants no extra slot");
            co_await first.closed();
            count->store(0);
            source->store(std::make_shared<const net::PlayerListing>(net::PlayerListing{1, {std::nullopt}}));
            Client retry{co_await pace::tcp::connect(endpoint), -1};
            co_await retry.login(version);
            require(host.joins.empty(), "login can progress to configuration while the sample still looks full");
        });
    }
}

CIRCUIT_TEST("a status-only listener does not silently enable offline identities") {
    probe({}, [](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        Client client{co_await pace::tcp::connect(endpoint), -1};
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
              [=](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            const auto information = bytes({15, 0, 5, 'e', 'n', '_', 'u', 's', 3, 0, 1, 127, 1, 0, 1, 0});
            const auto brand = protocol::as_bytes("\x18\x02\x0fminecraft:brand\x06" "fabric");
            const auto packs = protocol::as_bytes(version == 769 ? "\x18\x07\x01\x09minecraft\x04" "core\x06" "1.21.4"
                                                                 : "\x18\x07\x01\x09minecraft\x04" "core\x06" "1.21.8");
            const auto batch = Writer().raw(brand).raw(information).raw(packs).take();
            const auto ack = bytes({1, 3});
            for (std::size_t i = 0; i < 2; ++i) {
                Client client{co_await pace::tcp::connect(endpoint), -1};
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

CIRCUIT_TEST("configuration keeps the last valid server listing choice and defaults to private on reconnect") {
    for (const int version : {769, 772}) {
        const auto release = version == 769 ? "java-1.21.4" : "java-1.21.8";
        probe({.version = release, .offline_login = true, .compression_threshold = -1},
              [=](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            const auto choice = [](unsigned allow) {
                return bytes({15, 0, 5, 'e', 'n', '_', 'U', 'S', 2, 0, 1, 127, 1, 0, allow, 0});
            };
            // Any byte above 0 is a yes, as in the recorded inputs.
            const std::array<std::optional<unsigned>, 4> choices{1, 0, 3, std::nullopt};
            for (const auto expected : choices) {
                Client client{co_await pace::tcp::connect(endpoint), -1};
                co_await client.login(version);
                Writer batch;
                if (expected) batch.raw(choice(*expected ? 0 : 1));
                const auto selection = client.frame(Writer().varint(7).varint(0));
                co_await client.socket.write_all(batch.raw(selection).bytes());
                co_await client.registries(version, false);
                Writer finish;
                if (expected) finish.raw(choice(*expected));
                const auto ack = client.frame(Writer().varint(3));
                co_await client.socket.write_all(finish.raw(ack).bytes());
                co_await client.closed();
                require(!host.joins.empty() && host.joins.back().allow_server_listings == (expected.value_or(0) != 0),
                        "latest completed settings apply to this connection only");
            }
            require(host.joins.size() == 4, "all four valid configurations admitted");
            for (auto field : {15, 16}) {
                Client client{co_await pace::tcp::connect(endpoint), -1};
                co_await client.login(version);
                auto invalid = choice(1);
                if (field == 16) {
                    invalid.front() = std::byte{16};
                    invalid.push_back(std::byte{0});
                } else invalid[field] = std::byte{3};
                co_await client.socket.write_all(invalid);
                const auto reply = co_await client.next();
                require(!reply.empty() && reply.front() == std::byte{2}, "bad particles or trailing bytes rejected");
                co_await client.closed();
            }
            require(host.joins.size() == 4, "invalid settings publish no new join");
        });
    }
}

CIRCUIT_TEST("offline chat visibility survives configuration and resets on a fresh connection") {
    for (const int version : {769, 772}) {
        const auto release = version == 769 ? "java-1.21.4" : "java-1.21.8";
        probe({.version = release, .offline_login = true, .compression_threshold = 256},
              [=](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            const auto choice = [](int visibility) {
                return Writer().varint(0).string("en_us").i8(4).varint(visibility).boolean(true)
                               .u8(127).varint(1).boolean(false).boolean(false).varint(0).take();
            };
            std::size_t accepted = 0;
            for (const int initial : {0, 1, 2, -1, 3}) {
                Client client{co_await pace::tcp::connect(endpoint), 256};
                co_await client.login(version);
                Writer batch;
                if (initial != -1) batch.raw(protocol::encode_frame(choice(initial), 256));
                if (initial == 3) {
                    co_await client.socket.write_all(batch.bytes());
                    const auto reply = co_await client.next();
                    require(!reply.empty() && reply.front() == std::byte{2}, "invalid chat visibility disconnect");
                    co_await client.closed();
                    require(host.joins.size() == accepted, "invalid setting cannot publish a join");
                    continue;
                }
                batch.raw(client.frame(Writer().varint(7).varint(0)));
                co_await client.socket.write_all(batch.bytes());
                co_await client.registries(version, false);
                Writer finish;
                if (initial == 0) finish.raw(protocol::encode_frame(choice(2), 256));
                finish.raw(client.frame(Writer().varint(3)));
                co_await client.socket.write_all(finish.bytes());
                co_await client.closed();
                const int expected = initial == 0 ? 2 : initial == -1 ? 0 : initial;
                ++accepted;
                require(host.joins.size() == accepted && host.joins.back().chat_visibility == expected,
                        "retain the latest value, default to full chat after reconnect");
            }
        });
    }
}

CIRCUIT_TEST("offline login requires an exact login acknowledgement before configuration") {
    probe({.offline_login = true, .compression_threshold = -1}, [](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        const auto start = hello(772);
        const auto invalid_ack = bytes({2, 3, 1});
        for (const bool send_invalid : {false, true}) {
            Client client{co_await pace::tcp::connect(endpoint), -1};
            co_await client.socket.write_all(start);
            const auto success = co_await client.next();
            require(!success.empty() && success.front() == std::byte{2}, "login succeeded");
            if (send_invalid) {
                co_await client.socket.write_all(invalid_ack);
                // No text follows ("accepted, acknowledged with more").
                co_await client.closed();
            } else {
                co_await client.socket.close_gracefully();
            }
        }
        require(host.joins.empty(), "no admission without configuration");
    });
}

CIRCUIT_TEST("a client that holds the configuration acknowledgement is asked once and leaves without an answer") {
    probe({.timeout = 500ms, .offline_login = true}, [](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        Client client{co_await pace::tcp::connect(endpoint), 256};
        co_await client.login(772);
        const auto packs = client.frame(Writer().varint(7).varint(0));
        co_await client.socket.write_all(packs);
        co_await client.registries(772, false);
        const auto question = co_await client.next();
        require(question.size() == 9 && question.front() == std::byte{4}, "a question after half the time");
        co_await client.closed();
        require(host.joins.empty(), "timed out before handoff");
    });
}

CIRCUIT_TEST("a finish already read with the pack selection cannot acknowledge the server finish") {
    // Pre-feed this transcript to avoid assumptions about TCP read boundaries.
    pace::run(pace::with_deadline(pace::deadline::after(5s), [](pace::io_context& io) -> pace::task<void> {
        const auto* bundle = contracts::BundleRegistry::find("java-1.21.8").value();
        net::Login login(*bundle, {.timeout = 500ms, .offline_login = true, .compression_threshold = -1});
        auto listener = pace::tcp::listen(io, {"127.0.0.1", 0});
        auto client = co_await pace::tcp::connect(listener.local_endpoint());
        auto socket = co_await listener.accept();
        protocol::FrameDecoder handshake;
        const auto transcript = Writer().raw(hello(772))
            .raw(protocol::encode_frame(Writer().varint(3).bytes()))
            .raw(protocol::encode_frame(Writer().varint(7).varint(0).bytes()))
            .raw(protocol::encode_frame(settings(0)))
            .raw(protocol::encode_frame(Writer().varint(3).bytes())).take();
        require(handshake.feed(transcript).has_value() && handshake.next().value().has_value(), "consumed only the handshake");
        net::PacketStream stream(std::move(socket));
        auto request = co_await login.run(stream, handshake, 772, false);
        require(request.has_value(), "the login itself is complete");
        request = co_await login.configure(stream, std::move(*request));
        require(!request, "the client never received our finish");
    }));
}

CIRCUIT_TEST("encrypted reads preserve the ciphertext tail of the final plaintext packet") {
    pace::run(pace::with_deadline(pace::deadline::after(5s), [](pace::io_context& io) -> pace::task<void> {
        auto listener = pace::tcp::listen(io, {"127.0.0.1", 0});
        auto client = co_await pace::tcp::connect(listener.local_endpoint());
        auto socket = co_await listener.accept();
        const auto secret = auth::random_bytes(16);
        const auto ack = bytes({3});
        const auto information = settings(1);
        const auto plain = Writer().raw(protocol::encode_frame(ack, 0)).raw(protocol::encode_frame(information, 0)).take();
        const auto key = bytes({1, 1});
        for (const std::size_t split : std::array<std::size_t, 4>{0, 1, plain.size() - 1, plain.size()}) {
            net::PacketStream stream(std::move(socket));
            auto encrypted = plain;
            auth::Cfb8(secret, auth::Cfb8::Direction::encrypt).apply(encrypted);
            // Pre-feed a known boundary independently of TCP segmentation.
            const auto batch = Writer().raw(key).raw(std::span(encrypted).first(split)).take();
            require(stream.decoder.feed(batch).has_value(), "buffered transmission");
            const auto last = co_await stream.read();
            require(last && last->size() == 1 && last->front() == std::byte{1}, "plaintext frame");
            stream.enable_encryption(secret);
            stream.decoder.set_compression(0);
            if (split < encrypted.size()) co_await client.write_all(std::span(encrypted).subspan(split));
            require(co_await stream.read() == ack, "encrypted acknowledgement");
            require(co_await stream.read() == information, "following encrypted settings");
            socket = std::move(stream.socket());
        }
    }));
}

namespace {
using Verification = std::expected<net::Identity, auth::error>;

net::Identity verified_profile() {
    return {"01234567-89ab-cdef-0123-456789abcdef", "Verified", true,
            {{"textures", "dGV4dHVyZXM=", "c2ln"}, {"other", "value", std::nullopt}}};
}

enum class KeyFault { none, wrong_token, short_secret, trailing_data, wrong_packet };

struct Exchange {
    Bytes der;
    std::string digest;
};

pace::task<Exchange> exchange(Client& client, int version, bool pipeline = false, KeyFault fault = KeyFault::none) {
    const auto start = hello(version, "claimed");
    co_await client.socket.write_all(start);
    const auto challenge = co_await client.next();
    protocol::Reader r(challenge);
    require(r.varint() == 1 && r.string(20) == "", "empty server id in encryption request");
    auto der = r.prefixed_bytes(1024).value();
    auto token = r.prefixed_bytes(64).value();
    require(token.size() == 4 && r.boolean().value() && !r.remaining(), "online authentication requested");

    const auto secret = auth::random_bytes(fault == KeyFault::short_secret ? 15 : 16);
    if (fault == KeyFault::wrong_token) token.front() ^= std::byte{1};
    Writer reply;
    reply.varint(fault == KeyFault::wrong_packet ? 3 : 1).prefixed_bytes(auth::rsa_encrypt(der, secret).value())
         .prefixed_bytes(auth::rsa_encrypt(der, token).value());
    if (fault == KeyFault::trailing_data) reply.u8(0);
    auto response = protocol::encode_frame(reply.bytes());
    if (fault == KeyFault::none) {
        client.in.emplace(secret, auth::Cfb8::Direction::decrypt);
        client.out.emplace(secret, auth::Cfb8::Direction::encrypt);
        if (pipeline) {
            auto ack = client.frame(Writer().varint(3));
            client.out->apply(ack);
            response.insert(response.end(), ack.begin(), ack.end());
        }
    }
    co_await client.socket.write_all(response);
    const auto digest = auth::login_hash("", secret, der);
    co_return Exchange{std::move(der), digest};
}

pace::task<void> send_encrypted(Client& client, Bytes frames) {
    client.out->apply(frames);
    co_await client.socket.write_all(frames);
}

pace::task<void> accepted(Client& client, int version, bool pipeline = false, std::string_view expected_name = "Verified") {
    if (client.threshold >= 0) {
        const auto compression = co_await client.next();
        protocol::Reader r(compression);
        require(r.varint() == 3 && r.varint() == client.threshold && !r.remaining(), "encrypted Set Compression");
        client.decoder.set_compression(client.threshold);
    }
    const auto success = co_await client.next();
    protocol::Reader r(success);
    const auto expected = verified_profile();
    require(r.varint() == 2 && r.uuid().value().text() == expected.uuid && r.string() == expected_name,
            "authenticated identity on the wire");
    require(r.varint() == 2 && r.string() == "textures" && r.string() == "dGV4dHVyZXM=" && r.boolean().value() &&
            r.string() == "c2ln" && r.string() == "other" && r.string() == "value" && !r.boolean().value() && !r.remaining(),
            "signed and unsigned properties in order");
    if (!pipeline) co_await send_encrypted(client, client.frame(Writer().varint(3)));
    co_await client.offer(version);
}

pace::task<void> disconnected(Client& client, std::string_view reason) {
    const auto packet = co_await client.next();
    protocol::Reader r(packet);
    require(r.varint() == 0 && r.string().value().contains(reason) && !r.remaining(), "login disconnect in the correct phase");
    co_await client.closed();
}
} // namespace

namespace {
// Captured body hashes for the same operator-supplied, synthetic empty ZIP
// on both releases. A probe only sends resource states and never fetches it.
constexpr auto resource_url = "http://127.0.0.1:25959/circuit-offer-empty.zip";
constexpr auto optional_offer = "933caab1305b54d1b8861bf51c880722c6efc24d2cd274611fbb9c4d808a7124";
constexpr auto required_offer = "004f2e8d484cf1940aa9a054713115d8034117c659c26b9ac99a6986dc41a525";
constexpr auto derived_offer = "420a2c90f17ad4b053d7c7b6a2bc1d6ba952a9c93ad1aeee844194b2237bc560";
constexpr auto required_disconnect = "3f80fde762ea0a5df1edd8111547ed0af48df459b944387001fa05673d2d39e6";

net::ResourcePackOffer local_resource(bool required) {
    return net::make_resource_pack_offer(resource_url, "f5aa2aaa-2418-4779-8601-aa55dec78039",
                                         "b04f3ee8f5e43fa3b162981b50bb72fe1acabb33", required, "Circuit local test");
}

Bytes choose_core(Client& client, int version, bool core) {
    Writer w;
    w.varint(7).varint(core ? 1 : 0);
    if (core) w.string("minecraft").string("core").string(version == 769 ? "1.21.4" : "1.21.8");
    return client.frame(w);
}

Bytes disposition(Client& client, protocol::Uuid uuid, int state) {
    return client.frame(Writer().varint(6).uuid(uuid).varint(state));
}

pace::task<void> receive_resource(Client& client, int version, bool core, std::string_view expected) {
    co_await client.login(version);
    const auto selection = choose_core(client, version, core);
    co_await client.socket.write_all(selection);
    co_await client.registries(version, core, false);
    const auto offer = co_await client.next();
    require(storage::sha256_hex(offer) == expected, "resource push follows the selected registry and tag layout");
}
} // namespace

CIRCUIT_TEST("login and configuration refusals reach EOF with pipelined input still on the socket") {
    for (const int version : {769, 772}) {
        net::ListenerConfig config{.version = version == 769 ? "java-1.21.4" : "java-1.21.8", .offline_login = true,
                                   .compression_threshold = 256, .resource_pack = local_resource(true)};
        probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            for (bool pack : {false, true}) {
                Client client{co_await pace::tcp::connect(endpoint), 256};
                Writer batch;
                if (pack) {
                    co_await receive_resource(client, version, true, required_offer);
                    batch.raw(disposition(client, config.resource_pack->id, 1));
                } else batch.raw(hello(version, "Steve", 3));
                // More than one read_packet buffer, all sent before the refusal.
                const auto tail = protocol::encode_frame(settings(1), 256);
                for (int i = 0; i < 100; ++i) batch.raw(tail);
                co_await client.socket.write_all(batch.bytes());
                const auto reply = co_await client.next();
                if (pack) require(storage::sha256_hex(reply) == required_disconnect, "mandatory decline after compression");
                else require(reply == Writer().u8(0).string(R"({"translate":"multiplayer.disconnect.transfers_disabled"})").take(),
                             "transfer refused before compression");
                co_await client.closed();
            }
            require(host.joins.empty() && host.leaves.empty(), "neither refusal reached play");
        });
    }
}

CIRCUIT_TEST("resource pack dispositions preserve the negotiated layout and only mandatory refusal disconnects") {
    struct Trial { std::vector<int> states; bool other_id{}; };
    const std::vector<Trial> trials{{{0}}, {{1}}, {{2}}, {{5}}, {{6}}, {{7}}, {{3, 4, 0}}, {{3, 2}}, {{3, 4, 6}},
                                    {{0}, true}, {{1}, true}};
    for (const int version : {769, 772}) {
        for (const int threshold : {-1, 0, 1, 256}) {
            for (const bool required : {false, true}) {
                net::ListenerConfig config{.version = version == 769 ? "java-1.21.4" : "java-1.21.8", .offline_login = true,
                                           .compression_threshold = threshold, .resource_pack = local_resource(required)};
                probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
                    bool core = false;
                    for (const auto& trial : trials) {
                        core = !core;
                        const auto initial = host.joins.size();
                        Client client{co_await pace::tcp::connect(endpoint), threshold};
                        co_await receive_resource(client, version, core, required ? required_offer : optional_offer);
                        auto uuid = config.resource_pack->id;
                        if (trial.other_id) uuid.low ^= 1;
                        Writer batch;
                        for (int state : trial.states) batch.raw(disposition(client, uuid, state));
                        const bool rejected = required && trial.states.back() == 1;
                        if (!rejected) batch.raw(protocol::encode_frame(settings(0), threshold));
                        co_await client.socket.write_all(batch.bytes());
                        const auto reply = co_await client.next();
                        require(host.joins.size() == initial, "waiting for acknowledgement before handoff");
                        if (rejected) {
                            require(storage::sha256_hex(reply) == required_disconnect, "translated configuration disconnect");
                            co_await client.closed();
                            require(host.joins.size() == initial, "no handoff on mandatory decline");
                            continue;
                        }
                        require(reply == bytes({3}), "a terminal response releases finish");
                        const auto ack = client.frame(Writer().varint(3));
                        co_await client.socket.write_all(ack);
                        co_await client.closed();
                        require(host.joins.size() == initial + 1 && host.joins.back().locale == "fr_fr", "late settings survived");
                        require(host.joins.back().registry_layout == (core ? net::RegistryLayout::standard : net::RegistryLayout::minimal),
                                "resource status does not change the registry layout");
                    }
                });
            }
        }
    }
}

CIRCUIT_TEST("resource pack follows complete definitions and configured tags with or without shared core") {
    for (const int version : {769, 772}) {
        const auto* jar = test::official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) return;
        const auto& bundle = **contracts::BundleRegistry::find(version == 769 ? "java-1.21.4" : "java-1.21.8");
        auto loaded = server::load_server_data(bundle, data::PackOptions{jar, {}});
        require(loaded.has_value(), loaded ? "" : loaded.error());
        const auto data = std::make_shared<server::ServerData>(std::move(*loaded));
        net::ListenerConfig config{.version = std::string(bundle.id), .offline_login = true, .data = data,
                                   .resource_pack = net::make_resource_pack_offer(resource_url)};
        probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            for (bool core : {false, true}) {
                Client client{co_await pace::tcp::connect(endpoint), 256};
                co_await client.login(version);
                const auto selected = choose_core(client, version, core);
                co_await client.socket.write_all(selected);
                co_await configured(client, version, *data, core, data->registry_packets(), false);
                const auto offer = co_await client.next();
                require(storage::sha256_hex(offer) == derived_offer, "URL-only resource packet with derived ID");
                const auto decline = disposition(client, config.resource_pack->id, 1);
                co_await client.socket.write_all(decline);
                const auto finish = co_await client.next();
                require(finish == bytes({3}), "decline accepted for optional pack");
                const auto ack = client.frame(Writer().varint(3));
                co_await client.socket.write_all(ack);
                co_await client.closed();
            }
            require(host.joins.size() == 2 && host.joins[0].registry_layout == net::RegistryLayout::standard &&
                    host.joins[1].registry_layout == net::RegistryLayout::standard, "both configured layouts keep full IDs");
        });
    }
}

CIRCUIT_TEST("resource pack intermediate states and silent clients remain subject to the configuration deadline") {
    for (int state : {-1, 3, 4}) {
        net::ListenerConfig config{.timeout = 500ms, .offline_login = true, .resource_pack = local_resource(true)};
        probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            Client client{co_await pace::tcp::connect(endpoint), 256};
            co_await receive_resource(client, 772, false, required_offer);
            if (state >= 0) {
                const auto pending = disposition(client, config.resource_pack->id, state);
                co_await client.socket.write_all(pending);
            }
            const auto asked = co_await client.next();
            require(asked.size() == 9 && asked.front() == std::byte{4}, "a silent client is asked once");
            const auto disconnect = co_await client.next();
            protocol::Reader reader(disconnect);
            require(reader.u8() == 2, "a disconnect of the configuration");
            const auto shown = protocol::nbt::read_network(reader);
            const auto* key = shown ? shown->find("translate") : nullptr;
            require(key && key->text() == "disconnect.timeout" && !reader.remaining(), "the recorded reason (join/latency)");
            co_await client.closed();
            require(host.joins.empty(), "neither finish nor play before timeout");
        });
    }
}

CIRCUIT_TEST("a player who answers keeps the configuration open for as long as the pack question takes") {
    for (bool wrong : {false, true}) {
        net::ListenerConfig config{.timeout = 400ms, .offline_login = true, .resource_pack = local_resource(true)};
        probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            Client client{co_await pace::tcp::connect(endpoint), 256};
            co_await receive_resource(client, 772, false, required_offer);
            for (int i = 0; i < 4; ++i) {
                auto question = co_await client.next();
                require(question.size() == 9 && question.front() == std::byte{4}, "the next question");
                if (wrong && i == 2) question.back() ^= std::byte{1};
                const auto answer = protocol::encode_frame(question, 256);
                co_await client.socket.write_all(answer);
                if (!wrong || i != 2) continue;
                const auto disconnect = co_await client.next();
                protocol::Reader reader(disconnect);
                require(reader.u8() == 2 && protocol::nbt::read_network(reader)->find("translate")->text() == "disconnect.timeout", "another answer");
                co_await client.closed();
                co_return;
            }
            const auto loaded = disposition(client, config.resource_pack->id, 0);
            co_await client.socket.write_all(loaded);
            require(co_await client.next() == bytes({3}), "the configuration finishes after more than its silent time");
            const auto ack = client.frame(Writer().varint(3));
            co_await client.socket.write_all(ack);
            co_await client.closed();
            require(host.joins.size() == 1, "joined");
        });
    }
}

CIRCUIT_TEST("resource pack rejects malformed status, repeated selection and premature configuration finish") {
    net::ListenerConfig config{.offline_login = true, .resource_pack = local_resource(true)};
    const auto uuid = config.resource_pack->id;
    // Recorded with join/early. Without an open offer a second selection only
    // ends the connection, and an early acknowledgement changes nothing.
    const std::string broken = "io.netty.handler.codec.DecoderException: ";
    const auto pack = broken + "Failed to decode packet 'serverbound/minecraft:resource_pack'";
    const std::vector<std::pair<Bytes, std::string>> bad{
        {bytes({6}), pack}, {Writer().u8(6).uuid(uuid).take(), pack}, {Writer().u8(6).uuid(uuid).varint(-1).take(), pack},
        {Writer().u8(6).uuid(uuid).u8(8).take(), pack},
        {Writer().u8(6).uuid(uuid).u8(0).u8(1).take(),
         broken + "java.io.IOException: Packet configuration/serverbound/minecraft:resource_pack was larger than I expected, "
                  "found 1 bytes extra whilst reading packet serverbound/minecraft:resource_pack"},
        {bytes({99}), broken + "Received unknown packet id 99"},
        {Writer().u8(4).i64(7).take(), ""}, {bytes({7, 0}), "closed"},
    };
    probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        for (const auto& [packet, reason] : bad) {
            Client client{co_await pace::tcp::connect(endpoint), 256};
            co_await receive_resource(client, 772, false, required_offer);
            const auto request = protocol::encode_frame(packet, 256);
            co_await client.socket.write_all(request);
            if (reason != "closed") {
                const auto disconnect = co_await client.next();
                protocol::Reader reader(disconnect);
                require(reader.u8() == 2, "a disconnect of the configuration");
                const auto shown = protocol::nbt::read_network(reader);
                const auto* key = shown ? shown->find("translate") : nullptr;
                const auto* with = shown ? shown->find("with") : nullptr;
                require(key && !reader.remaining(), "a translated reason");
                if (reason.empty()) require(key->text() == "disconnect.timeout" && !with, "an answer to no question");
                else require(key->text() == "disconnect.genericReason" && with && with->items().size() == 1 &&
                             with->items()[0].text() == "Internal Exception: " + reason, "recorded reason: " + reason);
            }
            co_await client.closed();
        }
        require(host.joins.empty(), "invalid responses do not admit");
    });
    config.resource_pack->sha1 = "bad";
    bool rejected = false;
    try {
        const auto& b = **contracts::BundleRegistry::find(config.version);
        net::Login invalid(b, config);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "direct invalid listener options rejected at startup");
}

CIRCUIT_TEST("resource pack responses are isolated across simultaneous encrypted clients") {
    net::ListenerConfig config{.compression_threshold = 1, .resource_pack = local_resource(true)};
    config.verify_session = [](const auth::login_request&) -> pace::task<Verification> { co_return verified_profile(); };
    probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        Client first{co_await pace::tcp::connect(endpoint), 1};
        Client second{co_await pace::tcp::connect(endpoint), 1};
        for (auto* client : {&first, &second}) {
            co_await exchange(*client, 772, true);
            co_await accepted(*client, 772, true);
            co_await send_encrypted(*client, choose_core(*client, 772, false));
            co_await client->registries(772, false, false);
            const auto pack = co_await client->next();
            require(storage::sha256_hex(pack) == required_offer, "shared offer with independent cipher states");
        }
        const auto id = config.resource_pack->id;
        co_await send_encrypted(first, disposition(first, id, 3));
        co_await send_encrypted(second, disposition(second, id, 1));
        const auto refusal = co_await second.next();
        require(storage::sha256_hex(refusal) == required_disconnect, "decline closes the second connection only");
        co_await second.closed();
        co_await send_encrypted(first, disposition(first, id, 0));
        const auto finish = co_await first.next();
        require(finish == bytes({3}) && host.joins.empty(), "only the first connection can still join");
        co_await send_encrypted(first, first.frame(Writer().varint(3)));
        co_await first.closed();
        require(host.joins.size() == 1 && host.joins[0].identity.verified, "verified first peer admitted");
    });
}

CIRCUIT_TEST("resource pack replies require an active offer only when the listener is configured") {
    for (const bool enabled : {false, true}) {
        net::ListenerConfig config{.offline_login = true};
        if (enabled) config.resource_pack = local_resource(false);
        probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            Client client{co_await pace::tcp::connect(endpoint), 256};
            co_await client.login(772);
            const auto early = disposition(client, local_resource(false).id, 0);
            co_await client.socket.write_all(early);
            if (enabled) {
                // Ignored ("offered, pack status 0"), so the pack is still offered.
                const auto selection = choose_core(client, 772, false);
                co_await client.socket.write_all(selection);
                co_await client.registries(772, false, false);
                const auto offer = co_await client.next();
                require(!offer.empty() && offer.front() == std::byte{9}, "an early reply cannot claim the pack");
                co_await client.socket.close_gracefully();
                require(host.joins.empty(), "no handoff without an answer to the pack");
            } else {
                const auto selection = choose_core(client, 772, false);
                co_await client.socket.write_all(selection);
                co_await client.registries(772, false);
                const auto ack = client.frame(Writer().varint(3));
                co_await client.socket.write_all(ack);
                co_await client.closed();
                require(host.joins.size() == 1, "an unused known packet keeps its previous behavior");
            }
        });
    }
}

CIRCUIT_TEST("encrypted login authenticates the server digest and preserves profile properties across compression") {
    for (const int version : {769, 772}) {
        for (const int threshold : {-1, 0, 1, 256}) {
            const auto release = version == 769 ? "1.21.4" : "1.21.8";
            std::vector<Exchange> observed;
            net::ListenerConfig config{.version = std::string("java-") + release, .compression_threshold = threshold};
            config.verify_session = [&](const auth::login_request& request) -> pace::task<Verification> {
                co_await pace::this_context().yield();
                require(request.claimed_name == "claimed", "verification uses the client's name");
                observed.push_back({Bytes(request.transport_public_key.begin(), request.transport_public_key.end()), request.server_digest});
                co_return verified_profile();
            };
            probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
                // Reuse the same listener to check that encrypting the first
                // connection didn't change its precomputed registry frames.
                for (const bool pipeline : {false, true}) {
                    const auto previous = host.joins.size();
                    Client client{co_await pace::tcp::connect(endpoint), threshold};
                    const auto expected = co_await exchange(client, version, pipeline);
                    co_await accepted(client, version, pipeline);
                    require(observed.size() == host.joins.size() + 1 && observed.back().der == expected.der &&
                            observed.back().digest == expected.digest, "one verification of this exchange");
                    const bool core = threshold == 1 || threshold == -1;
                    Writer selection;
                    selection.varint(7).varint(core ? 1 : 0);
                    if (core) selection.string("minecraft").string("core").string(release);
                    const auto request = Writer().raw(protocol::encode_frame(settings(0), threshold)).raw(client.frame(selection)).take();
                    co_await send_encrypted(client, request);
                    co_await client.registries(version, core);
                    require(host.joins.size() == previous, "waiting for the encrypted finish");
                    co_await send_encrypted(client, client.frame(Writer().varint(3)));
                    co_await client.closed();
                    require(host.joins.size() == observed.size() && host.leaves.size() == observed.size(), "one handoff and leave");
                    const auto& join = host.joins.back();
                    const auto profile = verified_profile();
                    require(join.peer->protocol() == version && join.identity.name == profile.name && join.identity.verified &&
                            join.identity.uuid == profile.uuid && join.identity.properties == profile.properties,
                            "verified profile replaces the claimed identity");
                    require(join.locale == "fr_fr" && join.main_hand == 0 && join.skin_parts == 0x42 && join.view_distance == 12,
                            "initial settings survive encryption");
                }
            });
        }
    }
}

CIRCUIT_TEST("HTTPS session binds encrypted login to the digest and admits only confirmed profiles on both protocols") {
    for (int version : {769, 772}) {
        net::VerifySession provider;
        net::ListenerConfig config{.version = version == 769 ? "java-1.21.4" : "java-1.21.8", .compression_threshold = 1};
        config.verify_session = [&](const auth::login_request& request) { return provider(request); };
        probe(config, [&](pace::io_context& io, auto endpoint, Host& host) -> pace::task<void> {
            test::SessionServer server(io);
            provider = net::session_verifier(server.options());
            co_await pace::with_task_group([&](pace::task_group& group) -> pace::task<void> {
                const std::array<std::string, 3> responses{
                    "HTTP/1.1 204 No Content\r\n\r\n",
                    server.ok(R"({"id":"0123456789abcdef0123456789abcdef","name":"Other"})"),
                    server.ok(server.profile)};
                for (std::size_t i = 0; i < responses.size(); ++i) {
                    auto reply = group.spawn(server.reply(responses[i]));
                    Client client{co_await pace::tcp::connect(endpoint), config.compression_threshold};
                    const auto key = co_await exchange(client, version);
                    const auto get = co_await std::move(reply);
                    require(get.starts_with("GET /session/minecraft/hasJoined?username=claimed&serverId=" + key.digest +
                                            " HTTP/1.1\r\n"), "hasJoined uses this connection's digest");
                    if (i < 2) {
                        co_await disconnected(client, i == 0 ? "Failed to verify" : "unavailable");
                        require(host.joins.empty(), "no admission after rejection or a mismatched name");
                        continue;
                    }
                    co_await accepted(client, version, false, "Claimed");
                    co_await send_encrypted(client, client.frame(Writer().varint(7).varint(0)));
                    co_await client.registries(version, false);
                    require(host.joins.empty(), "a confirmed profile still needs the finish acknowledgement");
                    co_await send_encrypted(client, client.frame(Writer().varint(3)));
                    co_await client.closed();
                    require(host.joins.size() == 1, "one admission");
                    const auto& identity = host.joins.front().identity;
                    const auto expected = verified_profile();
                    require(identity.verified && identity.uuid == expected.uuid && identity.name == "Claimed" &&
                            identity.properties == expected.properties, "HTTPS identity at the play boundary");
                }

                auto options = server.options();
                options.timeout = 150ms;
                provider = net::session_verifier(options);
                Client stalled{co_await pace::tcp::connect(endpoint), config.compression_threshold};
                (void)co_await exchange(stalled, version);
                auto session = co_await server.accept();
                (void)co_await test::SessionServer::request(session);
                co_await disconnected(stalled, "unavailable");
                require(host.joins.size() == 1, "a stalled session service cannot add another player");
            });
        });
    }
}

CIRCUIT_TEST("invalid encryption responses close before verification or the cipher switch") {
    unsigned calls{};
    net::ListenerConfig config;
    config.verify_session = [&](const auth::login_request&) -> pace::task<Verification> {
        ++calls;
        co_return verified_profile();
    };
    probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        for (const auto fault : {KeyFault::wrong_token, KeyFault::short_secret, KeyFault::trailing_data, KeyFault::wrong_packet}) {
            Client client{co_await pace::tcp::connect(endpoint), -1};
            co_await exchange(client, 772, false, fault);
            co_await disconnected(client, "Invalid encryption");
        }
        require(!calls && host.joins.empty(), "invalid exchange never reaches the verifier or the host");
    });
}

CIRCUIT_TEST("failed verification and invalid profiles disconnect under encryption without offline fallback") {
    unsigned calls{};
    net::ListenerConfig config;
    config.verify_session = [&](const auth::login_request&) -> pace::task<Verification> {
        auto profile = verified_profile();
        switch (++calls) {
        case 1: co_return std::unexpected(auth::error::rejected);
        case 2: co_return std::unexpected(auth::error::unavailable);
        case 3: profile.verified = false; break;
        case 4: profile.uuid = "not-a-uuid"; break;
        case 5: profile.name = "bad name"; break;
        case 6: profile.properties[0].signature = std::string(1025, 'a'); break;
        }
        co_return profile;
    };
    probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        for (const auto reason : {"Failed to verify", "unavailable", "Failed to verify", "invalid profile",
                                  "invalid profile", "invalid profile"}) {
            Client client{co_await pace::tcp::connect(endpoint), -1};
            co_await exchange(client, 772);
            co_await disconnected(client, reason);
        }
        require(calls == 6 && host.joins.empty(), "no failed identity published");
    });
    config.offline_login = true;
    bool rejected = false;
    try {
        Host host;
        pace::io_context io;
        net::Listener server(io, {"127.0.0.1", 0}, host, config);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "cannot enable both online and offline modes");
}

CIRCUIT_TEST("verification inherits the connection deadline and never publishes a late identity") {
    bool entered = false;
    bool completed = false;
    net::ListenerConfig config{.timeout = 500ms};
    config.verify_session = [&](const auth::login_request&) -> pace::task<Verification> {
        entered = true;
        co_await pace::this_context().sleep_for(3s);
        completed = true;
        co_return verified_profile();
    };
    probe(config, [&](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        Client client{co_await pace::tcp::connect(endpoint), -1};
        co_await exchange(client, 772);
        co_await client.closed();
        require(entered && !completed && host.joins.empty(), "the verifier was cancelled");
    });
}

CIRCUIT_TEST("an encrypted peer that leaves during configuration is never admitted") {
    net::ListenerConfig config{.version = "java-1.21.4", .compression_threshold = 1};
    config.verify_session = [](const auth::login_request&) -> pace::task<Verification> { co_return verified_profile(); };
    probe(config, [](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        Client client{co_await pace::tcp::connect(endpoint), 1};
        co_await exchange(client, 769);
        co_await accepted(client, 769);
        co_await send_encrypted(client, client.frame(Writer().varint(7).varint(0)));
        co_await client.registries(769, false);
        co_await client.socket.close_gracefully();
        require(host.joins.empty(), "configuration was never confirmed");
    });
}

CIRCUIT_TEST("interleaved encrypted connections send errors in their own protocol state") {
    net::ListenerConfig config{.compression_threshold = 1};
    config.verify_session = [](const auth::login_request&) -> pace::task<Verification> { co_return verified_profile(); };
    probe(config, [](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        Client first{co_await pace::tcp::connect(endpoint), 1};
        co_await exchange(first, 772);
        co_await accepted(first, 772);
        Client second{co_await pace::tcp::connect(endpoint), 1};
        co_await exchange(second, 772);
        const auto compression = co_await second.next();
        require(compression == bytes({3, 1}), "second compression threshold");
        second.decoder.set_compression(1);
        const auto success = co_await second.next();
        require(!success.empty() && success.front() == std::byte{2}, "second login success");
        co_await send_encrypted(second, second.frame(Writer().varint(3).u8(1)));
        co_await second.closed(); // official servers close without a text here

        co_await send_encrypted(first, protocol::encode_frame(settings(2), 1));
        const auto error = co_await first.next();
        protocol::Reader reader(error);
        require(reader.u8() == 2 && protocol::nbt::read_network(reader).has_value() && !reader.remaining(),
                "the original cipher still carries configuration disconnect");
        co_await first.closed();
        require(host.joins.empty(), "neither connection completed configuration");
    });
}

namespace {
pace::task<void> configure(Client& client, int version, bool encrypted) {
    if (encrypted) {
        co_await exchange(client, version);
        co_await accepted(client, version);
    } else {
        co_await client.login(version);
    }
    auto packs = client.frame(Writer().varint(7).varint(0));
    if (client.out) client.out->apply(packs);
    co_await client.socket.write_all(packs);
    co_await client.registries(version, false);
}

// The settings packet observed after play begins has a different ID on
// the two releases. The view receives that ID and the original fields.
Bytes play_settings(int version, int hand) {
    auto packet = settings(hand);
    packet.front() = static_cast<std::byte>(version == 769 ? 0x0c : 0x0d);
    return packet;
}

pace::task<void> wait_for_count(const auto& events, std::size_t count) {
    for (unsigned i = 0; i < 500 && events.size() < count; ++i)
        co_await pace::this_context().sleep_for(2ms);
    require(events.size() == count, "expected number of play events");
}
} // namespace

CIRCUIT_TEST("play input retains frames arriving with the configuration acknowledgement on both protocols") {
    for (const int version : {769, 772}) {
        for (const bool encrypted : {false, true}) {
            const int threshold = encrypted ? 1 : -1;
            net::ListenerConfig config{.version = version == 769 ? "java-1.21.4" : "java-1.21.8",
                                       .offline_login = !encrypted, .compression_threshold = threshold, .play_input = true};
            if (encrypted)
                config.verify_session = [](const auth::login_request&) -> pace::task<Verification> { co_return verified_profile(); };
            probe(config, [=](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
                Client client{co_await pace::tcp::connect(endpoint), threshold};
                co_await configure(client, version, encrypted);
                const auto first = play_settings(version, 1);
                const auto second = play_settings(version, 0);
                const auto next = protocol::encode_frame(second, threshold);
                auto batch = Writer().raw(client.frame(Writer().varint(3))).raw(protocol::encode_frame(first, threshold))
                                     .raw(std::span(next).first(1)).take();
                if (client.out) client.out->apply(batch);
                co_await client.socket.write_all(batch);
                co_await wait_for_count(host.packets, 1);
                require(host.joins.size() == 1 && host.leaves.empty(), "play is still active");
                const auto& peer = host.joins.front().peer;
                require(!peer->closed() && host.packets.front() == std::pair{peer->id(), first}, "first frame after handoff");
                Bytes rest(next.begin() + 1, next.end());
                if (client.out) client.out->apply(rest);
                co_await client.socket.write_all(rest);
                co_await wait_for_count(host.packets, 2);
                require(host.packets.back() == std::pair{peer->id(), second}, "partial frame continued after handoff");
                co_await client.socket.close_gracefully();
                co_await wait_for_count(host.leaves, 1);
                require(peer->closed() && host.leaves.front() == peer->id(), "EOF publishes leave after all input");
            });
        }
    }
}

CIRCUIT_TEST("play input preserves an encrypted burst across reactor turns and the login deadline") {
    net::ListenerConfig config{.timeout = 500ms, .compression_threshold = 0, .play_input = true};
    config.verify_session = [](const auth::login_request&) -> pace::task<Verification> { co_return verified_profile(); };
    probe(config, [](pace::io_context& io, auto endpoint, Host& host) -> pace::task<void> {
        Client client{co_await pace::tcp::connect(endpoint), 0};
        co_await configure(client, 772, true);
        co_await send_encrypted(client, client.frame(Writer().varint(3)));
        co_await wait_for_count(host.joins, 1);
        co_await io.sleep_for(550ms);
        require(!host.joins.front().peer->closed(), "the login deadline ended on admission");

        std::vector<Bytes> expected;
        Writer burst;
        for (int i = 0; i < 137; ++i) {
            const auto bytes = i >= 70 && i < 74 ? 20'000 : 0;
            expected.push_back(Writer().varint(0x15).string("test:burst").i32(i).raw(Bytes(bytes, std::byte{42})).take());
            burst.raw(protocol::encode_frame(expected.back(), 0));
        }
        co_await send_encrypted(client, burst.take());
        co_await wait_for_count(host.packets, expected.size());
        const auto id = host.joins.front().peer->id();
        for (std::size_t i = 0; i < expected.size(); ++i)
            require(host.packets[i].first == id && host.packets[i].second == expected[i], "opaque packets in order");
        host.server->stop();
        host.server->stop();
        co_await client.closed();
        require(host.leaves.size() == 1 && host.leaves.front() == id, "stop cancels an idle play read once");
    });
}

CIRCUIT_TEST("play input isolates simultaneous peers and reuses a slot only after leaving") {
    probe({.offline_login = true, .compression_threshold = 256, .play_input = true},
          [](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
        const auto start = [&]() -> pace::task<Client> {
            Client client{co_await pace::tcp::connect(endpoint), 256};
            co_await configure(client, 772, false);
            const auto count = host.joins.size();
            const auto finish = client.frame(Writer().varint(3));
            co_await client.socket.write_all(finish);
            co_await wait_for_count(host.joins, count + 1);
            co_return client;
        };
        auto a = co_await start();
        auto b = co_await start();
        const auto old = host.joins[0].peer;
        const auto live = host.joins[1].peer;
        require(old->id().slot != live->id().slot, "simultaneous connections use different slots");

        const auto send = [&](Client& client, int hand) -> pace::task<void> {
            const auto count = host.packets.size();
            const auto frame = protocol::encode_frame(play_settings(772, hand), 256);
            co_await client.socket.write_all(frame);
            co_await wait_for_count(host.packets, count + 1);
        };
        co_await send(a, 0);
        co_await send(b, 1);
        co_await a.socket.close_gracefully();
        co_await wait_for_count(host.leaves, 1);
        auto replacement = co_await start();
        const auto current = host.joins[2].peer;
        require(old->closed() && !current->closed() && !live->closed(), "only the old peer closed");
        require(old->id().slot == current->id().slot && old->id().generation + 1 == current->id().generation,
                "next generation of the released slot");
        co_await send(replacement, 1);
        co_await send(b, 0);
        const std::vector<std::pair<net::ConnId, Bytes>> expected{
            {old->id(), play_settings(772, 0)}, {live->id(), play_settings(772, 1)},
            {current->id(), play_settings(772, 1)}, {live->id(), play_settings(772, 0)}};
        require(host.packets == expected, "each delivery names the full connection id");
        host.server->stop();
        co_await b.closed();
        co_await replacement.closed();
        require(host.leaves.size() == 3 && host.leaves.front() == old->id(), "one leave per generation");
    });
}

CIRCUIT_TEST("play input stops at malformed frames and cancelled buffered reads") {
    for (const bool stop : {false, true}) {
        probe({.offline_login = true, .compression_threshold = -1, .play_input = true},
              [stop](pace::io_context&, auto endpoint, Host& host) -> pace::task<void> {
            Client client{co_await pace::tcp::connect(endpoint), -1};
            co_await configure(client, 772, false);
            host.stop_on_input = stop;
            const auto play = play_settings(772, 1);
            Writer batch;
            batch.raw(client.frame(Writer().varint(3))).raw(protocol::encode_frame(play));
            if (!stop) batch.raw(bytes({1, 0x80})); // incomplete packet id inside a complete frame
            batch.raw(protocol::encode_frame(play));
            co_await client.socket.write_all(batch.bytes());
            co_await client.closed();
            require(host.packets.size() == 1 && host.packets.front().second == play, "no publication past the boundary");
            require(host.leaves.size() == 1 && host.leaves.front() == host.packets.front().first, "leave after first packet");
        });
    }
}

namespace {
pace::task<void> wait_pending(const net::BoundedInbox& inbox, std::size_t count) {
    for (unsigned i = 0; i < 500 && inbox.pending() < count; ++i)
        co_await pace::this_context().sleep_for(2ms);
    require(inbox.pending() == count, "expected pending event count");
}
} // namespace

CIRCUIT_TEST("bounded inbox pauses and resumes TCP input across both play protocols") {
    for (const int version : {769, 772}) {
        const bool encrypted = version == 772;
        const auto a = play_settings(version, 0), b = play_settings(version, 1);
        // Exhaust the packet count, exhaust bytes exactly, then leave one
        // byte free so the next packet is decoded but must await a take.
        for (const auto limits : {net::InboxLimits{1, 1, 64}, {1, 2, a.size()}, {1, 2, a.size() + 1}}) {
            net::BoundedInbox inbox(limits);
            net::ListenerConfig config{.version = version == 769 ? "java-1.21.4" : "java-1.21.8",
                                       .offline_login = !encrypted, .compression_threshold = 1, .play_input = true};
            if (encrypted)
                config.verify_session = [](const auth::login_request&) -> pace::task<Verification> { co_return verified_profile(); };
            with_listener(config, inbox, [&](pace::io_context&, auto endpoint, net::Listener& server) -> pace::task<void> {
                Client client{co_await pace::tcp::connect(endpoint), 1};
                co_await configure(client, version, encrypted);
                Writer burst;
                burst.raw(client.frame(Writer().varint(3))).raw(protocol::encode_frame(a, 1)).raw(protocol::encode_frame(b, 1));
                const bool full = limits.packets == 1 || limits.bytes == a.size();
                // An invalid next ID would immediately close an eager reader.
                if (full) burst.raw(protocol::encode_frame(bytes({0x80}), 1));
                auto data = burst.take();
                if (client.out) client.out->apply(data);
                co_await client.socket.write_all(data);
                co_await wait_pending(inbox, 2);
                net::InboundBatch first;
                std::jthread([&] { first = inbox.take_batch(); }).join();
                const auto& peer = std::get<net::JoinRequest>(first.events.at(0).payload).peer;
                require(first.cutoff == 2 && first.events.at(1).from == peer->id() &&
                        std::get<Bytes>(first.events.at(1).payload) == a, "first packet before blocking");

                co_await wait_pending(inbox, 1);
                auto second = inbox.take_batch();
                require(!peer->closed() && second.cutoff == 3 && second.events.at(0).from == peer->id() &&
                        std::get<Bytes>(second.events.at(0).payload) == b, "same stream resumes after a cross-thread take");
                if (!full) server.stop();
                co_await client.closed();
                auto last = inbox.take_batch();
                require(peer->closed() && last.cutoff == 4 && last.events.at(0).from == peer->id() &&
                        std::holds_alternative<net::Leave>(last.events.at(0).payload), "close after the last permitted read");
            });
        }
    }
}

CIRCUIT_TEST("bounded inbox isolates paused TCP peers and cancels both waits on stop") {
    net::BoundedInbox inbox({.sessions = 2, .packets = 1});
    with_listener({.offline_login = true, .compression_threshold = -1, .play_input = true}, inbox,
                  [&](pace::io_context&, auto endpoint, net::Listener& server) -> pace::task<void> {
        const auto start = [&](int hand) -> pace::task<Client> {
            Client client{co_await pace::tcp::connect(endpoint), -1};
            co_await configure(client, 772, false);
            const auto burst = Writer().raw(client.frame(Writer().varint(3)))
                                       .raw(protocol::encode_frame(play_settings(772, hand)))
                                       .raw(protocol::encode_frame(play_settings(772, 1 - hand))).take();
            co_await client.socket.write_all(burst);
            co_return client;
        };
        auto a = co_await start(0);
        co_await wait_pending(inbox, 2);
        auto b = co_await start(1);
        co_await wait_pending(inbox, 4);
        server.stop();
        co_await wait_pending(inbox, 6);
        auto batch = inbox.take_batch();
        const auto& e = batch.events;
        require(batch.cutoff == 6 && e[0].from != e[2].from, "two independent admissions");
        for (int i = 0; i < 2; ++i) {
            const auto& peer = std::get<net::JoinRequest>(e[2 * i].payload).peer;
            const auto& packet = e[2 * i + 1];
            require(peer->closed() && packet.from == peer->id() && std::get<Bytes>(packet.payload) == play_settings(772, i),
                    "one retained packet from each connection");
            const auto& end = e[e[4].from == peer->id() ? 4 : 5];
            require(end.from == peer->id() && std::holds_alternative<net::Leave>(end.payload), "one corresponding leave");
        }
    });
}

CIRCUIT_TEST("bounded inbox rejects impossible TCP input and limits unconsumed reconnects") {
    net::BoundedInbox inbox({.sessions = 1, .bytes = 4});
    with_listener({.offline_login = true, .compression_threshold = 0, .play_input = true, .max_connections = 1}, inbox,
                  [&](pace::io_context&, auto endpoint, net::Listener& server) -> pace::task<void> {
        const auto start = [&](bool oversize) -> pace::task<Client> {
            Client client{co_await pace::tcp::connect(endpoint), 0};
            co_await configure(client, 772, false);
            Writer burst;
            burst.raw(client.frame(Writer().varint(3)));
            if (oversize) burst.raw(protocol::encode_frame(play_settings(772, 0), 0));
            co_await client.socket.write_all(burst.bytes());
            co_return client;
        };
        auto a = co_await start(true);
        co_await a.closed();
        auto rejected = co_await start(false);
        co_await rejected.closed();
        const auto first = inbox.take_batch();
        require(first.cutoff == 2 && first.events.size() == 2 && std::holds_alternative<net::Leave>(first.events[1].payload),
                "oversized packet closed only its sender and full lifecycle quota rejected readmission");
        auto b = co_await start(false);
        co_await wait_pending(inbox, 1);
        const auto old = first.events[0].from;
        inbox.receive(old, Bytes(2));
        inbox.leave(old);
        server.stop();
        co_await b.closed();
        const auto second = inbox.take_batch();
        const auto id = second.events.at(0).from;
        require(second.cutoff == 4 && second.events.size() == 2 && id.slot == old.slot && id.generation == old.generation + 1 &&
                second.events[1].from == id && std::holds_alternative<net::Leave>(second.events[1].payload),
                "reused slot after a take, stale traffic ignored");
    });
}

CIRCUIT_TEST("bounded inbox stop wins over a simultaneous drain during TCP back pressure") {
    for (const std::size_t limit : {1, 2}) {
        const auto packet = play_settings(772, 0);
        net::BoundedInbox inbox({.sessions = 1, .packets = limit, .bytes = packet.size() + 1});
        with_listener({.offline_login = true, .compression_threshold = 1, .play_input = true}, inbox,
                      [&](pace::io_context&, auto endpoint, net::Listener& server) -> pace::task<void> {
            Client client{co_await pace::tcp::connect(endpoint), 1};
            co_await configure(client, 772, false);
            const auto frame = protocol::encode_frame(packet, 1);
            const auto burst = Writer().raw(client.frame(Writer().varint(3))).raw(frame).raw(frame).take();
            co_await client.socket.write_all(burst);
            co_await wait_pending(inbox, 2);

            // Race notifications while the reactor is still in this callback.
            // Resuming the blocked read is only possible after stop returns.
            std::barrier ready(2);
            net::InboundBatch first;
            std::jthread consumer([&] {
                ready.arrive_and_wait();
                first = inbox.take_batch();
            });
            ready.arrive_and_wait();
            server.stop();
            consumer.join();
            co_await wait_pending(inbox, 1);
            const auto last = inbox.take_batch();
            require(first.cutoff == 2 && last.cutoff == 3 && std::holds_alternative<net::Leave>(last.events.at(0).payload),
                    "no additional packet after stop, including a decoded packet waiting for space");
        });
    }
}

namespace {
struct Joined {
    Client client;
    std::shared_ptr<net::Peer> peer;
};

pace::task<Joined> join_play(pace::io_context&, pace::tcp::endpoint endpoint, net::BoundedInbox& inbox,
                             int threshold, int version = 772, bool encrypted = false) {
    Client client{co_await pace::tcp::connect(endpoint), threshold};
    co_await configure(client, version, encrypted);
    auto finish = client.frame(Writer().varint(3));
    if (client.out) client.out->apply(finish);
    co_await client.socket.write_all(finish);
    co_await wait_pending(inbox, 1);
    auto batch = inbox.take_batch();
    auto peer = std::get<net::JoinRequest>(batch.events.at(0).payload).peer;
    require(!peer->closed() && !peer->queued_bytes(), "new connection has no pending writes");
    co_return Joined{std::move(client), std::move(peer)};
}

Bytes keep_alive(int version, std::int64_t n) {
    return Writer().u8(version == 769 ? 0x27 : 0x26).i64(n).take();
}

Bytes kick_packet(int version, std::string reason) {
    Writer packet;
    packet.u8(version == 769 ? 0x1d : 0x1c);
    auto text = protocol::nbt::text(reason);
    if (reason.starts_with("translate:")) {
        text = protocol::nbt::Tag::compound();
        text.set("translate", protocol::nbt::Tag::string(reason.substr(10)));
    }
    protocol::nbt::write_network(packet, text);
    return packet.take();
}

pace::task<void> left(net::BoundedInbox& inbox, const std::shared_ptr<net::Peer>& peer) {
    co_await wait_pending(inbox, 1);
    auto batch = inbox.take_batch();
    require(peer->closed() && !peer->queued_bytes() && batch.events.at(0).from == peer->id() &&
            std::holds_alternative<net::Leave>(batch.events.at(0).payload), "closed once with zero queued bytes");
}
} // namespace

CIRCUIT_TEST("network server routes shared frames and finishes play on interrupt or termination") {
    for (const int version : {769, 772}) {
        for (const unsigned count : {1u, 2u}) {
            const bool encrypted = version == 772;
            const int threshold = encrypted ? 1 : -1;
            net::ListenerConfig config{.version = encrypted ? "java-1.21.8" : "java-1.21.4",
                                       .offline_login = !encrypted, .compression_threshold = threshold,
                                       .play_input = true, .reactor = 120};
            if (encrypted)
                config.verify_session = [](const auth::login_request&) -> pace::task<Verification> { co_return verified_profile(); };
            net::BoundedInbox inbox({.packets = 1});
            std::unique_ptr<net::Outbox> delayed;
            {
                net::Server server(std::vector<pace::tcp::endpoint>(count), inbox, config, true);
                server.start();
                delayed = server.outbox();
                pace::run(pace::with_deadline(pace::deadline::after(8s), [&](pace::io_context& io) -> pace::task<void> {
                    std::vector<Joined> live;
                    std::vector<Client> idle;
                    std::vector<net::ConnId> targets;
                    auto out = server.outbox();
                    for (const auto& endpoint : server.endpoints()) {
                        Client pending{co_await pace::tcp::connect(endpoint), threshold};
                        const auto prefix = bytes({0x80});
                        co_await pending.socket.write_all(prefix);
                        idle.push_back(std::move(pending));
                        auto joined = co_await join_play(io, endpoint, inbox, threshold, version, encrypted);
                        const auto id = joined.peer->id();
                        require(id.reactor == 120 + targets.size() && id.slot == 1, "same slot, distinct reactor");
                        live.push_back(std::move(joined));
                        targets.push_back(id);
                    }
                    const auto common = keep_alive(version, 42);
                    const auto shared = out->share(common);
                    for (unsigned i = 0; i < count; ++i) {
                        auto input = protocol::encode_frame(play_settings(version, i), threshold);
                        if (live[i].client.out) live[i].client.out->apply(input);
                        co_await live[i].client.socket.write_all(input);
                        co_await wait_pending(inbox, i + 1);
                        auto stale = targets[i];
                        ++stale.generation;
                        out->kick(stale, "wrong generation");
                        out->send(targets[i], keep_alive(version, i));
                    }
                    out->kick({119, 1, 1}, "unknown reactor");
                    out->send(targets, shared);
                    out->flush();
                    delayed->send(targets, shared);
                    for (unsigned i = 0; i < count; ++i) {
                        require(co_await live[i].client.next() == keep_alive(version, i), "directed packet");
                        require(co_await live[i].client.next() == common, "multicast under each recipient's cipher");
                        out->send(targets[i], keep_alive(version, 99));
                    }
                    out->flush();
                    require(!server.stop_requested(), "running under inbox pressure");
                    require(std::raise(count == 1 ? SIGINT : SIGTERM) == 0 && server.stop_requested(), "process stop signal");
                    server.stop();
                    auto batch = inbox.take_batch();
                    require(batch.cutoff == 3 * count && batch.events.size() == 2 * count, "all leaves visible on return");
                    for (unsigned i = 0; i < count; ++i) {
                        require(batch.events[i].from == targets[i] &&
                                std::get<Bytes>(batch.events[i].payload) == play_settings(version, i), "retained input");
                        require(std::ranges::count_if(batch.events, [&](const auto& event) {
                                    return event.from == targets[i] && std::holds_alternative<net::Leave>(event.payload);
                                }) == 1 && live[i].peer->closed() && !live[i].peer->queued_bytes(), "one complete leave");
                        co_await idle[i].closed();
                        require(co_await live[i].client.next() == keep_alive(version, 99), "preserve flushed prefix");
                        require(co_await live[i].client.next() == kick_packet(version, "translate:multiplayer.disconnect.server_shutdown"),
                                "terminal reason delivered before EOF");
                        co_await live[i].client.closed();
                    }
                }));
            }
            delayed->flush();
            require(!inbox.pending(), "stale producer safe after all loops have gone");
        }
    }
}

CIRCUIT_TEST("a player above the packet rate leaves with the official reason and others stay") {
    for (const int version : {769, 772}) {
        net::BoundedInbox inbox;
        net::Server server(std::vector<pace::tcp::endpoint>(1), inbox,
                           {.version = version == 769 ? "java-1.21.4" : "java-1.21.8", .offline_login = true, .compression_threshold = -1,
                            .play_input = true, .rate_limit = 40});
        server.start();
        pace::run(pace::with_deadline(pace::deadline::after(8s), [&](pace::io_context& io) -> pace::task<void> {
            auto fast = co_await join_play(io, server.endpoints().front(), inbox, -1, version);
            auto slow = co_await join_play(io, server.endpoints().front(), inbox, -1, version);
            // A quarter of the first second's count passes the limit.
            Bytes burst;
            for (int i = 0; i < 200; ++i) {
                const auto one = protocol::encode_frame(play_settings(version, 1), -1);
                burst.insert(burst.end(), one.begin(), one.end());
            }
            co_await fast.client.socket.write_all(burst);
            const auto one = protocol::encode_frame(play_settings(version, 1), -1);
            co_await slow.client.socket.write_all(one);
            for (int i = 0; i < 11; ++i) {
                co_await io.sleep_for(100ms);
                (void)inbox.take_batch(); // as the simulation does each tick
            }
            co_await fast.client.socket.write_all(one);
            co_await slow.client.socket.write_all(one);
            require(co_await fast.client.next() == kick_packet(version, "translate:disconnect.exceeded_packet_rate"), "reason");
            co_await fast.client.closed();
            require(!slow.peer->closed(), "the other player stays");
            server.stop();
        }));
    }
}

CIRCUIT_TEST("network server bounds the final drain across reactors with blocked writers") {
    for (const unsigned count : {1u, 2u}) {
        net::BoundedInbox inbox;
        net::Server server(std::vector<pace::tcp::endpoint>(count), inbox,
                           {.offline_login = true, .compression_threshold = -1, .play_input = true, .write_timeout = 30s});
        server.start();
        pace::run(pace::with_deadline(pace::deadline::after(8s), [&](pace::io_context& io) -> pace::task<void> {
            std::vector<Joined> slow;
            auto out = server.outbox();
            auto frame = out->share(Writer().u8(0x18).string("test:slow").raw(Bytes(512 * 1024)).bytes());
            for (const auto& endpoint : server.endpoints()) {
                auto joined = co_await join_play(io, endpoint, inbox, -1);
                const int buffer = 4096;
                require(setsockopt(joined.client.socket.native_handle(), SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer)) == 0,
                        "bound the nonreading client's receive window");
                for (int i = 0; i < 16; ++i) out->send(joined.peer->id(), frame);
                slow.push_back(std::move(joined));
            }
            out->flush();
            std::weak_ptr<const Bytes> retained = frame;
            frame.reset();
            co_await io.sleep_for(30ms);
            for (const auto& joined : slow) require(joined.peer->queued_bytes() > 0, "pending output before stop");
            const auto begin = std::chrono::steady_clock::now();
            server.stop();
            require(std::chrono::steady_clock::now() - begin < 3500ms, "parallel shutdown within a single grace period");
            const auto final = inbox.take_batch();
            require(retained.expired() && final.events.size() == count && final.cutoff == 2 * count,
                    "no retained buffers and no missing leaves");
            for (const auto& joined : slow)
                require(joined.peer->closed() && !joined.peer->queued_bytes() &&
                        std::ranges::count_if(final.events, [&](const auto& event) {
                            return event.from == joined.peer->id() && std::holds_alternative<net::Leave>(event.payload);
                        }) == 1, "forced close also reports exactly one leave");
        }));
    }
}

CIRCUIT_TEST("input of a session that the inbox has retired ends only its connection") {
    for (const int version : {769, 772}) {
        net::BoundedInbox inbox({.packets = 40});
        with_listener({.version = version == 769 ? "java-1.21.4" : "java-1.21.8", .offline_login = true,
                       .compression_threshold = -1, .play_input = true}, inbox,
                      [&](pace::io_context& io, auto endpoint, net::Listener&) -> pace::task<void> {
            const auto frame = protocol::encode_frame(play_settings(version, 0));
            auto gone = co_await join_play(io, endpoint, inbox, -1, version);
            auto stays = co_await join_play(io, endpoint, inbox, -1, version);
            inbox.leave(gone.peer->id());
            (void)inbox.take_batch();
            Writer burst;
            // More than one reading turn, so that the next one asks for room.
            for (int i = 0; i < 70; ++i) burst.raw(frame);
            co_await gone.client.socket.write_all(burst.bytes());
            // Unread input may reset the connection. Both are its end.
            std::array<std::byte, 1> extra;
            try {
                require(co_await gone.client.socket.read_some(extra) == 0, "closed");
            } catch (const std::system_error&) {}
            require(gone.peer->closed() && !stays.peer->closed(), "only this connection ended");
            co_await stays.client.socket.write_all(frame);
            co_await wait_pending(inbox, 1);
            require(inbox.take_batch().events.at(0).from == stays.peer->id(), "the other one plays on");
        });
    }
}

CIRCUIT_TEST("connection limit permits login and coordinated stop under half-open load on one or two reactors") {
    constexpr unsigned stalled = 40; // beyond one accept turn
    constexpr unsigned packets = 33; // beyond one play turn
    const net::ListenerConfig config{.offline_login = true, .compression_threshold = -1,
                                     .play_input = true, .max_connections = stalled + 1};
    for (const unsigned count : {1u, 2u}) {
        net::BoundedInbox inbox({.packets = packets});
        pace::io_context other_io;
        std::optional<net::Listener> other;
        pace::tcp::endpoint remote;
        std::exception_ptr failure;
        std::jthread worker;
        if (count == 2) {
            auto second = config;
            second.version = "java-1.21.4";
            other.emplace(other_io, pace::tcp::endpoint{}, inbox, second);
            remote = other->local_endpoint();
            other->start();
            worker = std::jthread([&](std::stop_token token) {
                std::stop_callback stop(token, [&] { other_io.stop(); });
                try { other_io.run(); }
                catch (...) { failure = std::current_exception(); }
            });
        }

        with_listener(config, inbox, [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
            const std::array endpoints{endpoint, remote};
            const std::array versions{772, 769};
            std::vector<Client> pending;
            std::vector<Joined> active;
            for (unsigned i = 0; i < count; ++i) {
                const auto start = hello(versions[i]);
                const std::array<std::size_t, 4> lengths{0, 1, 3, start.size() - 1};
                for (unsigned n = 0; n < stalled; ++n) {
                    Client client{co_await pace::tcp::connect(endpoints[i]), -1};
                    const auto length = lengths[n % lengths.size()];
                    if (length) co_await client.socket.write_all(std::span(start).first(length));
                    pending.push_back(std::move(client));
                }
                Client last{co_await pace::tcp::connect(endpoints[i]), -1};
                Client excess{co_await pace::tcp::connect(endpoints[i]), -1};
                co_await excess.closed();
                const auto invalid = bytes({1, 1}); // an empty frame would be ignored
                co_await last.socket.write_all(invalid);
                co_await last.closed();
                auto joined = co_await join_play(io, endpoints[i], inbox, -1, versions[i]);
                require(joined.peer->protocol() == versions[i], "login takes the single released permit");
                active.push_back(std::move(joined));
            }

            for (unsigned i = 0; i < count; ++i) {
                const auto frame = protocol::encode_frame(play_settings(versions[i], 0));
                Writer burst;
                for (unsigned n = 0; n < packets; ++n) burst.raw(frame);
                co_await active[i].client.socket.write_all(burst.bytes());
                co_await wait_pending(inbox, (i + 1) * packets);
                Client excess{co_await pace::tcp::connect(endpoints[i]), -1};
                co_await excess.closed(); // play still holds its permit in the next coroutine
                auto out = (i ? *other : server).outbox();
                out->send(active[i].peer->id(), keep_alive(versions[i], 19));
                out->flush();
                require(co_await active[i].client.next() == keep_alive(versions[i], 19), "play output at capacity");
            }

            // Both readers are paused on inbox capacity. Require cancellation
            // and socket closure before stopping either io_context.
            if (other) other_io.post([&] { other->stop(); });
            server.stop();
            for (auto& client : pending) co_await client.closed();
            for (auto& joined : active) co_await joined.client.closed();
            co_await wait_pending(inbox, count * (packets + 1));
            const auto batch = inbox.take_batch();
            require(batch.cutoff == count * (packets + 2), "only admitted peers published events");
            for (unsigned i = 0; i < count; ++i) {
                const auto& peer = active[i].peer;
                const auto expected = play_settings(versions[i], 0);
                for (unsigned n = 0; n < packets; ++n) {
                    const auto& event = batch.events.at(i * packets + n);
                    require(event.from == peer->id() && std::get<Bytes>(event.payload) == expected, "ordered play input");
                }
                require(peer->closed() && !peer->queued_bytes() &&
                        std::ranges::count_if(batch.events, [&](const auto& event) {
                            return event.from == peer->id() && std::holds_alternative<net::Leave>(event.payload);
                        }) == 1, "one leave and no queued bytes per admitted peer");
            }
        });
        if (worker.joinable()) {
            other_io.stop();
            worker.join();
            if (failure) std::rethrow_exception(failure);
        }
        require(!inbox.pending(), "no late publications after shutdown");
    }
}

CIRCUIT_TEST("reactor listeners share one inbox while reusing identical slots on different threads") {
    net::BoundedInbox inbox({.packets = 1});
    pace::io_context other_io;
    net::Listener other(other_io, {}, inbox, {.version = "java-1.21.4", .offline_login = true,
                                             .compression_threshold = 1, .play_input = true, .reactor = 64});
    const auto remote = other.local_endpoint();
    auto out_b = other.outbox();
    std::exception_ptr failure;
    other.start();
    std::jthread worker([&](std::stop_token token) {
        std::stop_callback stop(token, [&] { other_io.stop(); });
        try { other_io.run(); }
        catch (...) { failure = std::current_exception(); }
    });
    with_listener({.offline_login = true, .compression_threshold = -1, .play_input = true, .reactor = 63}, inbox,
                  [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
        auto out_a = server.outbox();
        std::array<net::ConnId, 2> old{};
        for (unsigned round = 0; round < 2; ++round) {
            auto a = co_await join_play(io, endpoint, inbox, -1);
            auto b = co_await join_play(io, remote, inbox, 1, 769);
            const std::array ids{a.peer->id(), b.peer->id()};
            require(ids[0].reactor == 63 && ids[1].reactor == 64 && ids[0].slot == 1 && ids[1].slot == 1 &&
                    ids[0].generation == ids[1].generation, "only reactor distinguishes the two active clients");
            if (round) {
                require(ids[0].generation == old[0].generation + 1, "both slots recycled");
                out_a->kick(old[0], "stale");
                out_b->kick(old[1], "stale");
            }
            old = ids;
            out_a->kick(ids[1], "wrong reactor");
            out_b->kick(ids[0], "wrong reactor");
            out_a->send(ids, out_a->share(keep_alive(772, round)));
            out_b->send(ids, out_b->share(keep_alive(769, round + 10)));
            out_a->flush();
            out_b->flush();
            require(co_await a.client.next() == keep_alive(772, round), "first reactor only");
            require(co_await b.client.next() == keep_alive(769, round + 10), "second reactor only");

            const auto pa = play_settings(772, 0), pb = play_settings(769, 1);
            const auto fa = protocol::encode_frame(pa), fb = protocol::encode_frame(pb, 1);
            co_await b.client.socket.write_all(fb);
            co_await wait_pending(inbox, 1);
            co_await a.client.socket.write_all(fa);
            co_await wait_pending(inbox, 2);
            const auto batch = inbox.take_batch();
            const auto& first = batch.events.at(0);
            const auto& second = batch.events.at(1);
            require(batch.cutoff == 6 * round + 4 && first.arrival == batch.cutoff - 1 && second.arrival == batch.cutoff &&
                    first.from == ids[1] && std::get<Bytes>(first.payload) == pb &&
                    second.from == ids[0] && std::get<Bytes>(second.payload) == pa,
                    "one publication order across both saturated readers");
            co_await a.client.socket.close_gracefully();
            co_await left(inbox, a.peer);
            co_await b.client.socket.close_gracefully();
            co_await left(inbox, b.peer);
        }
    });
    other_io.post([&] { other.stop(); other_io.stop(); });
    worker.join();
    if (failure) std::rethrow_exception(failure);
    require(inbox.take_batch().cutoff == 12, "balanced lifecycle on both reactors");
}

CIRCUIT_TEST("reactor restart advances beyond all old generations with a leave still pending") {
    const net::ListenerConfig config{.offline_login = true, .compression_threshold = -1, .play_input = true, .reactor = 91};
    net::BoundedInbox inbox;
    net::ConnId old;
    with_listener(config, inbox, [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
        auto first = co_await join_play(io, endpoint, inbox, -1);
        co_await first.client.socket.close_gracefully();
        co_await left(inbox, first.peer);
        auto second = co_await join_play(io, endpoint, inbox, -1);
        old = second.peer->id();
        server.stop();
        co_await wait_pending(inbox, 1);
        require(second.peer->closed(), "retired peer before restart");
    });
    with_listener(config, inbox, [&](pace::io_context&, auto endpoint, net::Listener& server) -> pace::task<void> {
        Client client{co_await pace::tcp::connect(endpoint), -1};
        co_await configure(client, 772, false);
        const auto finish = client.frame(Writer().varint(3));
        co_await client.socket.write_all(finish);
        co_await wait_pending(inbox, 2);
        const auto batch = inbox.take_batch();
        const auto peer = std::get<net::JoinRequest>(batch.events.at(1).payload).peer;
        const auto id = peer->id();
        require(batch.cutoff == 5 && batch.events.at(0).from == old && std::holds_alternative<net::Leave>(batch.events[0].payload) &&
                id.reactor == old.reactor && id.slot == old.slot && id.generation == old.generation + 1,
                "a new generation succeeds the old listener's pending leave");
        inbox.receive(old, Bytes(1));
        inbox.leave(old);
        auto out = server.outbox();
        out->kick(old, "before restart");
        out->send(id, keep_alive(772, 13));
        out->flush();
        require(co_await client.next() == keep_alive(772, 13) && !inbox.pending(), "old input and kick ignored");
        server.stop();
        co_await left(inbox, peer);
    });
}

CIRCUIT_TEST("play outbox flushes immutable shared frames in order with each negotiated codec") {
    for (const int version : {769, 772}) {
        for (const bool encrypted : {false, true}) {
            const int threshold = encrypted ? (version == 769 ? 1 : 0) : (version == 769 ? -1 : 256);
            net::ListenerConfig config{.version = version == 769 ? "java-1.21.4" : "java-1.21.8",
                                       .offline_login = !encrypted, .compression_threshold = threshold, .play_input = true};
            if (encrypted)
                config.verify_session = [](const auth::login_request&) -> pace::task<Verification> { co_return verified_profile(); };
            net::BoundedInbox inbox;
            with_listener(config, inbox, [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
                auto a = co_await join_play(io, endpoint, inbox, threshold, version, encrypted);
                auto b = co_await join_play(io, endpoint, inbox, threshold, version, encrypted);
                const std::array ids{a.peer->id(), b.peer->id()};
                auto first = server.outbox();
                auto second = server.outbox();
                const auto payload = Writer().u8(version == 769 ? 0x19 : 0x18).string("test:play")
                                             .raw(Bytes(4096, std::byte{42})).take();
                const auto shared = first->share(payload);
                const auto expected = protocol::encode_frame(payload, threshold);
                require(*shared == expected, "shared once at the negotiated compression threshold");
                const auto pair = std::make_shared<const Bytes>(
                    Writer().raw(protocol::encode_frame(keep_alive(version, 2), threshold))
                            .raw(protocol::encode_frame(keep_alive(version, 3), threshold)).take());

                first->send(ids[0], pair);
                first->kick(ids[0], "Goodbye");
                first->send(ids[0], shared);
                second->send(ids[0], keep_alive(version, 1));
                second->send(ids, shared);
                require(!a.peer->queued_bytes() && !b.peer->queued_bytes(), "staging is local to each producer");
                second->flush();
                first->flush();
                const auto amount = expected.size() + protocol::encode_frame(keep_alive(version, 1), threshold).size() +
                                    pair->size() + protocol::encode_frame(kick_packet(version, "Goodbye"), threshold).size();
                require(a.peer->queued_bytes() == amount && b.peer->queued_bytes() == expected.size(), "wire bytes at flush");
                second->send(ids, shared);
                second->kick(ids[0], "Ignored");
                second->flush();
                second->flush();
                require(a.peer->queued_bytes() == amount && b.peer->queued_bytes() == 2 * expected.size(), "kick is terminal");

                require(co_await a.client.next() == keep_alive(version, 1), "the second producer flushed first");
                require(co_await a.client.next() == payload, "first recipient");
                require(co_await a.client.next() == keep_alive(version, 2), "first preframed packet");
                require(co_await a.client.next() == keep_alive(version, 3), "second preframed packet");
                require(co_await a.client.next() == kick_packet(version, "Goodbye"), "play disconnect with network NBT");
                co_await a.client.closed();
                co_await left(inbox, a.peer);
                require(co_await b.client.next() == payload, "independent cipher stream");
                require(co_await b.client.next() == payload, "other recipient still active after kick");
                require(*shared == expected && !b.peer->closed() && !b.peer->queued_bytes(), "unchanged shared frame");
                server.stop();
                co_await left(inbox, b.peer);
            });
        }
    }
}

CIRCUIT_TEST("play outbox discards delayed sends and kicks for a reused slot") {
    net::BoundedInbox inbox;
    with_listener({.offline_login = true, .compression_threshold = -1, .play_input = true}, inbox,
                  [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
        auto a = co_await join_play(io, endpoint, inbox, -1);
        auto b = co_await join_play(io, endpoint, inbox, -1);
        auto delayed = server.outbox();
        auto out = server.outbox();
        const std::array old{a.peer->id(), b.peer->id()};
        delayed->send(old, out->share(keep_alive(772, 42)));
        delayed->kick(old[0], "Too late");
        co_await a.client.socket.close_gracefully();
        co_await left(inbox, a.peer);
        auto c = co_await join_play(io, endpoint, inbox, -1);
        const auto current = c.peer->id();
        require(old[0].slot == current.slot && old[0].generation + 1 == current.generation, "slot reused");
        delayed->flush();
        out->send(old[0], keep_alive(772, 99));
        out->kick(old[0], "Stale");
        out->send(current, keep_alive(772, 7));
        out->flush();
        require(!a.peer->queued_bytes() && c.peer->queued_bytes() == 10, "queued only for the live generation");
        require(co_await b.client.next() == keep_alive(772, 42), "still-live multicast target");
        require(co_await c.client.next() == keep_alive(772, 7), "only the new generation's input");
        co_await c.client.socket.close_gracefully();
        co_await left(inbox, c.peer);
        server.stop();
        co_await left(inbox, b.peer);
    });
}

CIRCUIT_TEST("play outbox bounds producer staging separately from pending socket writes") {
    for (const bool split : {false, true}) {
        net::BoundedInbox inbox;
        with_listener({.offline_login = true, .compression_threshold = -1, .play_input = true,
                       .max_queued_bytes = 20, .max_staged_bytes = 20}, inbox,
                      [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
            auto a = co_await join_play(io, endpoint, inbox, -1);
            auto b = co_await join_play(io, endpoint, inbox, -1);
            auto out = server.outbox();
            const auto frame = out->share(keep_alive(772, 1));
            out->send(a.peer->id(), frame);
            out->send(b.peer->id(), frame);
            require(!a.peer->queued_bytes() && !b.peer->queued_bytes(), "a full staging area is still only staged");
            out->send(b.peer->id(), keep_alive(772, 3));
            require(a.peer->queued_bytes() == 10 && b.peer->queued_bytes() == 10, "aggregate producer limit hands over early");
            out->flush();
            require(co_await a.client.next() == keep_alive(772, 1), "valid staged prefix for A");
            require(co_await b.client.next() == keep_alive(772, 1), "valid staged prefix for B");
            require(co_await b.client.next() == keep_alive(772, 3), "the packet that did not fit follows in order");
            out->send(a.peer->id(), frame);
            out->send(a.peer->id(), frame);
            if (split) {
                out->flush();
                require(a.peer->queued_bytes() == 20, "the hard limit is inclusive");
            }
            out->send(a.peer->id(), frame);
            out->flush();
            require(a.peer->queued_bytes() <= 20, "neither one nor two flushes can exceed the queue limit");
            co_await left(inbox, a.peer);
            out->send(b.peer->id(), keep_alive(772, 2));
            out->flush();
            require(co_await b.client.next() == keep_alive(772, 2), "overflow isolated to one peer");
            server.stop();
            co_await left(inbox, b.peer);
        });
    }
}

CIRCUIT_TEST("play outbox delivers a broadcast beyond its staging item quota in order") {
    net::BoundedInbox inbox;
    with_listener({.offline_login = true, .compression_threshold = -1, .play_input = true}, inbox,
                  [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
        std::vector<Joined> peers;
        std::vector<net::ConnId> all;
        for (int i = 0; i < 5; ++i) {
            peers.push_back(co_await join_play(io, endpoint, inbox, -1));
            all.push_back(peers.back().peer->id());
        }
        // One tick of small shared updates for every player: more entries
        // than one producer may stage, and fewer than one peer may queue.
        constexpr int count = 13200;
        auto out = server.outbox();
        for (int i = 0; i < count; ++i) out->send(all, out->share(keep_alive(772, i)));
        out->flush();
        for (const auto& peer : peers)
            require(peer.peer->queued_bytes() == 10 * count, "every frame reached the connection's own queue");
        for (auto& peer : peers) {
            for (int i = 0; i < count; ++i) {
                // Packets that are already buffered complete without suspending.
                if (i % 32 == 0) co_await io.yield();
                require(co_await peer.client.next() == keep_alive(772, i), "each connection keeps its order");
            }
        }
        server.stop();
        co_await wait_pending(inbox, peers.size());
    });
}

CIRCUIT_TEST("play outbox closes only the recipient of a packet that no frame can hold") {
    for (const bool shared : {false, true}) {
        net::BoundedInbox inbox;
        with_listener({.offline_login = true, .compression_threshold = -1, .play_input = true}, inbox,
                      [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
            auto a = co_await join_play(io, endpoint, inbox, -1);
            auto b = co_await join_play(io, endpoint, inbox, -1);
            auto out = server.outbox();
            const Bytes large(protocol::FrameLimits{}.max_frame + 1, std::byte{1});
            if (shared) out->send(a.peer->id(), out->share(large));
            else out->send(a.peer->id(), large);
            out->send(a.peer->id(), keep_alive(772, 1));
            out->send(b.peer->id(), keep_alive(772, 2));
            out->flush();
            co_await left(inbox, a.peer);
            require(co_await b.client.next() == keep_alive(772, 2), "the other connection is unaffected");
            server.stop();
            co_await left(inbox, b.peer);
        });
    }
}

CIRCUIT_TEST("play outbox flushes two producer threads without interleaving their batches") {
    net::BoundedInbox inbox;
    with_listener({.offline_login = true, .compression_threshold = -1, .play_input = true}, inbox,
                  [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
        auto conn = co_await join_play(io, endpoint, inbox, -1);
        constexpr int count = 80;
        std::barrier ready(2);
        const auto produce = [&](int base) {
            auto out = server.outbox();
            for (int i = 0; i < count; ++i) out->send(conn.peer->id(), keep_alive(772, base + i));
            ready.arrive_and_wait();
            out->flush();
        };
        std::jthread a(produce, 0);
        std::jthread b(produce, count);
        a.join();
        b.join();
        require(conn.peer->queued_bytes() == 20 * count, "all producers charged before the reactor resumes");
        int base = 0;
        for (int i = 0; i < 2 * count; ++i) {
            if (i % 8 == 0) co_await io.yield();
            const auto packet = co_await conn.client.next();
            if (!i && packet == keep_alive(772, count)) base = count;
            if (i == count) base = count - base;
            require(packet == keep_alive(772, base + i % count), "each flush stays contiguous across write turns");
        }
        require(!conn.peer->queued_bytes(), "all merged writes completed");
        server.stop();
        co_await left(inbox, conn.peer);
    });
}

CIRCUIT_TEST("play outbox drains a kick before closing even with unread input and a paused reader") {
    net::BoundedInbox inbox({.packets = 1});
    with_listener({.offline_login = true, .compression_threshold = -1, .play_input = true}, inbox,
                  [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
        auto conn = co_await join_play(io, endpoint, inbox, -1);
        const auto frame = protocol::encode_frame(play_settings(772, 0));
        Writer burst;
        for (int i = 0; i < 1024; ++i) burst.raw(frame);
        co_await conn.client.socket.write_all(burst.bytes());
        co_await wait_pending(inbox, 1);
        auto out = server.outbox();
        out->kick(conn.peer->id(), "Bye");
        out->flush();
        require(co_await conn.client.next() == kick_packet(772, "Bye"), "reason arrives despite unread input");
        co_await conn.client.closed();
        conn.client.socket.close();
        co_await wait_pending(inbox, 2);
        const auto batch = inbox.take_batch();
        require(conn.peer->closed() && !conn.peer->queued_bytes() && std::holds_alternative<Bytes>(batch.events.at(0).payload) &&
                std::holds_alternative<net::Leave>(batch.events.at(1).payload), "only the published prefix and one leave");
    });
}

CIRCUIT_TEST("play outbox isolates a blocked multicast recipient at its exact in-flight byte limit") {
    net::BoundedInbox inbox;
    const auto body = Writer().u8(0x18).string("test:slow").raw(Bytes(512 * 1024)).take();
    const auto limit = protocol::encode_frame(body).size() + protocol::encode_frame(keep_alive(772, 1)).size();
    with_listener({.offline_login = true, .compression_threshold = -1, .play_input = true, .max_queued_bytes = limit}, inbox,
                  [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
        auto slow = co_await join_play(io, endpoint, inbox, -1);
        auto fast = co_await join_play(io, endpoint, inbox, -1);
        const int buffer = 4096;
        require(setsockopt(slow.client.socket.native_handle(), SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer)) == 0,
                "bound the nonreading receiver");
        const std::array recipients{slow.peer->id(), fast.peer->id()};
        auto out = server.outbox();
        auto large = out->share(body);
        // Never queue a second large frame. A pending charge after the
        // reactor has run belongs to the single outstanding socket write.
        for (int i = 0; i < 32 && !slow.peer->queued_bytes(); ++i) {
            out->send(slow.peer->id(), large);
            out->flush();
            co_await io.sleep_for(2ms);
            if (slow.peer->queued_bytes()) co_await io.sleep_for(100ms);
        }
        require(!slow.peer->closed() && slow.peer->queued_bytes() == large->size(), "one blocked write");
        std::weak_ptr<const Bytes> writing = large;
        large.reset();

        auto edge = out->share(keep_alive(772, 1));
        std::weak_ptr<const Bytes> held = edge;
        out->send(recipients, edge);
        out->flush();
        edge.reset();
        require(co_await fast.client.next() == keep_alive(772, 1), "healthy recipient drains the shared frame");
        require(!slow.peer->closed() && slow.peer->queued_bytes() == limit && !writing.expired() && !held.expired(),
                "the blocked peer holds both frames at the inclusive limit");

        out->send(recipients, out->share(keep_alive(772, 2)));
        out->flush();
        co_await left(inbox, slow.peer);
        for (int i = 0; i < 20 && !writing.expired(); ++i) co_await io.sleep_for(2ms);
        require(writing.expired() && held.expired(), "overflow cancels the writer and releases both frames");
        out->send(recipients, out->share(keep_alive(772, 3)));
        out->flush();
        require(co_await fast.client.next() == keep_alive(772, 2), "the other half of the overflowing multicast");
        require(co_await fast.client.next() == keep_alive(772, 3), "multicast still reaches the live peer in order");
        server.stop();
        co_await left(inbox, fast.peer);
    });
}

CIRCUIT_TEST("play outbox releases a blocked write on timeout or stop") {
    for (const bool stop : {false, true}) {
        net::BoundedInbox inbox;
        std::unique_ptr<net::Outbox> delayed;
        with_listener({.offline_login = true, .compression_threshold = -1, .play_input = true,
                       .write_timeout = stop ? 5s : 500ms}, inbox,
                      [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
            auto conn = co_await join_play(io, endpoint, inbox, -1);
            const int receive_buffer = 4096;
            require(setsockopt(conn.client.socket.native_handle(), SOL_SOCKET, SO_RCVBUF, &receive_buffer, sizeof(receive_buffer)) == 0,
                    "bound the nonreading loopback receiver");
            auto out = server.outbox();
            auto payload = out->share(Writer().u8(0x18).string("test:slow").raw(Bytes(512 * 1024)).bytes());
            const auto total = 16 * payload->size();
            for (unsigned i = 0; i < 16; ++i) out->send(conn.peer->id(), payload);
            out->flush();
            require(conn.peer->queued_bytes() == total, "charge shared payload on every delivery");
            std::weak_ptr<const Bytes> retained = payload;
            payload.reset();
            co_await io.sleep_for(20ms);
            require(!retained.expired() && conn.peer->queued_bytes() && conn.peer->queued_bytes() <= total,
                    "a slow reader retains the bytes being written");
            delayed = server.outbox();
            delayed->send(conn.peer->id(), keep_alive(772, 7));
            if (stop) server.stop();
            co_await left(inbox, conn.peer);
            for (int i = 0; i < 20 && !retained.expired(); ++i) co_await io.sleep_for(2ms);
            require(retained.expired(), "all queued and in-flight references released");
        });
        delayed->flush(); // the listener and its reactor no longer exist
    }
}

CIRCUIT_TEST("play outbox requires a play transport and positive output limits") {
    Host host;
    pace::io_context io;
    for (const auto& config : {net::ListenerConfig{}, net::ListenerConfig{.offline_login = true},
                              net::ListenerConfig{.play_input = true}}) {
        net::Listener listener(io, {"127.0.0.1", 0}, host, config);
        bool rejected = false;
        try { (void)listener.outbox(); }
        catch (const std::logic_error&) { rejected = true; }
        require(rejected, "status or handoff alone has no play output");
    }
    for (int i = 0; i < 3; ++i) {
        net::ListenerConfig config{.offline_login = true, .play_input = true};
        if (i == 0) config.max_staged_bytes = 0;
        if (i == 1) config.max_queued_bytes = 0;
        if (i == 2) config.write_timeout = 0ms;
        bool rejected = false;
        try { net::Listener invalid(io, {"127.0.0.1", 0}, host, config); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "invalid output limit rejected");
    }
}

CIRCUIT_TEST("play outbox drops stale staging after another producer kicks and bounds retained frame capacity") {
    net::BoundedInbox inbox;
    with_listener({.offline_login = true, .compression_threshold = -1, .play_input = true, .max_staged_bytes = 10}, inbox,
                  [&](pace::io_context& io, auto endpoint, net::Listener& server) -> pace::task<void> {
        auto a = co_await join_play(io, endpoint, inbox, -1);
        auto b = co_await join_play(io, endpoint, inbox, -1);
        auto delayed = server.outbox();
        auto active = server.outbox();
        auto frame = protocol::encode_frame(keep_alive(772, 1));
        frame.reserve(1024 * 1024);
        auto external = std::make_shared<const Bytes>(std::move(frame));
        std::weak_ptr<const Bytes> reserved = external;
        delayed->send(a.peer->id(), external);
        external.reset();
        require(reserved.expired(), "ten bytes do not pin a megabyte of external capacity");
        active->kick(a.peer->id(), "X");
        active->flush();
        delayed->send(a.peer->id(), keep_alive(772, 2)); // dropped, even though this producer already staged a frame
        delayed->send(b.peer->id(), keep_alive(772, 3)); // stale input cannot exhaust B's producer budget
        delayed->flush();
        require(co_await b.client.next() == keep_alive(772, 3), "live target still receives the next flush");
        require(co_await a.client.next() == kick_packet(772, "X"), "only the other producer's kick");
        co_await a.client.closed();
        co_await left(inbox, a.peer);
        server.stop();
        co_await left(inbox, b.peer);
    });
}
