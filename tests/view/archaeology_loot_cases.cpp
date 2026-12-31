// SPDX-License-Identifier: AGPL-3.0-only
#include "../sim/saved_fixture.hpp"
#include "../../src/server/server_data.hpp"

namespace circuit::test {
namespace {
// probes/progress/event_facts records the item identities and final
// blocks for seed 3. It does not distinguish stack counts.
CIRCUIT_TEST("six seeded archaeology tables keep their finds across a checkpoint after two strokes") {
    struct Find {
        const char* table;
        bool sand;
        const char* item;
    };
    constexpr Find finds[]{
        {"desert_pyramid", true, "tnt"}, {"desert_well", true, "emerald"},
        {"ocean_ruin_warm", true, "gold_nugget"}, {"ocean_ruin_cold", false, "gold_nugget"},
        {"trail_ruins_common", false, "light_blue_dye"}, {"trail_ruins_rare", false, "friend_pottery_sherd"},
    };
    constexpr BlockPos pos{8, 64, 8};
    PlayerUse stroke{saved::user, hotbar_first, pos, Direction::north, Direction::south, Direction::south, false, true, 3, 3};
    stroke.brush_only = true;
    for (auto game : saved::games) {
        saved::Host h(game, DimensionId::overworld);
        const auto* jar = official_jar(h.bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        h.options.data = server::load_server_data(h.bundle, {jar, {}}).value().game;
        const auto field = h.step({SetGameRule{"doMobSpawning", 0}, place(pos.relative(Direction::down), blocks::stone()),
                                   PlayerPresence{saved::user, {8.5, 64, 6.5}}, PlayerMode{saved::user, 0},
                                   SetPlayerSlot{saved::user, hotbar_first, {items::brush, 1}}});
        for (const auto& find : finds) {
            h.open(field);
            const auto item = items::by_name("minecraft:" + std::string(find.item)).value();
            SetBlock set{pos, h.part(find.sand ? "suspicious_sand" : "suspicious_gravel").raw(), {}, true};
            set.treasure = Brushable{Excavation{{}, "minecraft:archaeology/" + std::string(find.table), 3}};
            h.saved_step({set});
            for (int i = 1; i <= 10; ++i) {
                if (i > 1) for (int t = 0; t < 9; ++t) h.step();
                const auto state = h.step({stroke});
                if (i == 2) {
                    const auto box = h.strict->block_entity(h.level, pos).value().value();
                    require(box.treasure && box.treasure->strokes == 2 && box.treasure->table.empty() &&
                            box.treasure->item.item == item && !saved::born(state, h.level, EntityKind::item),
                            "the find is revealed but still buried");
                    h.save(state);
                }
                if (i == 10) {
                    const auto* drop = saved::born(state, h.level, EntityKind::item);
                    require(drop && drop->item().stack.item == item &&
                            h.strict->block(h.level, pos) == h.part(find.sand ? "sand" : "gravel") &&
                            !h.strict->block_entity(h.level, pos).value(), find.table);
                }
            }
        }
    }
}
} // namespace
} // namespace circuit::test
