// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/hut_pack.hpp"
#include "../../src/server/server_data.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/protocol/components.hpp>
#include <set>
#include "../support/scenario.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test {
namespace {
using hut_sample::Mode;
using ship_sample::empty;
using ship_sample::make;
using Category = BiomePopulation::Category;

const StructurePiece& cabin(const ColumnStructures& index) {
    const auto* start = index.start("lab:frame");
    require(start && start->pieces.size() == 1 && start->pieces.front().id == "minecraft:tesh", "one complete hut");
    return start->pieces.front();
}

CIRCUIT_TEST("hut pieces move to the mean surface and select the two population overrides independently") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (int sea : {-64,60}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        hut_sample::populate(pack, bundle, sea == -64 ? Mode::cabin : Mode::supplied, true, sea);
        const auto field = Terrain::cache_columns(make(pack, bundle).value());
        const auto pass = field->structures();
        const int y = sea == -64 ? 48 : 60;
        constexpr std::array<int,4> rows{2,0,-4,-2}, x{2,3,2,5}, z{5,2,3,2};
        for (int o = 0; o < 4; ++o) {
            const ChunkPos key{-2,rows[o]};
            const auto origin = pass->initial(key).value();
            const auto& before = cabin(origin.structures());
            require(before.box.low.y == 64 && before.orientation == o, "initial marker and orientation");
            const auto placed = ship_sample::resume(*pass, key, origin).value();
            const auto& box = cabin(placed.index).box;
            require(box == StructureBox{{-32,y,rows[o]*16},
                {-32+(o&1 ? 8 : 6), y+6, rows[o]*16+(o&1 ? 6 : 8)}}, "saved inclusive footprint");
            const BlockPos feet{box.low.x+x[o],y+2,box.low.z+z[o]};
            for (const auto point : {box.low,box.high,feet}) {
                const auto* monsters = pass->structure_population(placed.index, point, Category::monster);
                const auto* creatures = pass->structure_population(placed.index, point, Category::creature);
                require(monsters && monsters->permits(EntityKind::witch) && !monsters->permits(EntityKind::zombie) &&
                        creatures && creatures->permits(EntityKind::cat) && !creatures->permits(EntityKind::cow) &&
                        pass->black_cat_site(placed.index,point), "only residents inside the piece");
            }
            for (const auto outside : {BlockPos{box.high.x+1,y,feet.z}, BlockPos{feet.x,y-1,feet.z},
                                       BlockPos{feet.x,y+7,feet.z}, BlockPos{feet.x,y,box.low.z-1}}) {
                require(!pass->structure_population(placed.index,outside,Category::monster) &&
                        !pass->black_cat_site(placed.index,outside), "return to biome selection outside");
            }
            require(!pass->structure_population(placed.index,feet,Category::count) &&
                    !pass->structure_population(placed.index,feet,Category::fish) &&
                    !pass->structure_population({},feet,Category::monster), "no override for other pools or absent start");
            const auto actors = field->initial_entities(key,96002);
            const Vec3 anchor{feet.x+.5,static_cast<double>(feet.y),feet.z+.5};
            require(actors.size() == 2 && actors.front().kind == EntityKind::witch &&
                    actors.back().kind == EntityKind::cat && actors.front().position == anchor &&
                    actors.back().position == anchor && actors.front().mob().persistent &&
                    actors.back().mob().persistent && actors.back().mob().cat().profile.variant == CatVariant::all_black,
                    "both residents share the rotated foot cell");
            if (sea > 0) {
                const auto cells = field->column(key);
                const auto i = (y+1-field->shape().min_y)*256 + z[o]*16 + x[o];
                const auto raw = physics::registry_state_of(field->palette()[cells.at(i)]);
                require(raw && registry::game_name(registry::block_of(*raw).value()) == "diamond_block",
                        "operator tile has priority over the built-in cabin");
            }
        }
    }
}

CIRCUIT_TEST("hut population tags are independent of actor presence and invalid operator cells fail closed") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        hut_sample::populate(pack,bundle,Mode::no_creatures,false);
        const auto field = make(pack,bundle).value();
        const auto pass = field->structures();
        const auto index = pass->column({},empty).value().index;
        constexpr BlockPos point{2,50,5};
        require(!pass->structure_population(index,point,Category::creature) &&
                pass->structure_population(index,point,Category::monster) &&
                !pass->black_cat_site(index,point), "only monster pool supplied");
        const auto actors = field->initial_entities({},96002);
        require(actors.size() == 2 && actors.back().mob().cat().profile.variant != CatVariant::all_black,
                "initial actor generation is independent of the creature pool");
        for (auto mode : {Mode::blocked,Mode::no_floor,Mode::other_mob}) {
            DensityPack broken;
            hut_sample::populate(broken,bundle,mode);
            require(!make(broken,bundle), "do not substitute another cabin or another mob");
        }
    }
}

CIRCUIT_TEST("cartographers consume one unreferenced start per map and keep distant terrain unfinished") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        hut_sample::populate(pack, bundle, Mode::cabin, false);
        runtime::EngineOptions options;
        options.terrain = Terrain::cache_columns(make(pack, bundle).value());
        options.structure_programs[0] = options.terrain->structures();
        auto game = std::make_shared<GameData>();
        game->trade_rebalance = true;
        game->map_targets["woodland_explorer"] = {"lab:frame"};
        game->water_on_maps.insert("minecraft:plains");
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        game->explorer_map = [codec](int n, int color, std::string_view label, BlockPos target, std::string_view symbol) {
            return codec->explorer_map(n, color, label, target, symbol, {});
        };
        options.data = game;
        WorldDump initial;
        initial.next_entity_id = 1;
        initial.entity_namespace = entity::Uuid{276, 296};
        auto strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &initial);
        auto reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &initial);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> commands) {
            const auto batch = admit(std::move(commands));
            strict->advance(batch);
            reference->advance(batch);
            require(strict->dump() == reference->dump() && strict->persistence() == reference->persistence() &&
                    strict->trace() == reference->trace(), "survey state and dirty columns agree");
        };
        step({AddTicket{1, {}, 0, TicketType::unknown, 33}});
        SpawnResident seller;
        seller.no_ai = seller.no_gravity = true;
        seller.position = {11.5, 92., 11.5};
        seller.profile.data = {VillagerType::plains, Profession::cartographer, 5};
        step({seller, seller});
        const auto saved = strict->dump();
        require(saved.maps.size() == 2 && saved.last_map_id == 1 && saved.overworld().chunks.size() == 1,
                "two issued charts, no extra full columns");
        for (const auto& m : saved.maps) {
            require(m.scale == 2 && m.tracking_position && m.unlimited_tracking && !m.locked &&
                    std::ranges::count(m.colors, 60) == 3306 && std::ranges::count(m.colors, 61) == 3120 &&
                    std::ranges::count(m.colors, 62) == 1512, "water outline with a blank perimeter and alternate waves");
        }
        const auto* near = saved.overworld().chunks.front().structures.start("lab:frame");
        require(near && near->references == 1, "loaded owner consumed once");
        const ChunkPos other{-2, -2};
        const auto& pending = saved.overworld().pending_structures.at(other);
        const auto* far = pending.structures().start("lab:frame");
        require(far && far->references == 1, "the next region is reserved without terrain");
        std::set<int> numbers;
        for (const auto& e : saved.overworld().entities) if (e.kind == EntityKind::villager)
            for (const auto& q : e.resident().profile.offers) if (q.sell.item == items::filled_map) {
                require(q.second.item == items::compass && q.buy.count == 14 &&
                        q.max_uses == (bundle.protocol == 769 ? 1 : 12), "release-specific master offer");
                numbers.insert(codec->varint_of(q.sell.components, "map_id").value());
            }
        require(numbers == std::set<int>{0,1}, "the offers name different charts");
        const storage::Checkpoint point{id, std::string(portal_rules), jigsaw::seed, saved, {}};
        const auto copy = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        require(copy.state == saved, "checkpoint retains chart numbers and unfinished starts");
        strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &copy.state);
        reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &copy.state);
        step({AddTicket{2, other, 0, TicketType::unknown, 33}});
        const auto next = strict->dump();
        const auto& loaded = next.overworld().chunks;
        const auto column = std::ranges::find(loaded, other, [](const auto& c) { return c.pos; });
        require(column != loaded.end() && column->structures.start("lab:frame") &&
                column->structures.start("lab:frame")->references == 1 && next.maps == saved.maps,
                "visiting the second site does not make it eligible again");
    }
}

// The location-free admission succeeds, but the real table fails after
// its first item has already requested a chart.
struct FailedChart final : RewardTable {
    const std::string& sequence() const noexcept override { static const std::string name{"lab:failed"}; return name; }
    SequenceIdHash sequence_hash() const noexcept override { return {}; }
    std::optional<std::vector<ItemStack>> roll(const GameData&, RewardRandom&, const RewardContext& env) const override {
        if (!env.position) return std::vector<ItemStack>{};
        require(env.treasure_map && env.treasure_map().has_value(), "a chart was staged");
        return {};
    }
};

CIRCUIT_TEST("buried charts reuse a named survey site but only accepted chest reads allocate map ids") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto content = server::load_server_data(bundle, {jar, {}}).value();
        auto data = std::make_shared<GameData>(*content.game);
        for (const auto key : {"shipwreck_map", "underwater_ruin_big", "underwater_ruin_small"})
            require(data->reward_tables.contains("minecraft:chests/" + std::string(key)), "treasure pool available");
        data->map_targets["treasure"] = {"lab:frame"};
        data->reward_tables["lab:failed"] = std::make_shared<FailedChart>();
        data->water_on_maps.clear();
        DensityPack pack;
        hut_sample::populate(pack, bundle, Mode::cabin, false);
        runtime::EngineOptions options;
        options.data = data;
        options.terrain = Terrain::cache_columns(make(pack, bundle).value());
        options.structure_programs[0] = options.terrain->structures();
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = entity::Uuid{276, 296};
        auto strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &state);
        auto reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &state);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> commands) {
            const auto batch = admit(std::move(commands));
            strict->advance(batch);
            reference->advance(batch);
            require(strict->dump() == reference->dump() && strict->persistence() == reference->persistence() &&
                    strict->trace() == reference->trace(), "same loot transaction");
            return strict->dump();
        };
        const BlockPos a{11, 80, 8}, b{11, 80, 10};
        step({AddTicket{1, {}, 0, TicketType::unknown, 33}});
        state = step({place(a, blocks::chest()), place(b, blocks::chest())});
        int sealed{};
        for (auto& [pos, box] : state.level(DimensionId::overworld).block_entities) {
            if (pos != a && pos != b) continue;
            box.loot = {DeferredLoot::Table::named, 123, "minecraft:chests/shipwreck_map"};
            ++sealed;
        }
        require(sealed == 2, "two separate sealed boxes");
        strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &state);
        reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &state);
        const auto rejected = step({InsertItem{a, 9, {items::stick, 1}}});
        require(rejected.maps.empty() && rejected.last_map_id == -1 &&
                strict->block_entity(DimensionId::overworld, a).value()->loot.seed == 123, "no speculative map");
        const auto opened = step({ResolveLoot{a, 123}, ResolveLoot{b, 123}, ResolveLoot{a, 123}});
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        require(opened.maps.size() == 2 && opened.last_map_id == 1, "no id consumed by a duplicate request");
        for (auto pos : {a, b}) {
            const auto box = strict->block_entity(DimensionId::overworld, pos).value().value();
            const auto& chart = box.slots.at(9);
            const auto marks = codec->map_points(chart.components);
            require(!box.loot && chart.item == items::filled_map && chart.components.added().size() == 3 &&
                    codec->varint_of(chart.components, "map_id") == (pos == a ? 0 : 1) && marks.size() == 1 &&
                    marks[0].type == "minecraft:red_x" && marks[0].x == 0 && marks[0].z == 0, "same target, unique map");
        }
        require(opened.maps[0].scale == 1 && opened.maps[0].x_center == 64 && opened.maps[1].z_center == 64 &&
                opened.maps[1].unlimited_tracking &&
                opened.overworld().chunks.front().structures.start("lab:frame")->references == 0,
                "treasure maps do not consume cartographer references");

        for (auto& [pos, box] : state.level(DimensionId::overworld).block_entities)
            if (pos == a) box.loot.key = "lab:failed";
        strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &state);
        reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &state);
        const auto retry = step({ResolveLoot{a, 123}, ResolveLoot{b, 123}});
        const auto empty_box = strict->block_entity(DimensionId::overworld, a).value().value();
        const auto full_box = strict->block_entity(DimensionId::overworld, b).value().value();
        require(!empty_box.loot && std::ranges::all_of(empty_box.slots, &ItemStack::empty) &&
                retry.maps.size() == 1 && retry.last_map_id == 0 &&
                codec->varint_of(full_box.slots.at(9).components, "map_id") == 0,
                "the failed table leaves no orphan chart or gap in map ids");
    }
}

CIRCUIT_TEST("a saved hut keeps its original residents when another column generates or the owner reloads") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        hut_sample::populate(pack,bundle,Mode::cabin,false);
        runtime::EngineOptions options;
        options.terrain = Terrain::cache_columns(make(pack,bundle).value());
        options.structure_programs[0] = options.terrain->structures();
        WorldDump initial;
        initial.next_entity_id = 1;
        initial.entity_namespace = entity::Uuid{276,296};
        auto strict = runtime::strict_engine_factory()(bundle,jigsaw::seed,options,&initial);
        auto reference = oracle::oracle_engine_factory()(bundle,jigsaw::seed,options,&initial);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> commands) {
            const auto batch = admit(std::move(commands));
            strict->advance(batch);
            reference->advance(batch);
            require(strict->dump() == reference->dump() && strict->persistence() == reference->persistence() &&
                    strict->trace() == reference->trace(), "same actor allocation and publication order");
        };
        step({AddTicket{1, {}, 0, TicketType::unknown, 33}});
        const auto first = strict->dump().overworld().entities;
        require(first.size() == 2 && first.front().uuid != first.back().uuid, "independent UUIDs");
        step({RemoveTicket{1}});
        const storage::Checkpoint point{id, std::string(portal_rules), jigsaw::seed, strict->dump(), {}};
        const auto copy = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        require(copy.state == point.state, "checkpoint retains actor and column identity");
        strict = runtime::strict_engine_factory()(bundle,jigsaw::seed,options,&copy.state);
        reference = oracle::oracle_engine_factory()(bundle,jigsaw::seed,options,&copy.state);
        step({AddTicket{2, {-2,0}, 0, TicketType::unknown, 33}});
        step({AddTicket{3, {}, 0, TicketType::unknown, 33}});
        const auto after = strict->dump().overworld().entities;
        require(after.size() == 4 && first.front().uuid == after.front().uuid &&
                first.back().uuid == after[1].uuid && first.back().mob().cat().profile == after[1].mob().cat().profile,
                "only a genuinely new column creates residents");
    }
}
} // namespace
} // namespace circuit::test
