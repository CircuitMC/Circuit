// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/chunks.hpp"
#include "../../src/view/recovery.hpp"
#include "../../src/view/sessions.hpp"
#include "../../src/server/server_data.hpp"
#include "../support/net_fakes.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <set>

namespace {
using namespace circuit;
using namespace circuit::test;
using protocol::Reader;
constexpr ChunkKey source{DimensionId::overworld, {-2, -1}}, neighbor{DimensionId::overworld, {-1, -1}};
constexpr BlockPos emitter{-17, 0, -8};

struct Maps {
    std::vector<std::int64_t> surface, motion, no_leaves;
};

Maps header(Reader& in, const VersionBundle& bundle, ChunkPos pos) {
    require(in.varint() == (bundle.protocol == 769 ? 0x28 : 0x27) && in.i32() == pos.x && in.i32() == pos.z,
            "chunk ID and signed coordinates");
    if (bundle.protocol == 769) {
        const auto tags = protocol::nbt::read_network(in).value();
        require(tags.keys() == std::vector<std::string>{"MOTION_BLOCKING", "WORLD_SURFACE"}, "network NBT heightmaps");
        return {tags.find("WORLD_SURFACE")->array(), tags.find("MOTION_BLOCKING")->array(), {}};
    }
    require(in.varint() == 3, "three modern heightmaps");
    auto read = [&](int id) {
        require(in.varint() == id, "heightmap type and order");
        std::vector<std::int64_t> values(in.length(37, 8).value());
        for (auto& value : values) value = in.i64().value();
        return values;
    };
    return {read(1), read(4), read(5)};
}

void check_masks(Reader& in, std::int64_t sky, std::int64_t block, std::int64_t sky_empty, std::int64_t block_empty) {
    for (auto want : {sky, block, sky_empty, block_empty})
        require(in.varint() == 1 && in.i64() == want, "exact section mask");
}

void full_sky(Reader& in, int count) {
    require(in.varint() == count, "sky array count");
    for (int i = 0; i < count; ++i) {
        const auto sky = in.prefixed_bytes(2048).value();
        require(sky.size() == 2048 && std::ranges::all_of(sky, [](auto b) { return b == std::byte{255}; }), "full sky");
    }
}

void check_neighbor(const std::vector<view::ChunkPacket>& updates, const VersionBundle& bundle, bool on) {
    require(updates.size() == 1 && updates[0].key == neighbor, "only the watched neighbor");
    Reader in(updates[0].bytes);
    require(in.varint() == (bundle.protocol == 769 ? 0x2b : 0x2a) && in.varint() == -1 && in.varint() == -1,
            "light update and signed VarInt coordinates");
    // Sections 3 and 4 are affected. Bit zero denotes the section below the world.
    check_masks(in, 0x30, on ? 0x30 : 0, 0, on ? 0 : 0x30);
    full_sky(in, 2);
    require(in.varint() == (on ? 2 : 0), "block array count");
    if (on) {
        const auto below = in.prefixed_bytes(2048).value();
        const auto at = in.prefixed_bytes(2048).value();
        require(below.size() == 2048 && at.size() == 2048 &&
                below[section_local_index({-16, -1, -8}) / 2] == std::byte{0xcd} &&
                at[section_local_index({-16, 0, -8}) / 2] == std::byte{0xde}, "ascending sections with even X in low nibble");
    }
    require(!in.remaining(), "no other light data");
}

// The snapshot of a column that just loaded, or whose light could not be used.
struct Dark final : view::recovery::Reads {
    using Reads::Reads;
    std::optional<runtime::ColumnSnapshot> column_light(ChunkKey key) const override { return column(key); }
    std::optional<runtime::ColumnSnapshot> column(ChunkKey key) const override {
        auto image = Reads::column(key);
        image->light.clear();
        image->light_tick.reset();
        image->light_sections.reset();
        return image;
    }
};
} // namespace

CIRCUIT_TEST("view chunks distinguish special air, heightmaps and local and direct palettes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const bool legacy = bundle.protocol == 769;
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const auto& mapping = *evidence::ContentMapping::for_game_version(bundle.schema.content_release);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        auto dump = engine->dump();
        auto& blocks_in = dump.level(source.dimension).blocks;
        // At X=15, Z=15 the lever raises only WORLD_SURFACE, the leaves
        // count for MOTION_BLOCKING, and neither air variant raises any map.
        const std::array stack{blocks::stone(), registry_block("oak_leaves"), blocks::lever(),
                               blocks::cave_air(), blocks::void_air()};
        for (int i = 0; i < 5; ++i) blocks_in.emplace_back(BlockPos{-17, -64 + i, -1}, stack[i].raw());
        // Force a direct palette in the next section. Leave cell 255 empty.
        for (int i = 0; i < 258; ++i) {
            if (i == 255) continue;
            const auto state = mapping.block(tables.notation(i + 1).value()).value();
            blocks_in.emplace_back(BlockPos{-32 + i % 16, -48 + i / 256, -16 + i / 16 % 16}, state.raw());
        }
        canonicalize(dump);
        engine = restore_engine(bundle, 1, dump);
        view::ChunkView view(bundle);
        const auto packet = view.chunk(*engine, source).value();
        Reader in(packet.bytes);
        auto maps = header(in, bundle, source.pos);
        auto top = [](const auto& map) {
            require(map.size() == 37, "seven heights per long");
            return (static_cast<std::uint64_t>(map.back()) >> 27) & 511;
        };
        require(top(maps.surface) == 3 && top(maps.motion) == 2 && (legacy || top(maps.no_leaves) == 1), "three height predicates");

        const auto encoded = in.prefixed_bytes(65536).value();
        Reader data(encoded);
        const auto biome = *server::registry_index(*server::synced_registries(bundle.protocol), "minecraft:worldgen/biome", "minecraft:plains");
        const auto plains = [&] {
            require(data.u8() == 0 && data.varint() == biome && (!legacy || data.varint() == 0), "single biome");
        };
        require(data.i16() == 3 && data.u8() == 4 && data.varint() == 6 && data.varint() == 0, "special air has IDs but no count");
        for (auto state : stack) require(data.varint() == tables.state_id(mapping.notation(state)).value(), "palette order");
        if (legacy) require(data.varint() == 256, "prefixed local array");
        for (unsigned word = 0; word < 256; ++word) {
            const auto value = word % 16 == 15 && word < 80 ? std::uint64_t{word / 16 + 1} << 60 : 0;
            require(static_cast<std::uint64_t>(data.i64().value()) == value, "local palette data");
        }
        plains();
        require(data.i16() == 257 && data.u8() == 15 && (!legacy || data.varint() == 1024), "direct array width and length");
        for (int i = 0; i < 4096; i += 4) {
            std::uint64_t expected = 0;
            for (int j = 0; j < 4; ++j)
                if (i + j < 258 && i + j != 255) expected |= static_cast<std::uint64_t>(i + j + 1) << (15 * j);
            require(static_cast<std::uint64_t>(data.i64().value()) == expected, "global IDs do not cross long boundaries");
        }
        plains();
        for (int i = 2; i < 24; ++i) {
            require(data.i16() == 0 && data.u8() == 0 && data.varint() == 0 && (!legacy || data.varint() == 0), "empty section");
            plains();
        }
        require(!data.remaining() && in.varint() == 0, "section length and empty block entity list");
        require(view.light_updates(*engine).empty(), "restore starts with a full chunk and no light replay");
    }
}

CIRCUIT_TEST("chunk heights and section counts follow the target palette at a column edge") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        auto state = engine->dump();
        auto& cells = state.level(neighbor.dimension).blocks;
        // First cell of the neighboring column. A bush exists only on
        // 1.21.8 and raises WORLD_SURFACE alone there.
        cells.emplace_back(BlockPos{-16, -64, -16}, registry_block("dirt").raw());
        cells.emplace_back(BlockPos{-16, -63, -16}, registry_block("bush").raw());
        canonicalize(state);
        engine = restore_engine(bundle, 1, state);
        view::ChunkView view(bundle);
        const auto packet = view.chunk(*engine, neighbor).value();
        Reader in(packet.bytes);
        const auto maps = header(in, bundle, neighbor.pos);
        const int visible = bundle.protocol == 769 ? 1 : 2;
        require(maps.surface.front() == visible && maps.motion.front() == 1 &&
                (bundle.protocol == 769 || maps.no_leaves.front() == 1), "only visible blocks raise the maps");
        const auto encoded = in.prefixed_bytes(65536).value();
        Reader data(encoded);
        require(data.i16() == visible, "section count agrees with the palette");
    }
}

CIRCUIT_TEST("view chunks embed existing beacons for persistent player sessions without a duplicate update") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        WorldDump initial{};
        initial.entity_namespace = {1, 7};
        initial.next_entity_id = 1;
        auto engine = restore_engine(bundle, 1, initial);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        engine->advance(admit({place({-18, -60, -12}, blocks::beacon()),
                               place({-19, -60, -12}, blocks::chest())}));
        view::ChunkView view(bundle);
        const auto packet = view.chunk(*engine, source).value();
        require(packet.beacons.empty(), "no second copy after the batch");
        Reader in(packet.bytes);
        header(in, bundle, source.pos);
        in.prefixed_bytes(65536).value();
        require(in.varint() == 1 && in.u8() == 0xe4 && in.i16() == -60 && in.varint() == 15, "packed XZ, signed Y and beacon type");
        auto expected = protocol::nbt::Tag::compound();
        expected.set("Levels", protocol::nbt::Tag::int_(0));
        require(protocol::nbt::read_network(in).value() == expected, "beacon levels only");
    }
}

CIRCUIT_TEST("view chunks use dimension heights and full sky before the first light sample") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        auto engine = make_engine(bundle, 1);
        view::ChunkView view(bundle);
        require(!view.chunk(*engine, source), "no packet for missing column");
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 0), ticket(2, {}, 0), ticket(3, {}, 0)}, [](auto i) { return level_order[i]; }));
        for (auto level : level_order) {
            const auto packet = view.chunk(*engine, {level, {}}).value();
            require(packet.key.dimension == level, "dimension is part of the watch key");
            Reader in(packet.bytes);
            const auto maps = header(in, bundle, {});
            const int sections = level == DimensionId::overworld ? 24 : 16;
            require(maps.motion.size() == 37 && maps.surface.size() == 37, "nine bits even at height 256");
            require(in.prefixed_bytes(256).value().size() == static_cast<std::size_t>(sections * (bundle.protocol == 769 ? 8 : 6)),
                    "dimension-specific section count");
            require(in.varint() == 0, "empty block entity list");
            const auto all = (1LL << (sections + 2)) - 1;
            check_masks(in, all - 1, 0, 1, all);
            full_sky(in, sections + 1);
            require(in.varint() == 0 && !in.remaining(), "no block light");
        }
        engine->advance({});
        require(view.light_updates(*engine).empty(), "the first sample matches the initial full sky");
    }
}

CIRCUIT_TEST("view chunks publish delayed neighbor light and isolate generations on reload") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        auto engine = make_engine(bundle, 1);
        view::ChunkView view(bundle);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        const auto first = view.chunk(*engine, neighbor).value();
        view::ChunkView stale(bundle);
        require(stale.chunk(*engine, neighbor).value().bytes == first.bytes, "same generation for a lagging observer");
        engine->advance(admit({place(emitter, registry_block("glowstone"))}));
        require(view.light_updates(*engine).empty(), "no light before propagation");
        engine->advance({});
        require(engine->changes().blocks.empty() && engine->changes().chunks.empty(), "light with no column writes");
        require(view.chunk(*engine, neighbor).value().bytes != first.bytes, "a new watcher gets current light");
        check_neighbor(view.light_updates(*engine), bundle, true);
        require(view.light_updates(*engine).empty(), "no duplicate on repeated observation");
        engine->advance(admit({RemoveTicket{1}}));
        require(!engine->column(neighbor) && view.light_updates(*engine).empty(), "no packet while unloaded");
        engine->advance(admit({ticket(2, source.pos, 0)}));
        const auto first_again = view.chunk(*engine, neighbor).value();
        require(first_again.generation == first.generation + 1 && first_again.bytes == first.bytes,
                "a reload sends the initial fallback instead of old light");
        engine->advance({});
        check_neighbor(view.light_updates(*engine), bundle, true);
        require(stale.light_updates(*engine).empty(), "old baseline cannot authorize a new generation");
        engine->advance(admit({place(emitter, blocks::air())}));
        require(view.light_updates(*engine).empty(), "removal also waits a tick");
        engine->advance({});
        check_neighbor(view.light_updates(*engine), bundle, false);
        view.forget(neighbor);
        engine->advance(admit({place(emitter, registry_block("glowstone"))}));
        engine->advance({});
        require(view.light_updates(*engine).empty(), "no updates after the last watcher leaves");
        require(stale.light_updates(*engine).empty(), "a new chunk is required before any further light updates");
    }
}

CIRCUIT_TEST("a chunk sent without its light gets it in the next tick, although nothing changes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        engine->advance(admit({place(emitter, registry_block("glowstone"))}));
        for (int i = 0; i < 3; ++i) engine->advance({});
        view::ChunkView view(bundle);
        require(view.chunk(Dark(*engine), neighbor).has_value(), "the chunk is sent all the same");
        engine->advance({});
        require(engine->light_candidates().empty(), "a quiet world");
        require(view.light_updates(Dark(*engine)).empty(), "still no light to send");
        engine->advance({});
        check_neighbor(view.light_updates(*engine), bundle, true);
        engine->advance({});
        require(view.light_updates(*engine).empty(), "once");
        view.forget(neighbor);
        require(view.chunk(Dark(*engine), neighbor).has_value(), "sent again");
        view.forget(neighbor);
        engine->advance({});
        require(view.light_updates(*engine).empty(), "nothing for a forgotten chunk");
    }
}

CIRCUIT_TEST("a second watcher without light recovers while the first can still receive a clear") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        engine->advance(admit({place(emitter, registry_block("glowstone"))}));
        engine->advance({});
        view::ChunkView view(bundle);
        const auto first = view.chunk(*engine, neighbor).value();
        const auto second = view.chunk(Dark(*engine), neighbor).value();
        require(first.generation == second.generation && first.bytes != second.bytes, "same column, missing light");
        engine->advance({});
        require(engine->light_candidates().empty(), "the emitter is unchanged");
        check_neighbor(view.light_updates(*engine), bundle, true);
        engine->advance({});
        require(view.light_updates(*engine).empty(), "the missing light is repaired once");

        engine->advance(admit({place(emitter, blocks::air())}));
        require(view.chunk(Dark(*engine), neighbor).has_value(), "another join before propagation");
        engine->advance({});
        check_neighbor(view.light_updates(*engine), bundle, false);
    }
}

CIRCUIT_TEST("view chunks keep dispenser contents out of clientbound chunk data") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        engine->advance(admit({place(emitter, blocks::dispenser(Direction::east))}));
        engine->advance({}); // include the dispenser in the light sample
        view::ChunkView view(bundle);
        const auto initial = view.chunk(*engine, source).value();
        engine->advance(admit({insert(emitter, 0, items::stone, 3)}));
        const auto column = engine->column(source).value();
        require(column.block_entities.size() == 1 && column.block_entities[0].second.slots.at(0).count == 3,
                "the snapshot includes stored items");
        const auto updated = view.chunk(*engine, source).value();
        require(initial.bytes == updated.bytes, "no container inventory in a chunk");
        Reader in(updated.bytes);
        header(in, bundle, source.pos);
        require(!in.prefixed_bytes(65536).value().empty() && in.varint() == 0, "the block entity list is empty");
    }
}

namespace {
// Decode the one-layer world without calling the production section encoder.
void check_flat_biome(const protocol::Bytes& packet, const VersionBundle& bundle, ChunkPos pos, int biome) {
    Reader in(packet);
    header(in, bundle, pos);
    const auto payload = in.prefixed_bytes(65536).value();
    Reader sections(payload);
    const bool legacy = bundle.protocol == 769;
    for (int y = 0; y < bundle.world.sections(); ++y) {
        if (y == 0) {
            require(sections.i16() == 256 && sections.u8() == 4 && sections.varint() == 2,
                    "one stone layer in the bottom section");
            require(sections.varint() == 0 && sections.varint() == 1 && (!legacy || sections.varint() == 256),
                    "air and stone in the local palette");
            sections.raw(256 * 8).value();
        } else {
            require(sections.i16() == 0 && sections.u8() == 0 && sections.varint() == 0 &&
                    (!legacy || sections.varint() == 0), "an empty block section");
        }
        require(sections.u8() == 0 && sections.varint() == biome && (!legacy || sections.varint() == 0),
                "each section uses the receiving connection's biome registry");
    }
    require(!sections.remaining() && in.varint() == 0, "exact section boundary and no block entities");
}

std::set<ChunkPos> check_flat_columns(MemoryNetwork& network, net::ConnId id, const VersionBundle& bundle, int biome) {
    std::set<ChunkPos> seen;
    for (const auto& frame : network.delivered(id).frames) {
        protocol::FrameDecoder decoder;
        decoder.set_compression(network.threshold());
        decoder.feed(frame).value();
        const auto packet = decoder.next().value().value();
        Reader in(packet);
        if (in.varint() != (bundle.protocol == 769 ? 0x28 : 0x27)) continue;
        const ChunkPos pos{in.i32().value(), in.i32().value()};
        require(chebyshev_distance(pos, {}) <= 3 && seen.insert(pos).second, "no duplicate or out-of-range column");
        check_flat_biome(packet, bundle, pos, biome);
    }
    require(seen.size() == 49, "both batches received");
    return seen;
}

bool invalid_biome(auto create) {
    try {
        create();
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}
} // namespace

CIRCUIT_TEST("registry layouts reach every section through admission and paused batches") {
    using net::RegistryLayout;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {}).value());
        // The observed standard registry orders biome keys lexically.
        for (auto& r : data->registries)
            if (r.registry == "minecraft:worldgen/biome") std::ranges::sort(r.entries);
        require(server::registry_index(data->registries, "minecraft:worldgen/biome", "minecraft:plains") == 40,
                "both standard registries place plains at ID 40");
        runtime::EngineOptions options;
        options.overworld_floor_y = -61;
        auto engine = make_engine(bundle, 17, options);
        CommandQueue queue;
        view::Sessions::Config config{2, 2, 2, 64, 1000, [](const auto&) { return Vec3{0.5, -60, 0.5}; }};
        config.data = data;
        view::Sessions sessions(bundle, config, queue);
        MemoryNetwork network;
        MemoryOutbox out(network);
        const auto add = [&](RegistryLayout layout, unsigned player) {
            const protocol::Uuid uuid{42, player};
            auto peer = network.connect(bundle.protocol);
            net::JoinRequest join{peer, {uuid.text(), "Player" + std::to_string(player), false, {}}, "en_us", 2};
            join.registry_layout = layout;
            network.admit(std::move(join));
            return peer->id();
        };
        const auto advance = [&] {
            sessions.process(network, out, *engine);
            sessions.prepare_tick(*engine);
            engine->advance(queue.drain());
            for (int i = 0; i < 2; ++i) {
                sessions.publish(*engine, out);
                out.flush();
            }
        };
        const auto invalid = add(static_cast<RegistryLayout>(99), 3);
        const auto small = add(RegistryLayout::minimal, 1);
        const auto full = add(RegistryLayout::standard, 2);
        advance();
        require(network.delivered(invalid).kicked == "Invalid play session" && !sessions.find(invalid),
                "reject an unknown layout before admitting a player");
        const auto check = [&](net::ConnId id, int biome) { return check_flat_columns(network, id, bundle, biome); };
        const auto columns = check(small, 0);
        require(columns == check(full, 40), "both layouts observe the same world");
        network.leave(small);
        const auto replacement = add(RegistryLayout::standard, 1);
        advance();
        require(replacement.slot == small.slot && replacement.generation != small.generation &&
                check(replacement, 40) == columns && check(full, 40) == columns,
                "the same player and slot can rejoin with a different registry layout");
    }
}

CIRCUIT_TEST("registry layouts retain configured biome IDs across a world restore") {
    using net::RegistryLayout;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        runtime::EngineOptions options;
        options.overworld_floor_y = -61;
        auto engine = make_engine(bundle, 19, options);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        // Exercise a two-byte VarInt so a fixed offset patch cannot pass.
        std::vector<server::RegistryEntries> tables{{"minecraft:worldgen/biome", {}}};
        std::vector<std::string> names;
        for (int i = 0; i < 130; ++i) names.push_back("test:biome_" + std::to_string(i));
        for (const auto& name : names) tables.front().entries.push_back(name);
        bool rejected = false;
        try {
            view::ChunkView missing(bundle, &tables);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        require(rejected, "never guess a standard biome for a missing key");
        tables.front().entries.push_back("minecraft:plains");
        for (int pass = 0; pass < 2; ++pass) {
            if (pass) engine = restore_engine(bundle, 19, engine->dump(), options);
            view::ChunkView view(bundle, &tables);
            for (const auto layout : {RegistryLayout::standard, RegistryLayout::minimal, RegistryLayout::standard}) {
                const auto packet = view.chunk(*engine, source, layout).value();
                check_flat_biome(packet.bytes, bundle, source.pos, layout == RegistryLayout::minimal ? 0 : 130);
            }
            require(view.light_updates(*engine).empty(), "layout selection alone does not dirty the column");
        }
    }
}

CIRCUIT_TEST("first-generation projection changes the chunk stream while keeping current session tickets") {
    using net::RegistryLayout;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        for (const bool original : {false, true}) {
            runtime::EngineOptions options;
            options.overworld_floor_y = -61;
            auto engine = make_engine(bundle, 17, options);
            CommandQueue queue;
            view::Sessions::Config config{2, 6, 4, 64, 1000, [](const auto&) { return Vec3{0.5, -60, 0.5}; }};
            if (original) config.chunk_projection = view::ChunkProjection::first_generation;
            view::Sessions sessions(bundle, config, queue);
            MemoryNetwork network;
            MemoryOutbox out(network);
            const auto join = [&](unsigned n, RegistryLayout layout) {
                const protocol::Uuid uuid{42, n};
                auto peer = network.connect(bundle.protocol);
                net::JoinRequest request{peer, {uuid.text(), "Player" + std::to_string(n), false, {}}, "en_us", 3};
                request.registry_layout = layout;
                network.admit(std::move(request));
                return peer->id();
            };
            const auto full = join(1, RegistryLayout::standard);
            const auto small = join(2, RegistryLayout::minimal);
            sessions.take(network, out, {});
            sessions.prepare_tick();
            const auto commands = queue.drain();
            require(commands.size() == 6 && contracts::get<AddTicket>(commands[0].body) ==
                    AddTicket{1000, {}, 6, TicketType::player_loading, 31} && contracts::get<AddTicket>(commands[1].body) ==
                    AddTicket{1001, {}, 0, TicketType::player_simulation, 27}, "unchanged server loading and simulation");
            engine->advance(commands);
            for (int i = 0; i < 4; ++i) {
                sessions.publish(*engine, out);
                out.flush();
            }
            const server::Wire wire(bundle.protocol);
            for (const auto id : {full, small}) {
                std::set<ChunkPos> seen;
                const auto& frames = network.delivered(id).frames;
                for (std::size_t i = 0; i < frames.size(); ++i) {
                    protocol::FrameDecoder decoder;
                    decoder.set_compression(network.threshold());
                    decoder.feed(frames[i]).value();
                    const auto packet = decoder.next().value().value();
                    if (!i) require(packet == wire.join_game({1, 2, 6, 4, 0, 0}), "advertise the server limit");
                    Reader in(packet);
                    if (in.varint() != (bundle.protocol == 769 ? 0x28 : 0x27)) continue;
                    const ChunkPos pos{in.i32().value(), in.i32().value()};
                    require(seen.insert(pos).second && chebyshev_distance(pos, {}) <= (original ? 3 : 4),
                            "no repeated or out-of-range coordinates");
                    check_flat_biome(packet, bundle, pos, original || id == small ? 0 : 40);
                }
                require(seen.size() == (original ? 49u : 81u), "both layouts cover the selected footprint");
            }
        }
    }
}

CIRCUIT_TEST("flat biomes use every standard key in occupied and empty overworld sections") {
    using net::RegistryLayout;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        const auto& tables = *server::synced_registries(bundle.schema.registries);
        const auto row = std::ranges::find(tables, "minecraft:worldgen/biome", &server::RegistryEntries::registry);
        require(row != tables.end() && row->entries.size() == 65 && std::ranges::is_sorted(row->entries) &&
                row->entries[14] == "minecraft:desert" && row->entries[40] == "minecraft:plains",
                "the ordered standard registry in both official configurations");
        runtime::EngineOptions options;
        options.overworld_floor_y = -61;
        auto engine = make_engine(bundle, 41, options);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        view::ChunkView original(bundle);
        const auto plains = original.chunk(*engine, source).value().bytes;
        for (std::size_t i = 0; i < row->entries.size(); ++i) {
            view::ChunkView chunks(bundle, nullptr, row->entries[i]);
            const auto bytes = chunks.chunk(*engine, source).value().bytes;
            check_flat_biome(bytes, bundle, source.pos, static_cast<int>(i));
            require((bytes == plains) == (i == 40) && chunks.supports(RegistryLayout::standard),
                    "only explicit plains reproduces the default standard packet");
            require(chunks.supports(RegistryLayout::minimal) == (i == 40),
                    "only plains has a representation in the minimal registry");
        }
        view::ChunkView desert(bundle, nullptr, "minecraft:desert");
        require(invalid_biome([&] { (void)desert.chunk(*engine, source, RegistryLayout::minimal); }) &&
                invalid_biome([&] { (void)desert.chunk(*engine, source, static_cast<RegistryLayout>(255)); }),
                "direct projections reject incompatible and unknown layouts");
        check_flat_biome(desert.chunk(*engine, source).value().bytes, bundle, source.pos, 14);
    }
}

CIRCUIT_TEST("flat biomes resolve the advertised table once and reject missing or ambiguous keys") {
    constexpr std::string_view registry = "minecraft:worldgen/biome";
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        std::vector<server::RegistryEntries> tables{{registry, {"minecraft:plains", "minecraft:desert", "test:extra"}}};
        const auto rejected = [&](std::string_view key) {
            return invalid_biome([&] { view::ChunkView chunks(bundle, &tables, key); });
        };
        for (auto key : {"", "desert", ":desert", "minecraft:", "minecraft:Desert", "minecraft:desert ",
                         "minecraft:missing", "test:extra", "minecraft:forest"})
            require(rejected(key), "only a canonical release key present in the advertised table");
        auto& entries = tables.front().entries;
        for (auto bad : {"", ":invalid", "missing_namespace", "INVALID:key", "test:two:colons", "test:extra",
                         "minecraft:desert", "minecraft:plains"}) {
            entries.push_back(bad);
            require(rejected("minecraft:desert"), "a corrupt or duplicate entry cannot shift a biome ID");
            entries.pop_back();
        }
        entries.erase(entries.begin());
        require(rejected("minecraft:desert"), "other dimensions still need plains");
        entries.insert(entries.begin(), "minecraft:plains");
        tables.push_back({registry, {"minecraft:forest"}});
        require(rejected("minecraft:desert"), "ambiguous registry even if the first table has the requested key");
        tables.clear();
        require(rejected("minecraft:desert"), "missing biome registry");

        // An ID above 127 occupies two bytes. Destroy the key storage before
        // publication to catch any dependence on a caller's string views.
        const auto make = [&] {
            std::vector<std::string> names;
            for (int i = 0; i < 130; ++i) names.push_back("test:extra_" + std::to_string(i));
            std::vector<server::RegistryEntries> shifted{{registry, {"minecraft:plains"}}};
            for (const auto& name : names) shifted.front().entries.push_back(name);
            std::string chosen = "minecraft:desert";
            shifted.front().entries.push_back(chosen);
            return view::ChunkView(bundle, &shifted, chosen);
        };
        runtime::EngineOptions options;
        options.overworld_floor_y = -61;
        auto engine = make_engine(bundle, 41, options);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        const auto dump = engine->dump();
        for (int pass = 0; pass < 2; ++pass) {
            if (pass) engine = restore_engine(bundle, 41, dump, options);
            auto chunks = make();
            check_flat_biome(chunks.chunk(*engine, source).value().bytes, bundle, source.pos, 131);
            require(engine->dump() == dump, "choosing a biome is a projection of the same snapshot");
        }
    }
}

CIRCUIT_TEST("flat biomes reject a minimal player before admission and preserve a compatible session") {
    using net::RegistryLayout;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {}).value());
        for (auto& r : data->registries)
            if (r.registry == "minecraft:worldgen/biome") std::ranges::reverse(r.entries);
        require(server::registry_index(data->registries, "minecraft:worldgen/biome", "minecraft:desert") == 50,
                "the actual standard layout differs from the release default");
        WorldDump state{};
        state.entity_namespace = {1, 7};
        state.next_entity_id = 1;
        runtime::EngineOptions options;
        options.overworld_floor_y = -61;
        auto engine = restore_engine(bundle, 41, state, options);
        CommandQueue queue;
        int spawns = 0;
        view::Sessions::Config config{1, 2, 2, 64, 1000, [&](const auto&) { ++spawns; return Vec3{8.5, -60, 8.5}; }};
        config.data = data;
        config.flat_biome = "minecraft:desert";
        config.chunk_projection = view::ChunkProjection::first_generation;
        require(invalid_biome([&] { view::Sessions sessions(bundle, config, queue); }),
                "the historical plains projection cannot silently substitute a biome");
        config.chunk_projection = view::ChunkProjection::current;
        view::Sessions sessions(bundle, config, queue);
        config.flat_biome = "minecraft:plains";
        sessions.restore(state);
        MemoryNetwork network;
        MemoryOutbox out(network);
        const auto connect = [&](RegistryLayout layout) {
            const protocol::Uuid uuid{42, 7};
            auto peer = network.connect(bundle.protocol);
            net::JoinRequest request{peer, {uuid.text(), "Visitor", false, {}}, "en_us", 2};
            request.registry_layout = layout;
            network.admit(std::move(request));
            sessions.process(network, out, *engine);
            out.flush();
            return peer->id();
        };
        const auto reject = [&] {
            const auto id = connect(RegistryLayout::minimal);
            const auto& received = network.delivered(id);
            require(received.kicked == "Client registry cannot represent this world's biome" && received.frames.empty() &&
                    !sessions.find(id) && queue.drain().empty(), "only a disconnect, no player action or ticket");
            return id;
        };
        const auto first = reject();
        require(sessions.size() == 0 && sessions.next_ticket() == 1000 && !spawns, "no allocation or world spawn lookup");
        const auto id = connect(RegistryLayout::standard);
        require(id.slot == first.slot && id.generation > first.generation && sessions.size() == 1 &&
                sessions.find(id) && sessions.find(id)->number == 1 && sessions.find(id)->ticket == 1000 &&
                sessions.next_ticket() == 1002 && spawns == 1, "reuse the slot and first avatar and ticket IDs");
        sessions.prepare_tick(*engine);
        engine->advance(queue.drain());
        for (int i = 0; i < 2; ++i) {
            sessions.publish(*engine, out);
            out.flush();
        }
        check_flat_columns(network, id, bundle, 50);
        reject();
        require(sessions.size() == 1 && sessions.find(id) && !network.delivered(id).kicked &&
                sessions.next_ticket() == 1002 && spawns == 1, "an incompatible duplicate cannot evict the original player");
    }
}

CIRCUIT_TEST("biome section palettes use local and direct widths in both air and solid sections") {
    constexpr std::array sizes{9, 1, 2, 3, 4, 5, 8, 9, 3, 2, 1, 9};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto tables = *server::synced_registries(bundle.schema.registries);
        auto& entries = std::ranges::find(tables, "minecraft:worldgen/biome", &server::RegistryEntries::registry)->entries;
        require(entries.size() == 65, "known standard biome registry");
        std::vector<std::string> names;
        for (int i = 0; i < 9; ++i) names.emplace_back(entries[i]);
        std::ranges::reverse(entries);
        const auto source_field = gameplay::BiomeField::create(bundle, 41, names, [sizes](ChunkPos p) {
            require(p == source.pos, "use the position of the requested chunk");
            gameplay::BiomeField::Cells cells(1536);
            for (std::size_t i = 0; i < cells.size(); ++i)
                cells[i] = static_cast<std::uint8_t>((i % 64) % sizes[i / 64 % sizes.size()]);
            return cells;
        }).value();
        view::ChunkView chunks(bundle, &tables, view::default_flat_biome, false, source_field);
        require(!chunks.supports(net::RegistryLayout::minimal), "the minimal layout cannot drop a biome field");
        runtime::EngineOptions options;
        options.overworld_floor_y = -61;
        auto engine = make_engine(bundle, 41, options);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        const auto frame = chunks.chunk(*engine, source).value().bytes;
        Reader packet(frame);
        header(packet, bundle, source.pos);
        const auto payload = packet.prefixed_bytes(65536).value();
        Reader data(payload);
        const bool legacy = bundle.protocol == 769;
        for (int s = 0; s < 24; ++s) {
            if (s == 0) {
                require(data.i16() == 256 && data.u8() == 4 && data.varint() == 2 &&
                        data.varint() == 0 && data.varint() == 1 && (!legacy || data.varint() == 256), "floor");
                data.raw(2048).value();
            } else {
                require(data.i16() == 0 && data.u8() == 0 && data.varint() == 0 &&
                        (!legacy || data.varint() == 0), "empty block palette");
            }
            const auto n = sizes[s % sizes.size()];
            const auto bits = data.u8().value();
            if (n == 1) {
                require(bits == 0 && data.varint() == 64 && (!legacy || data.varint() == 0), "single biome");
                continue;
            }
            const auto width = n > 8 ? 7u : std::bit_width(static_cast<unsigned>(n - 1));
            require(bits == width, "use the transmitted registry size for direct indices");
            if (n <= 8) {
                require(data.varint() == n, "local palette size");
                for (int i = 0; i < n; ++i) require(data.varint() == 64 - i, "remap every local slot");
            }
            const int per = 64 / bits;
            require(!legacy || data.varint() == (63 + per) / per, "legacy packed long count");
            for (int i = 0; i < 64; i += per) {
                auto word = static_cast<std::uint64_t>(data.i64().value());
                for (int j = i; j < std::min(i + per, 64); ++j) {
                    const auto want = n > 8 ? 64 - j % n : j % n;
                    require((word & ((1u << bits) - 1)) == static_cast<unsigned>(want), "X-fastest biome index");
                    word >>= bits;
                }
                require(word == 0, "word padding is zero");
            }
        }
        require(!data.remaining() && packet.varint() == 0, "exact payload and empty block entity list");
        entries.pop_back();
        require(invalid_biome([&] { view::ChunkView bad(bundle, &tables, view::default_flat_biome, false, source_field); }),
                "reject a registry that omits a sampled biome");
        require(invalid_biome([&] { view::ChunkView bad(bundle, nullptr, "minecraft:desert", false, source_field); }),
                "do not override a flat preset");
        const auto& other = **BundleRegistry::select_for_simulation(bundle.protocol == 769 ? "java-1.21.8" : "java-1.21.4");
        require(invalid_biome([&] { view::ChunkView bad(other, nullptr, view::default_flat_biome, false, source_field); }),
                "cross-version fields are invalid even if their names are known");
    }
}

CIRCUIT_TEST("direct biome encoding checks every cell before writing the palette") {
    std::array<std::int32_t, 64> ids{};
    for (int i = 0; i < 16; ++i) ids[i] = i;
    for (auto bad : {-1, 65, INT32_MAX}) {
        ids.back() = bad;
        protocol::Writer w;
        require(invalid_biome([&] { server::encode_biomes(w, ids, 65, false); }) && w.bytes().empty(),
                "an invalid cell beyond the switch to direct indices cannot be truncated");
    }
}

CIRCUIT_TEST("stored biome palettes override the generator and use the negotiated registry in every dimension") {
    using gameplay::BiomeField;
    using gameplay::ColumnBiomes;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto tables = *server::synced_registries(bundle.schema.registries);
        constexpr auto registry = "minecraft:worldgen/biome";
        auto& entries = std::ranges::find(tables, registry, &server::RegistryEntries::registry)->entries;
        std::ranges::reverse(entries);
        const auto id = [&](std::string_view name) { return server::registry_index(tables, registry, name).value(); };
        const bool legacy = bundle.protocol == 769;
        const std::array<std::string, 1> names{"minecraft:plains"};
        const auto field = BiomeField::create(bundle, 42, names, [](ChunkPos) {
            return BiomeField::Cells(1536);
        }).value();
        view::ChunkView varied(bundle, &tables, view::default_flat_biome, false, field, true);
        view::ChunkView fixed(bundle, &tables, view::default_flat_biome, false, {}, true);
        view::ChunkView fresh(bundle, &tables);
        require(!fixed.supports(net::RegistryLayout::minimal) && fresh.supports(net::RegistryLayout::minimal),
                "only a world with saved overrides requires a full layout when plains are the default");
        for (auto dim : contracts::level_order) for (int kind : {0, 1, 2}) {
            const ChunkKey key{dim, {-1, 2}};
            WorldDump start;
            start.entity_namespace = entity::Uuid{27, 58};
            start.next_entity_id = 1;
            ColumnBiomes saved;
            if (kind == 1) saved = ColumnBiomes::create(dim, {"minecraft:desert"}, {}).value();
            if (kind == 2) {
                BiomeField::Cells cells(ColumnBiomes::cell_count(dim));
                for (std::size_t i = 0; i < cells.size(); ++i) cells[i] = (i + i / 64) % 2;
                saved = ColumnBiomes::create(dim, {"minecraft:desert", "minecraft:forest"}, std::move(cells)).value();
            }
            start.level(dim).chunks.push_back({key.pos, 3, ChunkLevel::unloaded, 34, 34, 0, 0, saved});
            auto engine = restore_engine(bundle, 42, start);
            Admissions admit;
            engine->advance(admit({ticket(2, key.pos, 0)}, [dim](auto) { return dim; }));
            const auto frame = varied.chunk(*engine, key).value().bytes;
            require(fixed.chunk(*engine, key).value().bytes == frame, "an override wins over both fallback sources");
            Reader packet(frame);
            header(packet, bundle, key.pos);
            const auto payload = packet.prefixed_bytes(65536).value();
            Reader data(payload);
            for (int s = 0; s < bundle.shape(dim).sections(); ++s) {
                require(data.i16() == 0 && data.u8() == 0 && data.varint() == 0 &&
                        (!legacy || data.varint() == 0), "empty block palette");
                if (kind != 2) {
                    const auto expected = kind == 1 ? "minecraft:desert" :
                        dim == DimensionId::overworld ? "minecraft:plains" :
                        dim == DimensionId::the_nether ? "minecraft:nether_wastes" : "minecraft:the_end";
                    require(data.u8() == 0 && data.varint() == id(expected) && (!legacy || data.varint() == 0), "singleton");
                    continue;
                }
                require(data.u8() == 1 && data.varint() == 2, "two-entry palette");
                const auto first = data.varint().value(), second = data.varint().value();
                require(!legacy || data.varint() == 1, "one packed word");
                auto word = static_cast<std::uint64_t>(data.i64().value());
                for (int i = 0; i < 64; ++i) {
                    require(((word & 1) ? second : first) == id((s + i) % 2 ? "minecraft:forest" : "minecraft:desert"),
                            "every quart cell uses its own registry index");
                    word >>= 1;
                }
            }
            require(!data.remaining(), "exact number of sections");
        }
    }
}

CIRCUIT_TEST("v15 Nether and End columns carry block light but no sky masks on entry, updates or reentry") {
    // Two witnesses across the corner of a section. The light update should
    // change block nibbles in the diagonal column, including one section below.
    constexpr BlockPos lamp{527, 208, 527};
    constexpr ChunkPos center{32, 32}, target{33, 33};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = {3, 5};
        auto engine = restore_engine(bundle, 17, state);
        view::ChunkView view(bundle);
        Admissions admit;
        auto step = [&](std::vector<CommandBody> inputs = {}) {
            engine->advance(admit(std::move(inputs), [](auto i) { return level_order[i + 1]; }));
        };
        const auto check = [](Reader& in, bool lit) {
            const auto mask = [&]() {
                const auto count = in.varint().value();
                require(count == 0 || count == 1, "block light mask size");
                return count ? in.i64().value() : 0;
            };
            require(in.varint() == 0, "no sky data mask");
            const auto block = mask();
            require(in.varint() == 0, "no empty sky mask");
            const auto empty = mask();
            require(!(empty & block) && block == (lit ? 0x6000 : 0), "local block light masks");
            require(in.varint() == 0 && in.varint() == (lit ? 2 : 0), "only block arrays");
            if (lit) {
                const auto low = in.prefixed_bytes(2048).value();
                const auto high = in.prefixed_bytes(2048).value();
                require(low.size() == 2048 && high.size() == 2048 &&
                        low[section_local_index({528, 207, 528}) / 2] == std::byte{0xbc} &&
                        high[section_local_index({528, 208, 528}) / 2] == std::byte{0xcd}, "corner radiance and packing");
            }
            require(!in.remaining(), "end of light arrays");
        };
        const auto capture = [&](bool lit) {
            for (auto dim : {DimensionId::the_nether, DimensionId::the_end}) {
                const auto packet = view.chunk(*engine, {dim, target}, net::RegistryLayout::standard).value();
                Reader in(packet.bytes);
                header(in, bundle, target);
                in.prefixed_bytes(65536).value();
                require(in.varint() == 0, "no block entities");
                check(in, lit);
            }
        };
        const auto updates = [&](bool lit) {
            std::set<DimensionId> expected{DimensionId::the_nether, DimensionId::the_end};
            for (const auto& packet : view.light_updates(*engine)) {
                Reader in(packet.bytes);
                require(packet.key.pos == target && expected.erase(packet.key.dimension) &&
                        in.varint() == (bundle.protocol == 769 ? 0x2b : 0x2a) && in.varint() == 33 && in.varint() == 33,
                        "one update per dimension at the observed column");
                check(in, lit);
            }
            require(expected.empty() && view.light_updates(*engine).empty(), "each change is seen once");
        };
        step({ticket(1, center, 0), ticket(2, center, 0)});
        capture(false);
        step();
        require(view.light_updates(*engine).empty(), "dark first sample equals the transmitted fallback");
        const auto glow = registry_block("glowstone");
        step({place(lamp, glow), place(lamp, glow)});
        step();
        capture(true);
        updates(true);
        step({place(lamp, blocks::air()), place(lamp, blocks::air())});
        step();
        updates(false);
        capture(false);
    }
}

CIRCUIT_TEST("upper block light uses the existing boundary bit and can be explicitly cleared") {
    for (const auto shape : {WorldShape{-64, 384}, WorldShape{0, 256}}) {
        const bool sky = shape.min_y < 0;
        const std::array index{shape.sections()};
        const auto bit = std::int64_t{1} << (index[0] + 1);
        server::ColumnLight sample(shape.sections(), server::uncomputed_light(sky));
        for (bool lit : {true, false}) {
            if (lit) {
                sample.push_back(server::uncomputed_light(sky));
                sample.back().block[0] = 0xbc;
            } else sample.pop_back();
            protocol::Writer out;
            server::write_light(out, &sample, shape, index, sky);
            Reader in(out.bytes());
            if (sky) check_masks(in, bit, lit ? bit : 0, 0, lit ? 0 : bit);
            else require(in.varint() == 0 && in.varint() == 1 && in.i64() == (lit ? bit : 0) &&
                         in.varint() == 0 && in.varint() == 1 && in.i64() == (lit ? 0 : bit),
                         "only the block boundary is present without a sky");
            full_sky(in, sky ? 1 : 0);
            require(in.varint() == (lit ? 1 : 0), "one array when lit and none on clear");
            if (lit)
                require(std::ranges::equal(in.prefixed_bytes(2048).value(), std::as_bytes(std::span{sample.back().block})),
                        "the upper array is not discarded");
            require(!in.remaining(), "no extra light payload");
        }
    }
}

CIRCUIT_TEST("a lamp at the build limit lights and clears the diagonal upper section across joins") {
    constexpr ChunkPos center{32, 32}, target{33, 33};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = {3, 5};
        auto engine = restore_engine(bundle, 17, state);
        view::ChunkView view(bundle);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> bodies = {}) {
            engine->advance(admit(std::move(bodies), [](auto i) { return level_order[i % level_order.size()]; }));
        };
        const auto edit = [&](BlockState block) {
            std::vector<CommandBody> actions(level_order.size(), place({527, 208, 527}, block));
            for (auto dim : level_order)
                actions.push_back(place({527, dim == DimensionId::overworld ? 319 : 255, 527}, block));
            step(std::move(actions));
            step();
        };
        const auto check = [&](Reader& in, DimensionId dim, bool lit, bool full, bool sparse = false) {
            const bool sky = dim == DimensionId::overworld || rules == player_rules;
            const bool upper = rules == portal_rules;
            const auto count = dim == DimensionId::overworld ? 24 : 16;
            const auto row = dim == DimensionId::overworld ? 17 : 13;
            const auto all = (1LL << (count + 2)) - 1;
            const auto changed = (3LL << row) | ((upper ? 3LL : 1LL) << count);
            const auto selected = full ? all : changed;
            const auto active = lit ? changed : 0;
            const auto mask = [&](bool present, std::int64_t expected) {
                require(in.varint() == (present ? 1 : 0) && (!present || in.i64() == expected), "exact light mask");
            };
            if (sparse) {
                const auto support = lit ? (7LL << row) | (7LL << (count - 1)) : 0;
                mask(sky && lit, support);
                mask(lit, active);
                mask(false, 0);
                mask(lit, support ^ active);
                full_sky(in, sky && lit ? 6 : 0);
            } else {
                mask(sky, selected & ~1LL);
                mask(true, active);
                mask(sky, selected & 1);
                mask(true, selected ^ active);
                full_sky(in, sky ? (full ? count + 1 : (upper ? 4 : 3)) : 0);
            }
            require(in.varint() == (lit ? (upper ? 4 : 3) : 0), "the high boundary has its own block array");
            if (lit) {
                const auto low = in.prefixed_bytes(2048).value();
                const auto above = in.prefixed_bytes(2048).value();
                const auto top = in.prefixed_bytes(2048).value();
                require(low.size() == 2048 && above.size() == 2048 && top.size() == 2048 &&
                        low[1920] == std::byte{0xbc} && above[0] == std::byte{0xcd} && top[1920] == std::byte{0xcd},
                        "the ordinary emitter and the topmost visible cell retain their light");
                if (upper) {
                    const auto extra = in.prefixed_bytes(2048).value();
                    require(extra.size() == 2048 && extra[0] == std::byte{0xbc}, "diagonal above the top emitter");
                }
            }
            require(!in.remaining(), "the light packet is complete");
        };
        const auto capture = [&](bool lit, bool sampled) {
            for (auto dim : level_order) {
                const auto packet = view.chunk(*engine, {dim, target}, net::RegistryLayout::standard).value();
                Reader in(packet.bytes);
                header(in, bundle, target);
                in.prefixed_bytes(65536).value();
                require(in.varint() == 0, "no block entities");
                check(in, dim, lit, true, sampled && rules == portal_rules);
                if (rules != portal_rules) continue;

                // The recorded camera still sends the complete layer range.
                MemoryNetwork network;
                MemoryOutbox out(network);
                auto peer = network.connect(bundle.protocol);
                network.admit({peer, {protocol::Uuid{1, 9}.text(), "Alice", false, {}}, "en_us", 2, 127, 1});
                view::ChunkWatchers old(bundle, 100, nullptr, view::ChunkProjection::first_generation);
                require(old.join(peer, {dim, target}, 0), "historical observer");
                const auto batch = old.publish(*engine, out);
                out.flush();
                require(batch.delivered.size() == 1, "historical camera receives one column");
                int columns = 0;
                for (const auto& frame : network.delivered(peer->id()).frames) {
                    protocol::FrameDecoder decoder;
                    decoder.set_compression(network.threshold());
                    decoder.feed(frame).value();
                    const auto bytes = decoder.next().value().value();
                    if (protocol::open_packet(bytes)->id != (bundle.protocol == 769 ? 0x28 : 0x27)) continue;
                    Reader previous(bytes);
                    header(previous, bundle, target);
                    previous.prefixed_bytes(65536).value();
                    require(previous.varint() == 0, "no historical block entities");
                    check(previous, dim, lit, true);
                    ++columns;
                }
                require(columns == 1, "exactly one full historical packet");
            }
        };
        const auto updates = [&](bool lit) {
            std::set<DimensionId> pending(level_order.begin(), level_order.end());
            for (const auto& packet : view.light_updates(*engine)) {
                Reader in(packet.bytes);
                require(packet.key.pos == target && pending.erase(packet.key.dimension) &&
                        in.varint() == (bundle.protocol == 769 ? 0x2b : 0x2a) && in.varint() == 33 && in.varint() == 33,
                        "one corner update in the correct dimension");
                check(in, packet.key.dimension, lit, false);
            }
            require(pending.empty() && view.light_updates(*engine).empty(), "no duplicate or missing boundary update");
        };
        step({ticket(1, center, 0), ticket(2, center, 0), ticket(3, center, 0)});
        capture(false, false);
        edit(registry_block("glowstone"));
        capture(true, true);
        updates(true);
        edit(blocks::air());
        updates(false);
        capture(false, true);
    }
}
