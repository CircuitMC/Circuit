// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/hut_pack.hpp"
#include "../support/jigsaw_socket.hpp"
#include "../support/scenario.hpp"
#include "../support/structure_fixture.hpp"
#include "../../src/server/generation_guard.hpp"
#include "../../src/server/structure_program.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/runtime/strict.hpp>
#include <array>
#include <set>
#include <stdexcept>

// Where a data pack asks for more than generation gives, or a saved world does
// not fit the packs, the world goes on without that part: the same without it
// in every order of visits, after a restart and in both engines.
namespace circuit::test {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
constexpr auto dim = DimensionId::overworld;
constexpr ChunkPos pivot{2, 1}, west{1, 1};
constexpr auto releases = std::array{"java-1.21.4", "java-1.21.8"};
std::optional<ColumnStructures> empty(ChunkPos) { return std::nullopt; }

Tag triple(int x, int y, int z) {
    auto list = Tag::list(TagType::int_);
    for (const int n : {x, y, z}) list.push(Tag::int_(n));
    return list;
}

// A flat plate of connectors that look for `target` in `pool`.
Tag plate(const VersionBundle& bundle, int width, std::string_view pool, std::string_view target) {
    auto root = Tag::compound();
    root.set("DataVersion", Tag::int_(bundle.data_version));
    root.set("size", triple(width, 1, width));
    root.set("entities", Tag::list(TagType::compound));
    auto palette = Tag::list(TagType::compound);
    auto state = Tag::compound();
    state.set("Name", Tag::string("minecraft:jigsaw"));
    state.set("Properties", Tag::compound()).set("orientation", Tag::string("east_up"));
    palette.push(std::move(state));
    auto blocks = Tag::list(TagType::compound);
    for (int x = 0; x < width; ++x) for (int z = 0; z < width; ++z) {
        auto cell = Tag::compound();
        cell.set("pos", triple(x, 0, z));
        cell.set("state", Tag::int_(0));
        auto data = Tag::compound();
        data.set("id", Tag::string("minecraft:jigsaw"));
        data.set("joint", Tag::string("aligned"));
        data.set("name", Tag::string("lab:here"));
        data.set("target", Tag::string(std::string(target)));
        data.set("pool", Tag::string(std::string(pool)));
        data.set("selection_priority", Tag::int_(0));
        data.set("placement_priority", Tag::int_(0));
        data.set("final_state", Tag::string("minecraft:stone"));
        cell.set("nbt", std::move(data));
        blocks.push(std::move(cell));
    }
    root.set("palette", std::move(palette));
    root.set("blocks", std::move(blocks));
    return root;
}

std::string element(std::string_view location, int weight) {
    return R"({"weight":)" + std::to_string(weight) + R"(,"element":{"element_type":"minecraft:single_pool_element","location":")" +
        std::string(location) + R"(","processors":[],"projection":"rigid"}})";
}
std::string pool(std::string_view elements) { return R"({"fallback":"minecraft:empty","elements":[)" + std::string(elements) + "]}"; }

// The surface frame tries thousands of candidates that never match. The
// buried beam stays as it was.
void exhausting(DensityPack& pack, const VersionBundle& bundle) {
    jigsaw::write(pack, bundle);
    std::string many;
    for (int i = 0; i < 27; ++i) many += (i ? "," : "") + element("lab:crowd", 150);
    pack.files["data/lab/worldgen/template_pool/crowd.json"] = pool(many);
    pack.files["data/lab/worldgen/template_pool/busy.json"] = pool(element("lab:busy", 1));
    pack.replace(jigsaw::frame, R"("start_pool":"lab:frame")", R"("start_pool":"lab:busy")");
    pack.save();
    jigsaw::save(pack, "data/lab/structure/busy.nbt", plate(bundle, 1, "lab:crowd", "lab:nowhere"));
    jigsaw::save(pack, "data/lab/structure/crowd.nbt", plate(bundle, 8, "minecraft:empty", "minecraft:empty"));
}

auto program(const VersionBundle& bundle, const DensityPack& pack) {
    return server::flat_structure_program(bundle, jigsaw::seed, jigsaw::load(bundle, pack), jigsaw::plain, 64, jigsaw::sets).value();
}

struct Pair {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    std::unique_ptr<runtime::Engine> strict, reference;
    Admissions admit;
    std::uint32_t tickets{};

    Pair(const VersionBundle& b, runtime::EngineOptions o) : bundle(b), options(std::move(o)) {
        WorldDump initial;
        initial.next_entity_id = 1;
        initial.entity_namespace = entity::Uuid{81, 53};
        open(initial);
    }
    void open(const WorldDump& state) {
        strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &state);
        reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &state);
    }
    void visit(ChunkPos pos) {
        const auto batch = admit({AddTicket{++tickets, pos, 0, TicketType::unknown, 33}});
        strict->advance(batch);
        reference->advance(batch);
        require(strict->dump() == reference->dump() && strict->persistence() == reference->persistence() &&
                strict->trace() == reference->trace(), "both engines leave out the same");
    }
};

runtime::EngineOptions flat(const VersionBundle& bundle, const DensityPack& pack) {
    runtime::EngineOptions options;
    options.flat_layers = jigsaw::layers;
    options.structure_programs[0] = program(bundle, pack);
    return options;
}

CIRCUIT_TEST("a structure that cannot be assembled within its allowance is absent and the others stand") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack plain, pack;
        jigsaw::write(plain, bundle);
        exhausting(pack, bundle);
        const auto pass = program(bundle, pack);
        const auto birth = pass->column(pivot, empty);
        require(birth.has_value(), birth ? "" : birth.error());
        require(!birth->index.start("lab:frame") && birth->index.start("lab:beam"), "only the busy one is left out");
        const auto names = pass->predict(pivot);
        require(names && *names == std::vector<std::string>{"lab:beam"}, "a search does not find it either");
        const std::array order{pivot, west, ChunkPos{2, 2}, ChunkPos{1, 2}};
        Pair one(bundle, flat(bundle, pack)), other(bundle, flat(bundle, pack));
        for (const auto pos : order) one.visit(pos);
        for (int i = 3; i >= 0; --i) {
            other.visit(order[static_cast<std::size_t>(i)]);
            other.open(other.strict->dump());
        }
        require(one.strict->dump().overworld().blocks == other.strict->dump().overworld().blocks,
                "any order of visits and any restart");
    }
}

CIRCUIT_TEST("a saved neighbour whose structure the packs no longer make does not stop its columns") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        jigsaw::write(pack, bundle);
        Pair s(bundle, flat(bundle, pack));
        s.visit(pivot);
        auto state = s.strict->dump();
        auto& columns = state.level(dim).chunks;
        const auto owner = std::ranges::find(columns, pivot, [](const auto& c) { return c.pos; });
        require(owner != columns.end(), "the saved column");
        protocol::Reader raw(owner->structures.bytes());
        auto root = protocol::nbt::read_network(raw).value();
        auto starts = *root.find("starts");
        auto changed = *starts.find("lab:frame");
        auto pieces = Tag::list(TagType::compound);
        auto child = changed.find("Children")->items().front();
        child.set("rotation", Tag::string("NONE"));
        pieces.push(std::move(child));
        changed.set("Children", std::move(pieces));
        starts.set("lab:frame", std::move(changed));
        root.set("starts", std::move(starts));
        owner->structures = ColumnStructures::read(bundle, dim, pivot, structure_fixture::bytes(root)).value();
        s.open(state);
        require(s.strict->dump() == state, "the changed world opens");
        s.visit(west);
        s.visit({2, 2});
        const auto after = s.strict->dump();
        require(after.overworld().chunks.size() == 3 && state_at(after, {29, 64, 16}).is_air(), "nothing of the other layout is invented");
        s.open(after);
        s.visit({1, 2});
    }
}

CIRCUIT_TEST("an unfinished column with foreign data finishes without the structures it cannot continue") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        jigsaw::linked(pack, bundle);
        Pair s(bundle, flat(bundle, pack));
        s.visit(west);
        auto state = s.strict->dump();
        auto& pending = state.level(dim).pending_structures;
        require(pending.contains(pivot), "a pending origin");
        protocol::Reader reader(pending.at(pivot).bytes());
        auto root = protocol::nbt::read_network(reader).value();
        root.set("foreign", Tag::byte(1));
        pending.insert_or_assign(pivot, PendingStructureColumn::read(bundle, dim, pivot, structure_fixture::bytes(root)).value());
        s.open(state);
        s.visit(pivot);
        const auto after = s.strict->dump();
        require(!after.overworld().pending_structures.contains(pivot) && after.overworld().chunks.size() == 2, "the column is complete");
        s.open(after);
        s.visit({2, 2});
    }
}

CIRCUIT_TEST("a failed continuation never replaces unfinished work with a plain column") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        jigsaw::linked(pack, bundle);
        const auto pass = program(bundle, pack);
        const auto origin = pass->initial(pivot).value();
        for (const auto field : {"block_ticks", "fluid_ticks", "block_entities", "entities"}) {
            protocol::Reader reader(origin.bytes());
            auto root = protocol::nbt::read_network(reader).value();
            root.set(field, Tag::list(TagType::compound)).push(Tag::compound());
            const auto stage = PendingStructureColumn::read(bundle, dim, pivot, structure_fixture::bytes(root)).value();
            const auto existing = [&](ChunkPos at) -> std::optional<ColumnStructures> {
                if (at == pivot) return stage.structures();
                return {};
            };
            bool refused = false;
            try {
                (void)pass->settle(bundle, dim, pivot, &stage, existing,
                    [&](ChunkPos at) { return at == pivot ? &stage : nullptr; }, [](const auto&) { return true; });
            } catch (const std::runtime_error&) { refused = true; }
            require(refused, field);
        }
    }
}

CIRCUIT_TEST("a swamp hut on ground at the build limit stands below it") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        hut_sample::populate(pack, bundle);
        pack.files[pack.shape] = R"({"type":"minecraft:constant","argument":1})";
        pack.save();
        const auto field = Terrain::cache_columns(ship_sample::make(pack, bundle).value());
        const auto birth = field->structures()->column({-2, 2}, ship_sample::empty);
        require(birth.has_value(), birth ? "" : birth.error());
        const auto* start = birth->index.start("lab:frame");
        require(start && start->pieces.front().box.low.y == 313 && start->pieces.front().box.high.y == 319, "as high as it fits");
        (void)field->column({-2, 2});
    }
}

CIRCUIT_TEST("a feature beyond its work limit is undone and the features beside it stay") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        const auto feature = [&](const std::string& name, const std::string& block, const std::string& placement) {
            pack.files["data/lab/worldgen/configured_feature/" + name + ".json"] =
                R"({"type":"minecraft:simple_block","config":{"to_place":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:)" +
                block + R"("}}}})";
            pack.files["data/lab/worldgen/placed_feature/" + name + ".json"] = R"({"feature":"lab:)" + name + R"(","placement":[)" + placement + "]}";
        };
        const auto at = [](int x, int z) {
            return R"({"type":"minecraft:fixed_placement","positions":[[)" + std::to_string(x) + ",0," + std::to_string(z) + "]]}";
        };
        feature("first", "glass", at(3, 3));
        feature("endless", "gold_block", at(5, 5) + R"(,{"type":"minecraft:count","count":256},{"type":"minecraft:count","count":256},)"
                                                    R"({"type":"minecraft:count","count":256})");
        feature("last", "obsidian", at(7, 7));
        pack.replace(DensityPack::plains, "[[],[],[],[],[],[],[],[],[],[],[]]",
                     R"([[],[],[],[],[],[],[],[],["lab:first"],["lab:endless"],["lab:last"]])");
        pack.save();
        const auto make = [&] {
            const auto files = data::DataPacks::load(bundle, {{}, {pack.root}}, {}).value();
            return server::read_spatial_preset(bundle, files, "lab:hollow", 41, true).value();
        };
        const auto one = make(), other = make();
        const auto block = [&](const Terrain::Cells& cells, int x, int z) {
            return one->palette()[cells.at(static_cast<std::size_t>(64 * 256 + z * 16 + x))];
        };
        const auto cells = one->column({0, 0});
        require(block(cells, 3, 3) == blocks::glass() && block(cells, 7, 7) == blocks::obsidian(), "the features before and after it");
        require(block(cells, 5, 5) == blocks::stone(), "and nothing of the endless one");
        for (const ChunkPos pos : {ChunkPos{1, 1}, ChunkPos{-1, 0}, ChunkPos{0, 0}}) (void)other->column(pos);
        require(other->column({0, 0}) == cells, "in every order");
    }
}

CIRCUIT_TEST("a column without room for more origins keeps its own structures and leaves the neighbours alone") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        jigsaw::linked(pack, bundle);
        const auto pass = program(bundle, pack);
        const auto none = [](ChunkPos) -> const PendingStructureColumn* { return nullptr; };
        const auto full = pass->settle(bundle, dim, west, nullptr, empty, none, [](const auto&) { return true; });
        require(full.origins.contains(pivot) && !full.writes.empty(), "a start across the border");
        const auto kept = pass->settle(bundle, dim, west, nullptr, empty, none, [](const auto& birth) { return birth.origins.empty(); });
        require(kept.origins.empty() && kept.adjustments.empty() && kept.writes == full.writes, "the same blocks without new origins");
        int asked = 0;
        const auto plain = pass->settle(bundle, dim, west, nullptr, empty, none, [&](const auto& birth) {
            ++asked;
            return birth.writes.empty();
        });
        require(plain.writes.empty() && plain.origins.empty() && asked > 1, "at worst an empty column");
        bool stopped = false;
        try {
            (void)pass->settle(bundle, dim, west, nullptr, empty, none, [](const auto&) { return false; });
        } catch (const std::runtime_error&) {
            stopped = true;
        }
        require(stopped, "a store that takes nothing is an error of the server");
    }
}

CIRCUIT_TEST("a structure pass that cannot finish a column leaves the terrain below it") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    DensityPack pack;
    pack.save();
    const auto files = data::DataPacks::load(bundle, {{}, {pack.root}}, {}).value();
    const auto ground = server::read_spatial_preset(bundle, files, "lab:hollow", 41, true).value();
    const auto palette = ground->palette();
    const auto air = static_cast<std::size_t>(std::ranges::find(palette, blocks::air()) - palette.begin());
    require(air < palette.size(), "air is in the palette");
    const auto field = server::guarded_features(bundle, ground, {palette.begin(), palette.end()},
        [&](ChunkPos pos) {
            if (pos == ChunkPos{1, 0}) throw std::invalid_argument("no such column");
            auto cells = ground->column(pos);
            std::ranges::fill(cells, static_cast<Terrain::Cells::value_type>(air));
            return cells;
        },
        [](ChunkPos pos, Terrain::FluidUpdates& out) {
            if (pos == ChunkPos{2, 0}) throw std::invalid_argument("no fluids either");
            out.clear();
        });
    require(field->column({1, 0}) == ground->column({1, 0}) && field->column({0, 0}) != ground->column({0, 0}), "only that column");
    Terrain::FluidUpdates fluids;
    (void)field->column({2, 0}, &fluids);
    require(fluids.empty(), "a failing list is empty");
}
} // namespace
} // namespace circuit::test
