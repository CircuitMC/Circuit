// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/sessions.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/net_fakes.hpp"
#include "../support/scenario.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <set>

namespace {
using namespace circuit;
using namespace circuit::test;
using protocol::Reader;
constexpr auto level = DimensionId::overworld;
constexpr auto biome = "minecraft:the_void";
constexpr PlayerKey player{1, 5};

// Creative, spawnRadius 0, seed 0. The releases use a different world spawn
// for four layers of stone even though the registry and biome are identical.
constexpr Vec3 bottom{8.5, -64, 8.5};
constexpr Vec3 surface{0.5, -60, 0.5};

WorldDump fresh() {
    WorldDump state{};
    state.entity_namespace = {1, 7};
    state.next_entity_id = 1;
    state.game_rules.emplace("spawnRadius", 0);
    return state;
}

struct World {
    CommandQueue queue;
    std::unique_ptr<runtime::Engine> engine;
    view::Sessions sessions;
    MemoryNetwork network;
    MemoryOutbox out{network};
    int protocol;

    World(const VersionBundle& bundle, bool stone, const WorldDump& initial)
        : sessions(bundle, [stone] {
              view::Sessions::Config config{1, 2, 2, 64, 1000, [stone](const auto&) { return stone ? surface : bottom; }, 1};
              config.use_spawn_radius = true;
              config.flat_biome = biome;
              config.void_preset = !stone;
              return config;
          }(), queue),
          protocol(bundle.protocol) {
        runtime::EngineOptions options;
        if (stone) options.flat_layers = {{"minecraft:stone", 4}};
        engine = restore_engine(bundle, 0, initial, options);
        sessions.restore(engine->dump());
    }

    void tick() {
        sessions.process(network, out, *engine);
        sessions.prepare_tick(*engine);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
    }

    net::ConnId join(net::RegistryLayout layout) {
        const auto peer = network.connect(protocol);
        net::JoinRequest request{peer, {protocol::Uuid{player.hi, player.lo}.text(), "Alice", false, {}}, "en_us", 2, 127, 1};
        request.registry_layout = layout;
        network.admit(std::move(request));
        tick();
        return peer->id();
    }

    std::vector<net::Bytes> enter(Vec3 expected) {
        const auto rejected = join(net::RegistryLayout::minimal);
        require(network.delivered(rejected).kicked && network.delivered(rejected).frames.empty() &&
                !sessions.find(rejected) && sessions.next_ticket() == 1000, "minimal layout has no the_void");
        const auto id = join(net::RegistryLayout::standard);
        require(sessions.find(id) && sessions.find(id)->awaiting_position, "accepted standard registry");
        const server::Wire wire(protocol);
        protocol::Writer confirm;
        network.receive(id, confirm.varint(wire.serverbound(protocol::State::play, "accept_teleportation")).varint(1).take());
        tick();
        const auto avatar = engine->player(player).value().avatar.value();
        require(sessions.find(id) && !sessions.find(id)->awaiting_position && sessions.find(id)->position == expected &&
                avatar.position == expected && avatar.game_mode == 1, "creative body and camera agree");
        require(expected != bottom || !avatar.on_ground, "no invented ground below minimum Y");
        std::vector<net::Bytes> packets;
        for (const auto& frame : network.delivered(id).frames) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(network.threshold());
            decoder.feed(frame).value();
            packets.push_back(decoder.next().value().value());
        }
        network.leave(id);
        tick();
        return packets;
    }
};

// Decode the observed absolute heights and palettes independently of the
// production world codec. Heights are nine-bit offsets from the bottom.
void heights(Reader& r, bool legacy, bool stone) {
    const auto check = [stone](const auto& words) {
        require(words.size() == 37, "seven heights per word");
        for (int i = 0; i < 37; ++i) {
            std::uint64_t expected = 0;
            if (stone)
                for (int j = 0; j < 7 && i * 7 + j < 256; ++j) expected |= 4ULL << (9 * j);
            require(static_cast<std::uint64_t>(words[i]) == expected, "height of every column cell and zero padding");
        }
    };
    if (legacy) {
        const auto maps = protocol::nbt::read_network(r).value();
        require(maps.keys() == std::vector<std::string>{"MOTION_BLOCKING", "WORLD_SURFACE"}, "named heights");
        for (const auto& key : maps.keys()) check(maps.find(key)->array());
    } else {
        std::set<int> ids;
        require(r.varint() == 3, "three numbered heights");
        for (int i = 0; i < 3; ++i) {
            ids.insert(r.varint().value());
            std::vector<std::int64_t> words(r.length(37, 8).value());
            for (auto& word : words) word = r.i64().value();
            check(words);
        }
        require(ids == std::set<int>{1, 4, 5}, "surface and both motion maps");
    }
}

void sections(Reader& r, bool legacy, bool stone) {
    const auto body = r.prefixed_bytes(4096).value();
    Reader data(body);
    const auto single = [&](int id) {
        require(data.u8() == 0 && data.varint() == id && (!legacy || data.varint() == 0), "single palette value");
    };
    for (int i = 0; i < 24; ++i) {
        if (stone && !i) {
            require(data.i16() == 1024 && data.u8() == 4 && data.varint() == 2, "four stone layers");
            const auto first = data.varint().value();
            require((first == 0 || first == 1) && data.varint() == 1 - first && (!legacy || data.varint() == 256),
                    "stone and air");
            for (int j = 0; j < 256; ++j)
                require(data.i64() == ((j < 64) != (first == 1) ? 0x1111111111111111LL : 0), "all 4096 states");
        } else {
            require(data.i16() == 0, "no blocks");
            single(0);
        }
        single(57);
    }
    require(!data.remaining() && r.varint() == 0, "exactly 24 sections and no block entities");
}

void verify(const std::vector<net::Bytes>& packets, bool legacy, bool stone, Vec3 feet) {
    const auto home = stone ? protocol::WirePosition{0, -60, 0} : protocol::WirePosition{8, -64, 8};
    std::set<ChunkPos> columns;
    int positions = 0, spawns = 0, centers = 0, abilities = 0;
    bool clock = false, waiting = false;
    for (const auto& packet : packets) {
        Reader r(packet);
        const auto id = r.varint().value();
        if (id == (legacy ? 0x3a : 0x39)) {
            require(++abilities == 1 && r.u8() == 13 && r.f32() == 0.05f && r.f32() == 0.1f && !r.remaining(),
                    "creative, flight permitted but inactive");
        } else if (id == (legacy ? 0x6b : 0x6a) && !centers) {
            require(positions == 1 && !clock && !spawns, "the joining clock follows the first teleport");
            clock = true;
        } else if (id == (legacy ? 0x5b : 0x5a)) {
            require(clock && ++spawns == 1 && r.position() == home && r.f32() == 0 && !r.remaining(), "shared world spawn");
        } else if (id == (legacy ? 0x42 : 0x41)) {
            require(abilities && ++positions == 1 && r.varint() == 1 && r.f64() == feet.x && r.f64() == feet.y && r.f64() == feet.z,
                    "initial teleport and exact feet");
            require(r.f64() == 0 && r.f64() == 0 && r.f64() == 0 && r.f32() == 0 && r.f32() == 0 &&
                    r.i32() == 0 && !r.remaining(), "absolute, stationary and unrotated");
        } else if (id == (legacy ? 0x23 : 0x22)) {
            require(spawns && !waiting && r.u8() == 13 && r.f32() == 0 && !r.remaining(),
                    "begin loading terrain after the world spawn");
            waiting = true;
        } else if (id == (legacy ? 0x58 : 0x57)) {
            require(waiting && ++centers == 1 && r.varint() == 0 && r.varint() == 0 && !r.remaining(),
                    "one center at the origin");
        } else if (id == (legacy ? 0x28 : 0x27)) {
            const ChunkPos pos{r.i32().value(), r.i32().value()};
            require(abilities && centers && positions && spawns, "login completed before the terrain");
            require(chebyshev_distance(pos, {}) <= 3 && columns.insert(pos).second, "unique visible column");
            heights(r, legacy, stone);
            sections(r, legacy, stone);
            if (!stone) {
                for (int i = 0; i < 6; ++i) require(r.varint() == 0, "four absent light masks and two absent arrays");
                require(!r.remaining(), "no trailing light payload");
            } else require(r.remaining() > 6, "a stone floor in the same biome still has explicit lighting");
        }
    }
    require(columns.size() == 49 && abilities, "entire visible set at distance two");
}

CIRCUIT_TEST("creative sessions project empty and four-layer worlds with the same void biome across checkpoints") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        for (bool stone : {false, true}) {
            const auto feet = stone ? surface : bottom;
            World initial(bundle, stone, fresh());
            verify(initial.enter(feet), bundle.protocol == 769, stone, feet);
            storage::Checkpoint saved{version, std::string(player_rules), 0, initial.engine->dump(), {}};
            const auto restored = storage::decode_checkpoint(storage::encode_checkpoint(saved)).value();
            require(restored == saved && restored.state.players.size() == 1, "offline player preserved");
            World reopened(bundle, stone, restored.state);
            verify(reopened.enter(feet), bundle.protocol == 769, stone, feet);
            if (!stone) {
                // A returning body can be away from the original world spawn.
                auto away = reopened.engine->dump();
                constexpr Vec3 saved_feet{6.5, -42, 3.5};
                away.players.front().avatar.value().position = saved_feet;
                World resumed(bundle, false, away);
                verify(resumed.enter(saved_feet), bundle.protocol == 769, false, saved_feet);
            }
        }
    }
}

CIRCUIT_TEST("void lighting requires a clear loaded neighbourhood and preserves pending samples") {
    constexpr ChunkKey origin{level, {0, 0}}, diagonal{level, {1, 1}}, outer{level, {-2, 0}};
    constexpr BlockPos low{2, -64, 3}, high{2, 319, 3}, corner{15, 64, 15};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        auto engine = restore_engine(bundle, 0, fresh());
        view::ChunkView empty(bundle, nullptr, biome, true);
        view::ChunkView ordinary(bundle, nullptr, biome);
        const auto packet = [&](ChunkKey key) { return empty.chunk(*engine, key).value().bytes; };
        const auto explicit_packet = [&](ChunkKey key) { return ordinary.chunk(*engine, key).value().bytes; };
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 0)}));
        const auto first = packet(diagonal);
        require(first.size() < 2048 && explicit_packet(diagonal).size() > 2048, "the biome alone never opts in");
        require(packet(outer) == explicit_packet(outer), "no inference across the load boundary");

        // An occupied section retains light in all eight neighbours even
        // before the next tick supplies the light sample.
        for (auto end : {low, high}) {
            engine->advance(admit({place(end, blocks::stone())}));
            require(packet(origin) == explicit_packet(origin) && packet(diagonal) == explicit_packet(diagonal),
                    "preserve lower and upper boundary light");
            engine->advance(admit({place(end, blocks::air())}));
            engine->advance({});
            require(packet(diagonal) == first, "return to implicit sky after the edit");
        }
        engine->advance(admit({place(corner, registry_block("glowstone"))}));
        engine->advance({});
        const auto lit = packet(diagonal);
        require(lit == explicit_packet(diagonal) && lit != first, "keep the diagonal light source");
        engine->advance(admit({place(corner, blocks::air())}));
        require(packet(diagonal) == lit, "one tick of retained block light with empty neighbours");
        engine->advance({});
        require(packet(diagonal) == first, "settled air has no explicit arrays");

        engine->advance(admit({RemoveTicket{1}}));
        require(!empty.chunk(*engine, diagonal), "unloaded generation");
        engine->advance(admit({ticket(2, {}, 0)}));
        require(packet(diagonal) == first, "reloaded column does not inherit occupied neighbours");
    }
}

CIRCUIT_TEST("the empty overworld preset rejects unrelated biomes and leaves other dimensions alone") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        bool rejected = false;
        try { (void)view::ChunkView(bundle, nullptr, "minecraft:plains", true); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "an ordinary biome cannot opt into the void preset");
        auto engine = restore_engine(bundle, 0, fresh());
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 0), ticket(2, {}, 0)}, [](auto i) { return level_order[i + 1]; }));
        view::ChunkView empty(bundle, nullptr, biome, true), ordinary(bundle, nullptr, biome);
        for (auto other : {level_order[1], level_order[2]}) {
            const ChunkKey key{other, {}};
            require(empty.chunk(*engine, key).value().bytes == ordinary.chunk(*engine, key).value().bytes,
                    "only the overworld changes");
        }
    }
}
} // namespace
