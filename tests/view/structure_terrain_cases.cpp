// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/jigsaw_socket.hpp"
#include "../support/scenario.hpp"
#include "../support/structure_fixture.hpp"
#include "../../src/server/structure_program.hpp"
#include "../../src/server/world_codec.hpp"
#include <algorithm>
#include <array>

namespace circuit::test {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
constexpr auto primary = DimensionId::overworld;
constexpr ChunkPos carved{-10,-10}, illuminated{8,1};
const FlatLayers layers{{"minecraft:bedrock",1},{"minecraft:stone",115},{"minecraft:dirt",11},
                        {"minecraft:grass_block",1}};

// Observed in both releases with the three authored sockets. These
// coordinates are independent of the program under test.
const std::map<BlockPos, std::string> markers{
    {{142,24,16},"gold_block"},{{138,25,16},"gold_block"},{{128,63,16},"lime_concrete"},
    {{130,63,16},"gold_block"},{{130,63,17},"redstone_block"},{{131,63,17},"iron_block"},
    {{134,63,18},"diamond_block"},{{135,63,18},"iron_block"},{{134,64,16},"gold_block"},
    {{128,64,19},"lapis_block"},{{136,67,18},"gold_block"}
};

enum class Damage { none, ground, property, marker, heights, palette };

Tag layer_data(int y, bool decorated, Damage damage) {
    auto keys = Tag::list(TagType::compound);
    std::map<std::string, std::uint32_t> slots;
    std::array<std::uint32_t, 4096> values{};
    for (unsigned i = 0; i < values.size(); ++i) {
        const BlockPos p{128 + static_cast<int>(i & 15), y * 16 + static_cast<int>(i >> 8),
                         16 + static_cast<int>((i >> 4) & 15)};
        std::string name = p.y == -64 ? "bedrock" : p.y < 52 ? "stone" :
                           p.y < 63 ? "dirt" : p.y == 63 ? "grass_block" : "air";
        if (decorated && markers.contains(p)) name = markers.at(p);
        if (damage == Damage::ground && i == 0 && y == -3) name = "dirt";
        if (damage == Damage::marker && p == BlockPos{136,67,18}) name = "glass";
        const auto [it, added] = slots.try_emplace(name, static_cast<std::uint32_t>(slots.size()));
        if (added) {
            auto item = Tag::compound();
            item.set("Name", Tag::string("minecraft:" + name));
            if (name == "grass_block" && damage != Damage::property)
                item.set("Properties", Tag::compound()).set("snowy", Tag::string("false"));
            keys.push(std::move(item));
        }
        values[i] = it->second;
    }
    auto result = Tag::compound();
    result.set("palette", std::move(keys));
    if (damage == Damage::palette && y == -4) values[73] = 15;
    if (slots.size() > 1) result.set("data", Tag::long_array(server::pack_entries(values, 4)));
    return result;
}

auto stage(const VersionBundle& bundle, const StructureProgram& pass, ChunkPos at, Damage damage) {
    const auto source = pass.initial(at).value();
    const auto complete = pass.column(at, [](ChunkPos) -> std::optional<ColumnStructures> { return {}; }).value();
    protocol::Reader recorded(source.bytes()), index(complete.index.bytes());
    auto root = protocol::nbt::read_network(recorded).value();
    const bool placed = at == illuminated;
    root.set("structures", protocol::nbt::read_network(index).value());
    root.set("LastUpdate", Tag::long_(bundle.protocol == 769 ? 13 : 16));
    root.set("Status", Tag::string(placed ? "minecraft:initialize_light" : "minecraft:carvers"));
    auto sections = Tag::list(TagType::compound);
    for (auto section : root.find("sections")->items()) {
        section.set("block_states", layer_data(static_cast<int>(section.find("Y")->integer()), placed, damage));
        sections.push(std::move(section));
    }
    root.set("sections", std::move(sections));
    if (placed || damage == Damage::heights) {
        auto& maps = root.set("Heightmaps", Tag::compound());
        std::array<std::uint32_t, 256> heights{};
        heights.fill(128);
        heights[6] = heights[48] = 129;
        heights[40] = 132;
        for (const auto name : {"MOTION_BLOCKING", "OCEAN_FLOOR", "WORLD_SURFACE", "MOTION_BLOCKING_NO_LEAVES"}) {
            if (damage == Damage::heights && std::string_view(name) == "MOTION_BLOCKING_NO_LEAVES") heights[40] = 131;
            maps.set(name, Tag::long_array(server::pack_entries(heights, 9)));
        }
    }
    return PendingStructureColumn::read(bundle, primary, at, structure_fixture::bytes(root)).value();
}

CIRCUIT_TEST("flat structure continuation verifies the exact carver and lighting boundaries before activation") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        jigsaw::linked(pack, bundle);
        const auto data = jigsaw::load(bundle, pack);
        const auto select = [&](int top, const FlatLayers& rows) {
            return server::flat_structure_program(bundle, jigsaw::seed, data, jigsaw::plain, top, jigsaw::sets, rows);
        };
        const auto pass = select(64, layers).value();
        require(!select(65, layers), "the expected terrain must agree with the first open block");
        for (const auto target : {carved, illuminated}) {
            const auto good = stage(bundle, *pass, target, Damage::none);
            const auto resume = [&](auto source, const auto& saved) {
                return source->resume(target, saved, [&](ChunkPos key) -> std::optional<ColumnStructures> {
                    if (target == key) return saved.structures();
                    return {};
                });
            };
            const auto result = resume(pass, good).value();
            require(result.index == good.structures(), "retain the saved starts and references");
            if (target == illuminated) {
                require(result.writes.size() == markers.size() && result.origins.contains({9,1}),
                        "pieces of the neighbouring arm are already present");
            } else require(!result.writes.empty(), "the structure pass still needs to run after carving");
            require(!resume(select(64, {}).value(), good) && !resume(select(64, jigsaw::layers).value(), good),
                    "a matching height alone cannot authorize replacing terrain");
            for (auto change : {Damage::ground, Damage::property, Damage::palette, Damage::heights})
                require(!resume(pass, stage(bundle, *pass, target, change)), "foreign or damaged stage");
            if (target == illuminated)
                require(!resume(pass, stage(bundle, *pass, target, Damage::marker)), "a replaced top block has equal height");
        }
    }
}
} // namespace
} // namespace circuit::test
