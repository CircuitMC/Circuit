// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/settlement_pack.hpp"
#include "../support/resident_template.hpp"
#include "../oracle/oracle_engine.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include "../../src/server/anvil_density.hpp"
#include "../../src/server/settlement_blocks.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/block_registry.hpp>

namespace circuit::test {
namespace {
using namespace settlement_sample;

std::uint32_t raw(const Terrain::Handle& source, BlockPos p, const Terrain::Cells& cells) {
    const auto i = (p.y - source->shape().min_y) * 256 + (p.z & 15) * 16 + (p.x & 15);
    return physics::registry_state_of(source->palette()[cells.at(i)]).value();
}

std::string_view name(const Terrain::Handle& source, BlockPos p) {
    return registry::game_name(registry::block_of(raw(source,p,source->column(chunk_of(p)))).value());
}

CIRCUIT_TEST("a 16 by 16 authored settlement uses world position draws before writing the two intersected columns") {
    for (const auto* release : {"java-1.21.4","java-1.21.8"}) {
        const auto& version = **BundleRegistry::select_for_replay(release,portal_rules);
        DensityPack pack;
        eroded(pack,version);
        const auto source = terrain(pack,version).value();
        int seen{};
        for (const auto pos : {ChunkPos{0,-1},ChunkPos{0,0}}) {
            const auto cells = source->column(pos);
            for (int x=0; x<16; ++x) for (int z=-15; z<=0; ++z) {
                const BlockPos p{x,40,z};
                if (chunk_of(p) != pos) continue;
                const auto key = registry::game_name(registry::block_of(raw(source,p,cells)).value());
                require(key=="stone" || key=="obsidian","a missing cell keeps its substrate");
                seen += key=="obsidian";
            }
        }
        require(seen==181,"two release observations of 181 survivors and 75 holes");
    }
}

CIRCUIT_TEST("a list overlays a rotated village, drives a feature and keeps an unfinished street start reversible") {
    for (const auto* release : {"java-1.21.4","java-1.21.8"}) {
        const auto& version = **BundleRegistry::select_for_replay(release,portal_rules);
        DensityPack pack;
        district(pack,version);
        const auto first = terrain(pack,version).value();
        const auto program = first->structures();
        const ChunkPos edge{0,-1};
        const auto later = program->column(edge,ship_sample::empty).value();
        const auto& pending = later.origins.at(ChunkPos{});
        const auto* start = pending.structures().start("lab:frame");
        require(start && start->pieces.size()==3 && later.writes.empty(),"all pieces recorded before origin load");
        const auto street = first->column(edge);
        const auto center = first->column({});
        require(name(first,{0,47,0})=="diamond_block" && name(first,{0,47,-1})=="gold_block",
                "prior list member feeds the location predicate and legacy air leaves gold intact");
        require(name(first,{2,51,-2})=="lapis_block" && name(first,{3,48,-11})=="mossy_stone_bricks",
                "the vertical feature socket and road use distinct heights");
        const auto second = terrain(pack,version).value();
        require(center==second->column({}) && street==second->column(edge),"opposite requests preserve both columns");
        const auto finished = second->structures()->resume({},pending,[&](ChunkPos pos)->std::optional<ColumnStructures> {
            if (pos==ChunkPos{}) return pending.structures();
            if (pos==edge) return later.index;
            return {};
        }).value();
        require(finished.index==program->column({},ship_sample::empty).value().index,
                "the preserved list, road, feature, connectors and origin match a fresh start");
    }
}

CIRCUIT_TEST("a column keeps its pieces when an earlier neighbour asks for too much work") {
    const auto& version = **BundleRegistry::select_for_replay("java-1.21.8",portal_rules);
    DensityPack pack;
    district(pack,version);
    const auto packs = jigsaw::load(version,pack);
    const auto ground = server::read_spatial_preset(version,packs,"lab:hollow",3523,true).value();
    const std::vector<std::string> palette{"minecraft:plains"};
    const auto registry = server::compile_structure_registry(packs,3523,DimensionId::overworld,palette,
        [](int,int,int) { return std::string_view("minecraft:plains"); },{},{.seed = {},.fixed_biome = true}).value();
    const auto catalog = server::jigsaw::resolve(version,packs,registry,palette,std::nullopt,ground->shape());
    const server::jigsaw::Piece flower{&catalog.pools.at("lab:garden")->entries.front(),server::TemplateRotation::none,
                                       {8,120,8},{{8,120,8},{8,120,8}},{}};
    for (const bool costly : {false,true}) {
        const auto layer = server::jigsaw::settlements(version,packs,{ground->biomes(),{},{},true,true},3523,catalog,ground,
            [=](ChunkPos pos) {
                if (costly && pos == ChunkPos{-1,0}) throw std::invalid_argument("excessive settlement work");
                server::jigsaw::SettlementSlices result;
                if (pos == ChunkPos{}) result.push_back({0,{},0,flower,{}});
                return result;
            });
        require(name(layer,{8,120,8}) == "lapis_block","the neighbour fails alone");
    }
}

CIRCUIT_TEST("a rotated settlement populates two columns exactly once across a checkpoint") {
    for (const auto* release : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        DensityPack pack;
        base(pack, 54);
        pack.save();
        Pattern part;
        for (const int x : {0, 8}) part.add({x,0,5},"obsidian",{});
        auto root = Tag::compound();
        root.set("size", coordinates(16,2,16));
        root.set("DataVersion", Tag::int_(bundle.data_version));
        root.set("palette", part.states);
        root.set("blocks", part.cells);
        auto& population = root.set("entities", Tag::list(TagType::compound));
        population.push(resident_sample::entry(false, false, 0, 5));
        population.push(resident_sample::entry(true, false, 8, 5));
        jigsaw::save(pack,"data/lab/structure/sample.nbt",root);
        const auto field = terrain(pack,bundle).value();
        constexpr ChunkPos north{0,-1};
        const auto south_body = field->initial_entities({},0);
        const auto north_body = field->initial_entities(north,0);
        const auto reverse = terrain(pack,bundle).value();
        require(north_body == reverse->initial_entities(north,0) &&
                south_body == reverse->initial_entities({},0) && north_body.size() == 1 && south_body.size() == 1 &&
                north_body.front().kind == EntityKind::zombie_villager && south_body.front().kind == EntityKind::villager,
                "resident positions and random state depend only on the template and its placement");
        runtime::EngineOptions options;
        options.terrain = Terrain::cache_columns(field);
        options.structure_programs[0] = options.terrain->structures();
        WorldDump initial;
        initial.next_entity_id = 1;
        initial.entity_namespace = entity::Uuid{340,341};
        constexpr std::uint64_t seed = 3523;
        auto strict = runtime::strict_engine_factory()(bundle,seed,options,&initial);
        auto reference = oracle::oracle_engine_factory()(bundle,seed,options,&initial);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> commands) {
            const auto batch = admit(std::move(commands));
            strict->advance(batch);
            reference->advance(batch);
            require(strict->dump() == reference->dump() && strict->persistence() == reference->persistence() &&
                    strict->trace() == reference->trace(), "resident delivery agrees across the two engines");
        };
        step({AddTicket{1, {}, 0, TicketType::unknown, 33}});
        const auto first = strict->dump().overworld().entities;
        require(first.size() == 1 && first.front().kind == EntityKind::villager, "first resident");
        step({RemoveTicket{1}});
        const storage::Checkpoint point{release, std::string(portal_rules), seed, strict->dump(), {}};
        const auto copy = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        require(copy.state == point.state, "the stored occupant keeps its identity and trade history");
        strict = runtime::strict_engine_factory()(bundle,seed,options,&copy.state);
        reference = oracle::oracle_engine_factory()(bundle,seed,options,&copy.state);
        step({AddTicket{2, north, 0, TicketType::unknown, 33}});
        step({AddTicket{3, {}, 0, TicketType::unknown, 33}});
        const auto actors = strict->dump().overworld().entities;
        require(actors.size() == 2 && first.front().uuid == actors.front().uuid &&
                actors.front().uuid != actors.back().uuid && actors.back().kind == EntityKind::zombie_villager,
                "only the new column allocates another identity");
    }
}
CIRCUIT_TEST("a settlement places walking animals, mounts and stands") {
    // The kinds in the common animal pens, the desert camel and the armorer's
    // house of the built-in villages.
    struct Kind { std::string_view name; EntityKind kind; };
    for (const auto* release : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        for (const auto& [name, kind] : {Kind{"cow", EntityKind::cow}, Kind{"pig", EntityKind::pig},
                 Kind{"sheep", EntityKind::sheep}, Kind{"horse", EntityKind::horse}, Kind{"camel", EntityKind::camel},
                 Kind{"cat", EntityKind::cat}, Kind{"armor_stand", EntityKind::armor_stand}}) {
            DensityPack pack;
            base(pack, 54);
            pack.save();
            Pattern part;
            part.add({0,0,0},"obsidian",{});
            auto root = Tag::compound();
            root.set("size", coordinates(16,2,16));
            root.set("DataVersion", Tag::int_(bundle.data_version));
            root.set("palette", part.states);
            root.set("blocks", part.cells);
            auto actor = Tag::compound();
            actor.set("id", Tag::string("minecraft:" + std::string(name)));
            root.set("entities", Tag::list(TagType::compound)).push(resident_sample::entry(std::move(actor), 5, 5));
            jigsaw::save(pack,"data/lab/structure/sample.nbt",root);
            const auto field = terrain(pack,bundle);
            require(field.has_value(), field ? "" : std::string(name) + ": " + field.error());
            runtime::EngineOptions options;
            options.terrain = Terrain::cache_columns(*field);
            options.structure_programs[0] = options.terrain->structures();
            WorldDump initial;
            initial.next_entity_id = 1;
            initial.entity_namespace = entity::Uuid{340,341};
            auto strict = runtime::strict_engine_factory()(bundle,3523,options,&initial);
            auto reference = oracle::oracle_engine_factory()(bundle,3523,options,&initial);
            Admissions admit;
            const auto run = [&](std::vector<CommandBody> commands) {
                const auto batch = admit(std::move(commands));
                strict->advance(batch);
                reference->advance(batch);
                require(strict->trace() == reference->trace(), std::string(name) + " acts alike in both engines");
            };
            run({AddTicket{1, {}, 0, TicketType::unknown, 31}, AddTicket{2, {0,-1}, 0, TicketType::unknown, 31}});
            const auto found = strict->dump().overworld().entities;
            require(found.size() == 1 && found.front().kind == kind, std::string(name) + " is placed once");
            require(strict->dump() == reference->dump(), std::string(name) + " is born alike in both engines");
            for (int tick = 0; tick < 4; ++tick) run({});
            require(strict->dump() == reference->dump() && strict->dump().overworld().entities.size() == 1,
                    std::string(name) + " stays");
        }
    }
}
CIRCUIT_TEST("a settlement places residents who stand one block beside their template") {
    // Baby villagers and three cats of the built-in villages do. In frozen
    // official villages of both releases (seed 5, 48 by 48 columns) all 15 whose
    // marker lies in a column of their piece appeared, at their own position. The
    // one whose marker lies in a column beyond the piece did not.
    for (const auto* release : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        // The building covers x 0 to 7 and z -7 to 0 after its turn.
        struct Trial { int x, z; bool loads; std::optional<Vec3> feet; };
        for (const auto& trial : {Trial{-1, 5, true, Vec3{5.5, 54., 1.5}}, Trial{8, 5, true, Vec3{5.5, 54., -7.5}},
                                  Trial{5, -1, true, {}}, Trial{-2, 5, false, {}}, Trial{9, 5, false, {}}}) {
            DensityPack pack;
            base(pack, 54);
            pack.save();
            Pattern part;
            part.add({0,0,0},"obsidian",{});
            auto root = Tag::compound();
            root.set("size", coordinates(8,2,8));
            root.set("DataVersion", Tag::int_(bundle.data_version));
            root.set("palette", part.states);
            root.set("blocks", part.cells);
            root.set("entities", Tag::list(TagType::compound)).push(resident_sample::entry(false, false, trial.x, trial.z));
            jigsaw::save(pack,"data/lab/structure/sample.nbt",root);
            const auto field = terrain(pack,bundle);
            require(field.has_value() == trial.loads, "only the next cell belongs to a template");
            if (!field) continue;
            std::vector<Entity> found;
            for (int x = -2; x <= 2; ++x)
                for (int z = -2; z <= 2; ++z)
                    for (auto& actor : (*field)->initial_entities({x,z},0)) found.push_back(std::move(actor));
            require(found.size() == (trial.feet ? 1u : 0u) && (found.empty() || found.front().position == *trial.feet),
                    "the column of the marker decides, whether or not the template covers it");
        }
    }
}
CIRCUIT_TEST("a spatial archive follows a named pool feature absent from biome lists") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& version = **BundleRegistry::select_for_replay(release, portal_rules);
        DensityPack pack, output;
        district(pack, version);
        const auto select = [&] {
            return server::anvil::WorldgenSource::select(version, {{}, {pack.root}},
                jigsaw::load(version, pack), "lab:hollow");
        };
        auto source = select().value();
        source.write_pack(output.root).value();
        const auto root = output.root / "datapacks" / pack.root.filename();
        require(std::filesystem::exists(root / placed) && std::filesystem::exists(root / configured) &&
                source.check_pack(version, output.root).has_value(), "keep both levels of the pool decoration");
        std::filesystem::remove(root / configured);
        require(!source.check_pack(version, output.root), "a partial exported decoration is not reusable");
        pack.replace(placed, "lab:blossom", "lab:missing");
        pack.save();
        require(!select(), "check the configured feature before accepting the archive");
    }
}

CIRCUIT_TEST("mixed settlement pools reject unresolved feature references, bad processors and unsupported actors") {
    for (const auto* release : {"java-1.21.4","java-1.21.8"}) for (int edit = 0; edit < 4; ++edit) {
        const auto& version = **BundleRegistry::select_for_replay(release,portal_rules);
        DensityPack pack;
        district(pack,version);
        if (edit==0) pack.replace(placed,"lab:blossom","lab:absent");
        if (edit==1) pack.replace(rules,"minecraft:rule","lab:unknown");
        if (edit==2) pack.replace(road,"terrain_matching","floating");
        if (edit==3) {
            auto root = Tag::compound();
            root.set("size",coordinates(1,1,1));
            root.set("DataVersion",Tag::int_(version.data_version));
            root.set("palette",Tag::list(TagType::compound));
            root.set("blocks",Tag::list(TagType::compound));
            auto& actor = root.set("entities",Tag::list(TagType::compound)).push(Tag::compound());
            actor.set("blockPos",coordinates(0,0,0));
            auto& pos = actor.set("pos",Tag::list(TagType::double_));
            for (double x : {.5,0.,.5}) pos.push(Tag::double_(x));
            actor.set("nbt",Tag::compound()).set("id",Tag::string("lab:missing"));
            jigsaw::save(pack,"data/lab/structure/cover.nbt",root);
        }
        pack.save();
        require(!terrain(pack,version),"the preset is rejected before exposing a partial settlement");
    }
}

} // namespace
} // namespace circuit::test
