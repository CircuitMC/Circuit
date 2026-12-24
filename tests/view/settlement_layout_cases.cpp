// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/structure_assembly.hpp"
#include "../../src/server/structure_settlement.hpp"

namespace circuit::test {
namespace {
namespace graph = server::jigsaw;
using Socket = server::TemplateConnector;

Socket port(BlockPos p, unsigned direction, std::string child, unsigned top = 4) {
    return {p, direction, "lab:joint", "lab:joint", std::move(child), 0, 0, top};
}

struct VillageFrame {
    const VersionBundle& bundle;
    graph::Catalog catalog;
    graph::Root root;
    void add(std::string key, BlockPos size, std::vector<Socket> connectors, bool slope) {
        auto pool = std::make_shared<graph::Pool>();
        auto box = graph::SettlementElement::frame(bundle, size, std::move(connectors));
        graph::Entry entry{key, std::move(box), 1};
        entry.follows_surface = slope;
        pool->entries.push_back(std::move(entry));
        pool->total = 1;
        catalog.pools.emplace(std::move(key), std::move(pool));
    }
    explicit VillageFrame(const VersionBundle& version) : bundle(version) {
        add("lab:center", {7,5,7}, {port({6,2,3},0,"lab:road")}, false);
        // Only the low end answers the town centre. A draw could turn a road
        // whose two ends have one name.
        auto exit = port({8,3,1},0,"lab:house");
        exit.name = "lab:exit";
        add("lab:road", {9,4,3}, {port({0,1,1},2,"minecraft:empty"),exit}, true);
        add("lab:house", {5,4,3}, {port({0,2,1},2,"minecraft:empty"),port({2,0,1},4,"lab:roof",0)}, false);
        add("lab:roof", {1,7,1}, {port({0,0,0},5,"minecraft:empty",0)}, false);
        root.pool = catalog.pools.at("lab:center");
        root.depth = 6;
        root.max_distance = 80;
        root.settlement = graph::Settlement{0, graph::Settlement::Relief::thin, true};
    }
    graph::Assembly grow(int height, std::size_t cost = 1u << 16) {
        LevelRandom random(33692);
        return graph::assemble(bundle, catalog, root, {0,0}, random, cost,
            [](int, int) { return 47; }, 33692, [height](int, int) { return height; }).value();
    }
};

CIRCUIT_TEST("a projected path stores local junction planes and keeps room for an internal roof") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        VillageFrame frame(**BundleRegistry::select_for_replay(version, portal_rules));
        for (int height : {48, 57}) {
            const auto village = frame.grow(height);
            require(village.pieces.size() == 4, "all four original fixtures fit");
            const auto& center = village.pieces[0];
            const auto& road = village.pieces[1];
            const auto& house = village.pieces[2];
            const auto& roof = village.pieces[3];
            const auto plane = [&](const auto& join) { return village.ground + join.ground_adjust; };
            require(center.origin.y == 47 && road.origin.y == height - 1 && house.origin.y == height - 2 &&
                    road.ground_level_delta == 1 && house.ground_level_delta == 0,
                    "street height and the local house plane do not move the town centre");
            require(center.junctions.at(0).destination_follows_surface && center.junctions.at(0).delta_y == 1 &&
                    !road.junctions.at(0).destination_follows_surface &&
                    plane(center.junctions[0]) == 48 && plane(road.junctions[0]) == 49 &&
                    plane(road.junctions.at(1)) == height - 2 && plane(house.junctions.at(0)) == height - 2,
                    "both directions retain the socket delta and the destination projection");
            require(house.box.high.y - house.box.low.y == 8 && roof.ground_level_delta == -1 &&
                    plane(roof.junctions.at(0)) == height - 3,
                    "the seven-cell child occupies a separate internal volume");
        }
        frame.root.settlement->expansion = false;
        require(frame.grow(48).pieces.size() == 3, "the roof cannot escape an unexpanded interior");
        bool refused{};
        try { (void)frame.grow(48, 3); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "short budgets reject a partial graph before any tile is written");
    }
}
} // namespace
} // namespace circuit::test
