// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <algorithm>
#include <array>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>
#include <zlib.h>

namespace {
using namespace circuit;
using contracts::BlockPos;
using contracts::BundleRegistry;
using contracts::DimensionId;
using gameplay::BlockState;
using gameplay::ChunkLevel;
using protocol::nbt::TagType;
using test::require;
namespace anvil = server::anvil;
namespace fs = std::filesystem;
namespace registry = gameplay::registry;

struct TemporaryDirectory {
    fs::path path;
    TemporaryDirectory() {
        auto name = (fs::temp_directory_path() / "circuit-height-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create heightmap test directory");
        path = name;
    }
    ~TemporaryDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};

// Read the actual region record. Anvil import derives its state from blocks
// and does not expose or validate saved heightmaps.
protocol::nbt::Tag read_maps(const fs::path& file, int slot) {
    std::ifstream in(file, std::ios::binary);
    const auto number = [&](int bytes) {
        std::uint32_t value = 0;
        while (bytes--) {
            const int c = in.get();
            require(c >= 0, "read region record header");
            value = (value << 8) | static_cast<unsigned>(c);
        }
        return value;
    };
    in.seekg(slot * 4);
    const auto offset = number(3);
    require(offset >= 2 && number(1) != 0, "allocated terrain column");
    in.seekg(static_cast<std::streamoff>(offset) * 4096);
    const auto size = number(4);
    require(size > 1 && size < 65536 && number(1) == 2, "small zlib record");
    std::vector<Bytef> data(size - 1);
    in.read(reinterpret_cast<char*>(data.data()), size - 1);
    require(in.good(), "read complete compressed column");
    std::vector<std::byte> raw(1024 * 1024);
    uLongf length = raw.size();
    require(::uncompress(reinterpret_cast<Bytef*>(raw.data()), &length, data.data(), data.size()) == Z_OK, "inflate column");
    raw.resize(length);
    protocol::Reader reader(raw);
    std::string name;
    const auto root = protocol::nbt::read_named(reader, name, {.reject_duplicate_keys = true});
    require(root && name.empty() && !reader.remaining(), "single complete root");
    const auto* maps = root->find("Heightmaps");
    require(maps && maps->type() == TagType::compound && maps->keys().size() == 4, "four heightmaps");
    return *maps;
}

struct Cell {
    unsigned x, z;
    std::array<unsigned, 4> heights;
};

void expect_maps(const fs::path& region, int slot, std::initializer_list<Cell> cells) {
    constexpr std::array names{"WORLD_SURFACE", "OCEAN_FLOOR", "MOTION_BLOCKING", "MOTION_BLOCKING_NO_LEAVES"};
    const auto maps = read_maps(region, slot);
    for (std::size_t j = 0; j < names.size(); ++j) {
        const auto* tag = maps.find(names[j]);
        require(tag && tag->type() == TagType::long_array, "named heightmap long array");
        // Seven 9-bit heights per word with X varying fastest. This also
        // checks every empty position and the padding in the final word.
        std::vector<std::int64_t> words(37);
        for (const auto& cell : cells) {
            const auto i = cell.z * 16 + cell.x;
            words[i / 7] |= static_cast<std::int64_t>(cell.heights[j]) << ((i % 7) * 9);
        }
        require(tag->array() == words, names[j]);
    }
}

CIRCUIT_TEST("Anvil heightmaps preserve sparse active and unloaded columns in negative regions") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        gameplay::WorldDump state;
        state.time = 217;
        auto& level = state.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {-33, 31}, .level = ChunkLevel::unloaded});
        level.chunks.push_back({.pos = {0, 0}, .level = ChunkLevel::entity_ticking});
        level.chunks.push_back({.pos = {1, 0}, .level = ChunkLevel::border});
        const auto put = [&](BlockPos p, std::string_view name, std::vector<registry::Property> props = {}) {
            const auto block = registry::find_block(bundle.schema.content_release, name);
            require(block.has_value(), "known block");
            const auto s = registry::state_of(*block, props);
            require(s.has_value(), "known state");
            const auto state = gameplay::physics::modeled_state_of(*s).value_or(BlockState::registered(*s));
            require(BlockState::decode(state.raw()).has_value(), "valid terrain state");
            level.blocks.emplace_back(p, state.raw());
        };
        put({-528, 319, 496}, "void_air");
        put({6, 319, 0}, "stone");
        put({-513, 318, 511}, "cave_air");
        put({-528, -64, 496}, "glass");
        put({7, -64, 0}, "lava");
        put({-513, 317, 511}, "torch");
        put({-513, 316, 511}, "stone");
        put({2, 40, 8}, "red_carpet");
        put({2, 39, 8}, "oak_leaves", {{"waterlogged", "true"}});
        put({2, 38, 8}, "water");
        put({2, 37, 8}, "bedrock");
        put({3, 20, 7}, "water");
        put({3, 17, 7}, "glass");
        put({4, 19, 1}, "oak_leaves");
        const auto target = dir.path / "terrain";
        const auto saved = anvil::export_world(state, bundle, target);
        require(saved && saved->chunks == 3, "save active, unloaded and empty columns");
        const auto check = [](const fs::path& path) {
            expect_maps(path / "region/r.-2.0.mca", 1023, {{0, 0, {1, 1, 1, 1}}, {15, 15, {382, 381, 381, 381}}});
            expect_maps(path / "region/r.0.0.mca", 0, {
                {6, 0, {384, 384, 384, 384}}, {7, 0, {1, 0, 1, 1}}, {2, 8, {105, 104, 104, 103}},
                {3, 7, {85, 82, 85, 85}}, {4, 1, {84, 84, 84, 0}}});
            expect_maps(path / "region/r.0.0.mca", 1, {});
        };
        check(target);
        const auto restored = anvil::import_world(target, bundle);
        require(restored && restored->report.chunks == 3 && restored->state.tickets.empty(), "import without tickets");
        const auto& back = restored->state.overworld();
        require(back.blocks.size() == level.blocks.size() && back.chunks.size() == 3, "retain sparse terrain");
        require(std::ranges::all_of(back.chunks, [&](const auto& column) {
            return column.level == ChunkLevel::unloaded && column.saved_at == state.time;
        }), "all columns wait at the import clock");
        const auto second = dir.path / "restored";
        require(anvil::export_world(restored->state, bundle, second).has_value(), "save imported terrain");
        check(second);
    }
}

CIRCUIT_TEST("Anvil rejects ambiguous or unowned block positions before publication") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        TemporaryDirectory dir;
        const auto target = dir.path / "absent";
        const auto reject = [&](const gameplay::WorldDump& state, std::string_view reason) {
            const auto result = anvil::export_world(state, bundle, target);
            require(!result && result.error().contains(reason), "export identifies the bad block or dimension");
            require(!fs::exists(target) && !fs::exists(dir.path / "absent.partial"), "no partial export");
        };
        gameplay::WorldDump state;
        auto& level = state.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}, .level = ChunkLevel::unloaded});
        level.blocks.emplace_back(BlockPos{0, 0, 0}, gameplay::blocks::stone().raw());
        level.blocks.push_back(level.blocks.front());
        reject(state, "duplicate");
        level.blocks.back().second = gameplay::blocks::air().raw();
        reject(state, "duplicate");
        level.blocks.back().first = {-1, 0, 0};
        reject(state, "outside the exported chunks");
        for (auto y : {-65, 320}) {
            level.blocks.back().first = {0, y, 0};
            reject(state, "overworld height");
        }
        level.blocks.pop_back();
        for (auto dimension : {DimensionId::the_nether, DimensionId::the_end}) {
            auto foreign = state;
            foreign.level(dimension).chunks.push_back({.pos = {0, 0}});
            reject(foreign, "overworld only");
        }
    }
}
} // namespace
