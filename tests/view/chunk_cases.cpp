// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/chunks.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <array>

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
