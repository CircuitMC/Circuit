// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/jigsaw_socket.hpp"
#include "../support/scenario.hpp"
#include "../support/structure_fixture.hpp"
#include "../../src/server/structure_program.hpp"
#include "../../src/server/structure_query.hpp"
#include "../../app/config.hpp"
#include "../../app/world.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/runtime/structures.hpp>

namespace circuit::test {
namespace {
constexpr auto dim = DimensionId::overworld;
constexpr ChunkPos pivot{2, 1}, west{1, 1};
std::optional<ColumnStructures> empty(ChunkPos) { return std::nullopt; }
auto program(const VersionBundle& bundle, const DensityPack& pack) {
    return server::flat_structure_program(bundle, jigsaw::seed, jigsaw::load(bundle, pack),
                                          jigsaw::plain, 64, jigsaw::sets);
}

CIRCUIT_TEST("external rigid jigsaws clip rotated cells to their column and validate resumed pieces") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        jigsaw::write(pack, bundle);
        const auto pass = program(bundle, pack).value();
        require(pass->matches(bundle, jigsaw::seed, dim) && !pass->matches(bundle, 1, dim) &&
                !pass->matches(bundle, jigsaw::seed, DimensionId::the_end), "generation identity");
        const auto first = pass->column(pivot, empty).value();
        const auto second = pass->column(west, empty).value();
        const auto* frame = first.index.start("lab:frame");
        const auto* beam = first.index.start("lab:beam");
        require(frame && beam && frame->pieces.size() == 1 && beam->pieces.size() == 1 &&
                frame->pieces.front().box == StructureBox{{29, 63, 16}, {32, 64, 18}} &&
                beam->pieces.front().box == StructureBox{{29, 24, 16}, {32, 25, 18}},
                "both observed ground anchors and the same clockwise quarter turn");
        require(first.writes.contains({32, 63, 16}) && first.writes.contains({32, 63, 18}) &&
                !first.writes.contains({29, 64, 16}) && second.writes.contains({29, 64, 16}) &&
                second.writes.contains({29, 25, 16}), "one piece can straddle the west border");
        const auto resume = [&](const ColumnStructures& source) {
            return pass->column(west, [&](ChunkPos p) -> std::optional<ColumnStructures> {
                if (p == pivot) return source;
                return {};
            });
        };
        const auto restored = resume(first.index).value();
        require(restored.index == second.index && restored.writes == second.writes, "saved start equals fresh one");
        require(!resume({}).value().writes.contains({29, 64, 16}), "respect explicit absence in an old column");
        protocol::Reader raw(first.index.bytes());
        auto root = protocol::nbt::read_network(raw).value();
        auto& starts = root.set("starts", *root.find("starts"));
        auto changed = *starts.find("lab:frame");
        auto pieces = protocol::nbt::Tag::list(protocol::nbt::TagType::compound);
        auto child = changed.find("Children")->items().front();
        child.set("rotation", protocol::nbt::Tag::string("NONE"));
        pieces.push(std::move(child));
        changed.set("Children", std::move(pieces));
        starts.set("lab:frame", std::move(changed));
        const auto incompatible = ColumnStructures::read(bundle, dim, pivot, structure_fixture::bytes(root)).value();
        require(!resume(incompatible), "do not invent geometry for a different saved layout");
        pack.replace(jigsaw::pool_name, R"("processors":[])", R"("processors":[{}])");
        pack.save();
        require(!program(bundle, pack), "reject an active but unsupported processor before generation");
        pack.replace(jigsaw::pool_name, R"("processors":[{}])", R"("processors":[])");
        pack.replace(jigsaw::frame, R"("size":1)", R"("size":0)");
        pack.save();
        const auto zero = program(bundle, pack).value()->column(pivot, empty).value();
        require(!zero.index.start("lab:frame") && zero.index.start("lab:beam"), "depth zero leaves no start");
    }
}

CIRCUIT_TEST("rigid jigsaw joins preserve weighted draws, signed junctions and clipped adjacent markers") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        jigsaw::linked(pack, bundle);
        const auto active = jigsaw::load(bundle, pack);
        const auto& raw = active.resources("structure")->at("lab:sample");
        require(!server::prepare_template(bundle, raw), "a literal command cannot erase socket data");
        const auto pass = program(bundle, pack).value();
        const auto outside = pass->column(west, empty).value();
        const auto center = pass->column(pivot, empty).value();
        const auto adjacent = pass->column(west, [&](ChunkPos pos) -> std::optional<ColumnStructures> {
            if (pos == pivot) return center.index;
            return {};
        }).value();
        require(adjacent.writes == outside.writes && adjacent.index == outside.index &&
                outside.writes.at({31,63,18}) == blocks::redstone_block() &&
                outside.writes.contains({31,63,19}) && outside.writes.contains({30,63,22}) &&
                outside.writes.contains({30,63,23}) && outside.writes.contains({30,67,24}) &&
                outside.writes.contains({30,28,24}) && center.writes.contains({32,64,22}),
                "load order preserves final states and both ground levels");
        const auto check = [&](ChunkPos source, std::string_view second, std::string_view third) {
            const auto start = pass->column(source, empty).value();
            protocol::Reader reader(start.index.bytes());
            const auto data = protocol::nbt::read_network(reader).value();
            const auto& parts = data.find("starts")->find("lab:frame")->find("Children")->items();
            require(parts.size() == 3 && parts[1].find("pool_element")->find("location")->text() == second &&
                    parts[2].find("pool_element")->find("location")->text() == third, "weighted connector sequence");
            const auto& joins = parts[1].find("junctions")->items();
            require(joins.size() == 2 && joins[0].find("source_ground_y")->integer() == 64 &&
                    joins[0].find("delta_y")->integer() == 1 && joins[1].find("delta_y")->integer() == 1 &&
                    parts[0].find("junctions")->items().front().find("delta_y")->integer() == -1 &&
                    parts[1].find("ground_level_delta")->integer() == 2, "opposite signed deltas share one anchor");
        };
        check(pivot, "lab:tail_alt", "lab:cap_alt");
        check({-2,-2}, "lab:tail", "lab:cap_alt");
        check({2,-2}, "lab:tail_alt", "lab:cap");
        check({-4,1}, "lab:tail", "lab:cap_alt");
        require(pass->column({-3,-2}, empty).value().writes.contains({-34,67,-24}), "negative clipped coordinates");
        pack.replace(jigsaw::frame, R"("size":2)", R"("size":1)");
        pack.save();
        const auto shorter = program(bundle, pack).value();
        const auto root = shorter->column(pivot, empty).value();
        require(root.index.start("lab:frame")->pieces.size() == 2 &&
                !shorter->column(west, [&](ChunkPos pos) -> std::optional<ColumnStructures> {
                    if (pos == pivot) return center.index;
                    return {};
                }), "a saved third piece cannot be erased by a shallower pool");
        pack.replace(jigsaw::frame, R"("max_distance_from_center":32)", R"("max_distance_from_center":1)");
        pack.save();
        require(program(bundle, pack).value()->column(pivot, empty).value().index.start("lab:frame")->pieces.size() == 1,
                "the full child box must fit the configured volume");
        jigsaw::linked(pack, bundle, "lab:wrong");
        require(program(bundle, pack).value()->column(pivot, empty).value().index.start("lab:frame")->pieces.size() == 1,
                "a mismatched name leaves only the root");
        jigsaw::linked(pack, bundle, "lab:mate", "unknown");
        require(!program(bundle, pack), "an unsupported joint fails before the first chunk");
    }
}

CIRCUIT_TEST("resuming a pending origin validates the untouched terrain and retains lookup counts") {
    using protocol::nbt::Tag;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        jigsaw::linked(pack, bundle);
        const auto pass = program(bundle, pack).value();
        const auto boundary = pass->column(west, empty).value();
        const auto& source = boundary.origins.at(pivot);
        require(source.status() == "minecraft:structure_starts" && source.structures().starts().size() == 2 &&
                source.structures().references().empty(), "a referenced origin stores all sibling starts");
        const auto full = pass->column(pivot, empty).value();
        const auto resume = [&](const PendingStructureColumn& stage) {
            return pass->resume(pivot, stage, [&](ChunkPos pos) -> std::optional<ColumnStructures> {
                if (pos == west) return boundary.index;
                if (pos == pivot) return stage.structures();
                return {};
            });
        };
        const auto restored = resume(source).value();
        require(restored.index == full.index && restored.writes == full.writes,
                "an untouched stage finishes like a new origin");
        protocol::Reader input(source.bytes());
        auto root = protocol::nbt::read_network(input).value();
        const auto column = [&](const Tag& t) {
            return PendingStructureColumn::read(bundle, dim, pivot, structure_fixture::bytes(t)).value();
        };
        auto index = *root.find("structures");
        auto starts = *index.find("starts");
        auto frame = *starts.find("lab:frame");
        frame.set("references", Tag::int_(7));
        starts.set("lab:frame", std::move(frame));
        index.set("starts", std::move(starts));
        root.set("structures", std::move(index));
        require(resume(column(root)).value().index.start("lab:frame")->references == 7,
                "lookup accounting is not a change to the authored geometry");
        auto changed = root;
        changed.set("InhabitedTime", Tag::long_(1));
        require(!resume(column(changed)), "a previously inhabited stage needs more state");
        changed = root;
        changed.set("unknown", Tag::int_(1));
        require(!resume(column(changed)), "do not discard unknown fields");
        changed = root;
        changed.set("block_ticks", Tag::list(protocol::nbt::TagType::compound)).push(Tag::compound());
        require(!resume(column(changed)), "staged work is not a blank column");
        changed = root;
        changed.set("Status", Tag::string("minecraft:biomes"));
        require(!resume(column(changed)), "a later stage must already have its references");
        protocol::Reader complete(full.index.bytes());
        changed.set("structures", protocol::nbt::read_network(complete).value());
        require(resume(column(changed)).value().index == full.index, "all valid references survive");
        auto changed_starts = root;
        changed_starts.set("structures", *changed.find("structures"));
        require(!resume(column(changed_starts)), "a starts-only source cannot contain references");
        auto invalid = boundary;
        invalid.origins.emplace(west, source);
        require(!invalid.accepts(bundle, dim, west) &&
                !boundary.pending_size(west, boundary.origins, source.bytes().size()) &&
                !boundary.pending_size(west, {}, PendingStructureColumn::max_total),
                "owner and storage budgets are checked before a column can be published");
    }
}

CIRCUIT_TEST("an unloaded neighbouring start resolves a location and continues after reconstruction without a ticket") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        jigsaw::linked(pack, bundle);
        runtime::EngineOptions options;
        options.flat_layers = jigsaw::layers;
        options.structure_programs[0] = program(bundle, pack).value();
        WorldDump initial;
        initial.next_entity_id = 1;
        initial.entity_namespace = entity::Uuid{81, 53};
        auto strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &initial);
        auto reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &initial);
        Admissions admit;
        const auto visit = [&](std::uint32_t id, ChunkPos pos) {
            const auto batch = admit({AddTicket{id, pos, 0, TicketType::unknown, 33}});
            strict->advance(batch);
            reference->advance(batch);
            require(strict->dump() == reference->dump() && strict->persistence() == reference->persistence() &&
                    strict->trace() == reference->trace(), "matching column lifecycle, projection and trace");
        };
        visit(1, west);
        const auto saved = strict->dump();
        require(saved.overworld().chunks.size() == 1 && saved.overworld().chunks.front().pos == west &&
                saved.overworld().pending_structures.contains(pivot),
                "no activation or ticket expansion for a start across the western edge");
        auto bare = saved;
        bare.level(dim).pending_structures.clear();
        const auto dirty = runtime::persistence_between(bare, saved);
        require(dirty.levels == std::vector<DimensionId>{dim} && dirty.columns.empty(),
                "an isolated stage change dirties the level header");
        strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &saved);
        reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &saved);
        for (const auto* engine : {strict.get(), reference.get()}) {
            const auto found = runtime::structures_at(*engine, dim, {30,67,24});
            require(found && found->present == std::vector<std::string>{"lab:frame"} &&
                    found->unresolved.empty() && engine->dump() == saved, "read-only origin across reload");
        }
        visit(2, pivot);
        require(!strict->dump().overworld().pending_structures.contains(pivot) &&
                !strict->structure_origins(dim).at(pivot).references().empty() &&
                !state_at(strict->dump(), {32,64,22}).is_air(), "the updated index and final piece are visible");
    }
}

CIRCUIT_TEST("prospective structure lookup uses the first spread ring and has no world side effects") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        jigsaw::write(pack, bundle);
        const auto files = jigsaw::load(bundle, pack);
        WorldDump state;
        state.entity_namespace = entity::Uuid{17, 26};
        state.next_entity_id = 1;
        runtime::EngineOptions options;
        options.flat_layers = jigsaw::layers;
        options.structure_programs[0] = program(bundle, pack).value();
        const std::array online{server::CommandPlayer{{1, 1}, "Alice", {}, 1}};
        const std::map<std::string, std::int32_t> rules;
        for (const auto& factory : {runtime::strict_engine_factory(), oracle::oracle_engine_factory()}) {
            const auto engine = factory(bundle, jigsaw::seed, options, &state);
            const auto snapshot = engine->dump();
            server::CommandSource source{{}, bundle, {}, rules, *engine, 0, 1, false,
                                         dim, nullptr, {true, "Alice", online}};
            source.packs = &files;
            server::StructureSearch search;
            const auto locate = [&](std::string key, BlockPos from, BlockPos expected, int distance) {
                const auto hit = search.run(source, dim, from, key).value();
                require(hit.answer && hit.answer->coordinates == expected && hit.answer->distance == distance,
                        "expected authored structure destination and horizontal range");
            };
            locate("#lab:frames", {3, 64, 7}, {34, 0, 19}, 33);
            locate("lab:beam", {-1728, 64, -1232}, {-1709, 0, -1261}, 34);
            locate("lab:frame", {1448, 64, 3096}, {1426, 0, 3107}, 24);
            require(!search.run(source, DimensionId::the_nether, {}, "lab:beam")->answer &&
                    engine->dump() == snapshot && engine->structure_origins(dim).empty(), "lookup has no tickets or writes");
        }
    }
}

CIRCUIT_TEST("a borrowed fill checks every staged start before committing and never leaves a ticket") {
    constexpr BlockPos first{15,72,16}, last{48,72,16};
    for (const auto version : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        jigsaw::linked(pack, bundle);
        runtime::EngineOptions options;
        options.flat_layers = jigsaw::layers;
        const auto pass = program(bundle, pack).value();
        options.structure_programs[0] = pass;
        for (int mode : {0,1,2}) {
            WorldDump initial;
            initial.next_entity_id = 1;
            initial.entity_namespace = entity::Uuid{88, 99};
            if (mode) {
                auto owner = pass->initial(pivot).value();
                if (mode == 2) {
                    protocol::Reader reader(owner.bytes());
                    auto root = protocol::nbt::read_network(reader).value();
                    root.set("foreign", protocol::nbt::Tag::byte(1));
                    owner = PendingStructureColumn::read(bundle, dim, pivot, structure_fixture::bytes(root)).value();
                }
                initial.level(dim).pending_structures.emplace(pivot, std::move(owner));
            }
            auto strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &initial);
            auto reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &initial);
            Admissions admit;
            const auto endpoints = admit({AddTicket{1, chunk_of(first), 0, TicketType::unknown, 33},
                                          AddTicket{2, chunk_of(last), 0, TicketType::unknown, 33}});
            strict->advance(endpoints);
            reference->advance(endpoints);
            const auto before = strict->dump();
            require(before.overworld().chunks.size() == 2 &&
                    before.overworld().pending_structures.contains(pivot) == bool(mode), "two loaded endpoints");
            const StoredPlacement paint{last, first, blocks::glass().raw(), true, {}, {}, true};
            const auto input = admit({paint});
            const auto receipt = strict->apply_command_prefix(input);
            require(receipt == reference->apply_command_prefix(input) && receipt.placements.size() == 1,
                    "the real admission result is shared by strict and the reference implementation");
            // The rest of the tick closes the prefix. Nothing else is due.
            strict->advance(input);
            reference->advance(input);
            const auto result = receipt.placements.front().result;
            const auto state = strict->dump();
            require(state == reference->dump() && strict->persistence() == reference->persistence() &&
                    strict->trace() == reference->trace() && state.tickets == before.tickets, "same temporary release");
            if (mode == 2) {
                require(result.status == PlacementStatus::unavailable && !result.changed &&
                        state.overworld().chunks == before.overworld().chunks &&
                        state.overworld().pending_structures == before.overworld().pending_structures &&
                        state.overworld().blocks == before.overworld().blocks, "last-stage failure leaves no partial visit");
                continue;
            }
            require(result.status == PlacementStatus::placed && result.changed == 34 &&
                    state.overworld().chunks.size() == 4 && !state.overworld().pending_structures.contains(pivot),
                    "a newly referenced or pre-existing start advances once");
            require(!strict->block(dim, {30,67,24}) && !strict->block(dim, {32,63,16}) &&
                    !state_at(state, {30,67,24}).is_air() && !state_at(state, {32,64,22}).is_air(),
                    "both parts of the crossing survive after temporary visibility ends");
            for (int x = first.x; x <= last.x; ++x)
                require(state_at(state, {x,72,16}) == blocks::glass(), "no gap through the middle columns");
        }
    }
}

CIRCUIT_TEST("fresh structure writes survive a changed cell, unloading and reconstruction in both engines") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack;
        jigsaw::write(pack, bundle);
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = entity::Uuid{33, 51};
        runtime::EngineOptions options;
        options.flat_layers = jigsaw::layers;
        options.structure_programs[0] = program(bundle, pack).value();
        auto strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &state);
        auto reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &state);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> commands) {
            const auto actions = admit(std::move(commands));
            strict->advance(actions);
            reference->advance(actions);
            require(strict->dump() == reference->dump() && strict->trace() == reference->trace() &&
                    strict->persistence() == reference->persistence(), "equal structure state and changes");
        };
        step({ticket(1, west, 0), ticket(2, pivot, 0)});
        constexpr BlockPos cell{29, 64, 16};
        auto location = runtime::structures_at(*strict, dim, cell);
        require(location && location->present == std::vector<std::string>{"lab:frame"} &&
                !state_at(strict->dump(), cell).is_air(), "piece and reference resolve");
        step({place(cell, blocks::glass())});
        step({RemoveTicket{1}, RemoveTicket{2}});
        const auto saved = strict->dump();
        strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &saved);
        reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &saved);
        step({ticket(3, west, 0), ticket(4, pivot, 0)});
        require(state_at(strict->dump(), cell) == blocks::glass() &&
                strict->structure_origins(dim).contains(pivot), "never populate saved columns twice");
    }
}

CIRCUIT_TEST("a flat structure world with omitted columns reopens from its original pack") {
    for (const std::string version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        DensityPack pack, home;
        jigsaw::write(pack, bundle);
        pack.save();
        const auto config = [&](bool settings) {
            auto text = std::string("entity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\nplayer-rules=v15\nseed=") +
                std::to_string(static_cast<std::int64_t>(jigsaw::seed)) + "\nomit-pristine-columns=true\ndata-pack=" +
                pack.root.string() + "\n";
            if (settings)
                text += R"(level-type=minecraft:flat
generate-structures=true
generator-settings={"biome":"minecraft:plains","lakes":false,"features":false,"layers":[{"block":"minecraft:stone","height":128}],"structure_overrides":["lab:frame","lab:beam"]}
)";
            auto c = app::parse_config(text);
            c.version = version;
            c.world = home.root / "world";
            return c;
        };
        WorldDump state;
        {
            app::World world(config(true), app::World::Open::play);
            world.commands().admit(ticket(1, pivot, 0)).value();
            world.advance();
            state = world.engine().dump();
            require(std::ranges::any_of(state.overworld().chunks, [](const auto& chunk) { return bool(chunk.structures); }),
                    "a column with a structure is loaded");
            world.save(1100, app::World::SavePoint::shutdown);
        }
        std::size_t columns{};
        for (const auto& entry : std::filesystem::recursive_directory_iterator(home.root / "world"))
            columns += entry.path().filename().string().starts_with("col-");
        require(!columns, "the original pack rebuilds every column");
        for (bool settings : {true, false}) {
            app::World world(config(settings), app::World::Open::existing);
            require(world.engine().dump() == state, "the same world with and without its settings");
        }
        auto other = config(false);
        other.packs.packs.clear();
        bool refused{};
        try { app::World world(other, app::World::Open::existing); }
        catch (const std::exception&) { refused = true; }
        require(refused, "a missing pack is not replaced by plain layers");
    }
}

CIRCUIT_TEST("structure set settings explicitly opt in to the v15 flat generator") {
    const std::string profile = "entity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\nplayer-rules=v15\n";
    const std::string flat = "data-pack=lab\nlevel-type=minecraft:flat\ngenerator-settings="
        R"({"biome":"minecraft:plains","lakes":false,"features":false,"layers":[{"block":"minecraft:stone","height":128}],)"
        R"("structure_overrides":)";
    const auto config = [&](std::string name) {
        return app::parse_config(profile + flat + name + "}\ngenerate-structures=true\n");
    };
    require(config(R"("lab:frame")").scalar_structure_set &&
            config(R"(["lab:frame","lab:beam"])").structure_sets == jigsaw::sets &&
            config(R"("lab:frame")").bundle().rules->id == portal_rules, "a single holder or an explicit ordered set");
    for (auto value : {R"(["lab:frame","lab:frame"])", R"([])", R"("bad id")", "1", "false", R"({"k":1})"}) {
        bool rejected = false;
        try { (void)config(value).bundle(); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, value);
    }
}
} // namespace
} // namespace circuit::test
