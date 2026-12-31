// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/density_pack.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/items.hpp>

namespace circuit::test {
namespace {

constexpr PlayerKey alex{7, 19};
constexpr std::uint64_t seed = 57;

struct Scene {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    std::unique_ptr<runtime::Engine> strict, oracle;
    Admissions admit;

    Scene(const VersionBundle& b, const std::shared_ptr<const GameData>& game) : bundle(b) {
        options.data = game;
        WorldDump initial;
        initial.entity_namespace = {77, 78};
        initial.next_entity_id = 1;
        open(initial);
        step({ticket(1, {}, 0), SetGameRule{"randomTickSpeed", 0}});
        step({PlayerPresence{alex, {8.5, 32, 8.5}}, PlayerMode{alex, 0}});
    }
    void open(const WorldDump& state) {
        strict = runtime::strict_engine_factory()(bundle, seed, options, &state);
        oracle = oracle::oracle_engine_factory()(bundle, seed, options, &state);
    }
    WorldDump step(std::vector<CommandBody> input) {
        const auto batch = admit(std::move(input));
        strict->advance(batch);
        oracle->advance(batch);
        auto state = strict->dump();
        require(strict->trace() == oracle->trace() && strict->changes() == oracle->changes() &&
                state == oracle->dump(), "event loot, draws and changes agree each tick");
        return state;
    }
};

template<class Run>
void releases(const DensityPack& pack, Run run) {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto* jar = official_jar(b.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(b, {jar, {pack.root}}).value();
        run(b, data);
    }
}

// Authored pack inputs exercise the event paths independently of the
// official recordings of item_drop_piston, tnt_drops and composter_break.
CIRCUIT_TEST("event loot uses modeled block tables for mining, pistons and TNT") {
    DensityPack pack;
    const std::string path = "data/minecraft/loot_table/blocks/";
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")},
        {path + "redstone_wire.json", R"({"type":"minecraft:block","pools":[{"rolls":1,
            "entries":[{"type":"minecraft:item","name":"minecraft:apple"}]}]})"},
        {path + "slime_block.json", R"({"type":"minecraft:block","random_sequence":"lab:slime","pools":[{"rolls":1,
            "entries":[{"type":"minecraft:item","name":"minecraft:diamond"}]}]})"}};
    pack.save();
    releases(pack, [](const VersionBundle& b, const server::ServerData& data) {
        const auto silk = server::item_argument(b.protocol == 769 ? "diamond_pickaxe[enchantments={levels:{silk_touch:1}}]"
                                                                 : "diamond_pickaxe[enchantments={silk_touch:1}]",
            *protocol::ContentTables::for_protocol(b.protocol), *protocol::ComponentCodec::for_protocol(b.schema.component_schema),
            data.components).value().stack;
        Scene scene(b, data.game);
        constexpr BlockPos a{2, 32, 2}, g{6, 32, 2}, c{10, 32, 2}, s{14, 32, 2};
        scene.step({place(a, blocks::stone()), place(g, blocks::glass()), place(c, blocks::composter(8)),
                    place(s, blocks::slime()), SetPlayerSlot{alex, 36, silk}});
        auto state = scene.step({PlayerBreak{alex, a, true}, PlayerBreak{alex, g, true}, PlayerMode{alex, 1}, PlayerBreak{alex, s, false}});
        require(count_items(state, items::stone) == 1 && count_items(state, items::glass) == 1 &&
                count_items(state, items::cobblestone) == 0, "the official Silk Touch branches");
        require(state_at(state, s).is_air() && count_items(state, items::diamond) == 0 &&
                std::ranges::none_of(state.overworld().sequences, [](const auto& row) { return row.first == "lab:slime"; }),
                "creative removal skips the table");
        scene.step({PlayerMode{alex, 0}, SetPlayerSlot{alex, 36, {}}, place(a, blocks::stone()), place(g, blocks::glass())});
        state = scene.step({PlayerBreak{alex, a, true}, PlayerBreak{alex, g, true}, PlayerBreak{alex, c, true}});
        require(count_items(state, items::glass) == 1 && count_items(state, items::cobblestone) == 0 &&
                count_items(state, items::composter) == 1 && count_items(state, items::bone_meal) == 1,
                "empty result, harvest gate and ready composter");
        scene.step({place({4, 31, 12}, blocks::stone()), place({3, 32, 12}, blocks::piston(Direction::east)),
                    place({4, 32, 12}, blocks::wire())});
        state = scene.step({place({2, 32, 12}, blocks::redstone_block())});
        require(count_items(state, items::apple) == 1 && !count_items(state, items::redstone), "piston destroys dust");
        state = scene.step({place(s, blocks::slime()), SetGameRule{"tntExplosionDropDecay", 1}});
        auto& bomb = state.level(DimensionId::overworld).entities.emplace_back(EntityKind::primed_tnt);
        bomb.position = {14.5, 33, 2.5};
        bomb.on_ground = true;
        bomb.assign_spawn_id({state.next_entity_id++});
        bomb.uuid = {21, bomb.id.value};
        bomb.tnt().fuse = 1;
        scene.open(state);
        state = scene.step({});
        require(state_at(state, s).is_air() && count_items(state, items::diamond) == 1,
                "the table has no decay function");
    });
}
} // namespace
} // namespace circuit::test
