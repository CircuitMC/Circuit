// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
using circuit::gameplay::BiomeField;
using circuit::gameplay::ColumnBiomes;

CIRCUIT_TEST("imported biome cells have a canonical bounded palette and one exact dimension") {
    constexpr auto dim = DimensionId::overworld;
    BiomeField::Cells cells(1536, 0);
    std::vector<std::string> names{"minecraft:desert", "minecraft:forest"};
    require(!ColumnBiomes::create(dim, names, cells), "no unused entry");
    cells[1] = 1;
    const auto saved = ColumnBiomes::create(dim, names, cells).value();
    require(saved && !saved.accepts(DimensionId::the_end) && saved.cells().size() == 1536 &&
            saved == ColumnBiomes::create(dim, names, cells).value(), "owned values compare by content");
    std::swap(names[0], names[1]);
    require(!ColumnBiomes::create(dim, names, cells), "sorted palette");
    names[1] = names[0];
    require(!ColumnBiomes::create(dim, names, cells), "no duplicate keys");
    names[1] = "minecraft:plains";
    cells.pop_back();
    require(!ColumnBiomes::create(dim, names, cells), "a section cannot be truncated");
    cells.push_back(2);
    require(!ColumnBiomes::create(dim, names, cells), "no out-of-range palette index");
    require(!ColumnBiomes::create(dim, {"minecraft:plains"}, cells) &&
            !ColumnBiomes::create(dim, {"minecraft:"}, {}) &&
            !ColumnBiomes::create(dim, {"minecraft:BAD"}, {}), "singletons have a key and no packed data");
}

CIRCUIT_TEST("saved biome columns survive loading, suspension, reactivation and immutable publication") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (auto dim : circuit::contracts::level_order) {
        const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
        const ChunkKey key{dim, {-1, 2}};
        BiomeField::Cells cells(b.shape(dim).sections() * 64, 0);
        cells.front() = cells.back() = 1;
        const auto saved = ColumnBiomes::create(dim, {"minecraft:badlands", "minecraft:forest"}, cells).value();
        WorldDump start;
        start.entity_namespace = circuit::entity::Uuid{179, 81};
        start.next_entity_id = 1;
        start.level(dim).chunks.push_back({key.pos, 3, ChunkLevel::unloaded, 34, 34, 0, 0, saved});
        const auto identity = digest(start);
        auto copy = start;
        copy.level(dim).chunks.front().biomes = {};
        require(identity != digest(copy), "stored biomes participate in the state digest");
        auto strict = circuit::runtime::strict_engine_factory()(b, 42, {}, &start);
        auto oracle = circuit::oracle::oracle_engine_factory()(b, 42, {}, &start);
        Admissions admit;
        const auto step = [&](CommandBody cmd) {
            const auto inputs = admit({cmd}, [dim](auto) { return dim; });
            strict->advance(inputs);
            oracle->advance(inputs);
            require(strict->dump() == oracle->dump() && strict->trace() == oracle->trace(), "same lifecycle");
        };
        step(ticket(2, key.pos, 0));
        const auto before = strict->column(key);
        require(before && before->biomes == saved && oracle->column(key)->biomes == saved, "first load");
        step(RemoveTicket{2});
        require(!strict->column(key) && !oracle->column(key) && before->biomes == saved, "immutable after unload");
        step(ticket(3, key.pos, 0));
        require(strict->column(key)->biomes == saved && oracle->column(key)->biomes == saved, "restored");
    }
}
} // namespace
