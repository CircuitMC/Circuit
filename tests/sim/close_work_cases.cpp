// SPDX-License-Identifier: AGPL-3.0-only
// The work of closing a tick follows what the tick changed. These cases
// count the inspected columns, cells and records instead of measuring time.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <memory>
#include <vector>

namespace {
using namespace circuit::test;
using circuit::runtime::CloseWork;
using circuit::runtime::Engine;
constexpr auto surface = DimensionId::overworld;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr int layers = 4;

struct Site {
    const VersionBundle& bundle;
    circuit::runtime::EngineOptions options;
    std::unique_ptr<Engine> engine;
    Admissions admit;

    explicit Site(const VersionBundle& b, const WorldDump* initial = nullptr, std::shared_ptr<const GameData> data = {}) : bundle(b) {
        options.data = std::move(data);
        options.chunk_lifecycle = circuit::runtime::ChunkLifecycle::live;
        options.flat_layers = {{"minecraft:stone", layers}};
        engine = circuit::runtime::server_engine_factory()(b, 7, options, initial);
    }
    void step(std::vector<CommandBody> bodies = {}) { engine->advance(admit(std::move(bodies))); }
    void rest(int ticks) { while (ticks--) step(); }

    [[nodiscard]] BlockPos ground(int x, int z) const { return {x, bundle.world.min_y + layers - 1, z}; }
    [[nodiscard]] CommandBody item() const {
        SpawnItem item;
        item.position = {.5, bundle.world.min_y + layers + .1, .5};
        item.stack = {1, 1};
        item.pickup_delay = 32767;
        item.age = -32768;
        return item;
    }
};

CommandBody area(std::uint32_t id, ChunkPos center, int radius) {
    AddTicket t{id, center, static_cast<std::uint8_t>(radius)};
    t.type = TicketType::forced;
    t.level = 31;
    return t;
}

CIRCUIT_TEST("closing a tick with one resting item costs the same in every size of loaded world") {
    for (auto version : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        std::optional<CloseWork> resting, placed;
        for (int radius : {0, 2, 4}) {
            Site site(bundle);
            site.step({area(1, {0, 0}, radius), SetGameRule{"randomTickSpeed", 0}});
            site.rest(25);
            require(site.engine->close_work() == CloseWork{}, "an idle tick inspects nothing");
            site.step({site.item()});
            site.rest(5);
            const auto work = site.engine->close_work();
            require(site.engine->changes().entities.size() == 1, "the item is the only change");
            require(work.columns == 1 && work.blocks == 0 && work.records == 1, "one column with one entity");
            if (!resting) resting = work;
            require(work == *resting, "resting work independent of the loaded area");
            site.step({place(site.ground(3, 3), blocks::air())});
            const auto edit = site.engine->close_work();
            require(site.engine->changes().blocks.size() == 1, "the edit is the only block change");
            require(edit.columns == 1 && edit.blocks <= 4096, "one section of one column");
            if (!placed) placed = edit;
            require(edit == *placed, "edit work independent of the loaded area");
        }
    }
}

CIRCUIT_TEST("closing a tick skips idle furnaces but follows cooling progress") {
    for (auto version : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{4, 17};
        initial.next_entity_id = 1;
        Site site(bundle, &initial);
        site.step({area(1, {}, 0), SetGameRule{"randomTickSpeed", 0}});
        site.rest(4);
        std::vector<CommandBody> setup;
        const auto furnace = blocks::furnace(blocks::FurnaceKind::furnace, Direction::north);
        for (int i = 0; i < 32; ++i) setup.push_back(place({i % 16, 0, i / 16}, furnace));
        site.step(std::move(setup));
        require(site.engine->changes().block_entities.size() == 32, "the furnaces were placed");
        site.step();
        require(site.engine->close_work() == CloseWork{}, "no dirty column for idle furnaces");

        auto state = site.engine->dump();
        auto& cooling = state.level(surface).block_entities.front().second;
        cooling.cook_total = 200;
        cooling.cook_time = 4;
        Site restored(bundle, &state);
        restored.step();
        require(restored.engine->changes().block_entities.size() == 1 &&
                restored.engine->dump().overworld().block_entities.front().second.cook_time == 2, "one furnace cools");
    }
}

CIRCUIT_TEST("cold blocked furnaces rest and select the first matching recipe for each kind") {
    using Kind = recipes::Cooking::Kind;
    using Furnace = blocks::FurnaceKind;
    constexpr BlockPos oven{2, 0, 2}, smoker{4, 0, 2}, blast{6, 0, 2};
    for (auto version : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{4, 17};
        initial.next_entity_id = 1;
        auto data = std::make_shared<GameData>();
        data->cooking = {
            {Kind::smelting, "zzz:a", {{items::stone, items::dirt}}, {items::apple, 1}, 0, 2},
            {Kind::blasting, "test:b", {{items::dirt}}, {items::iron_ingot, 1}, 0, 1},
            {Kind::smelting, "aaa:c", {{items::dirt}}, {items::stone, 1}, 0, 1},
        };
        Site site(bundle, &initial, data);
        site.step({area(1, {}, 0), SetGameRule{"randomTickSpeed", 0}});
        site.rest(4);
        site.step({place(oven, blocks::furnace(Furnace::furnace, Direction::north)),
                   place(smoker, blocks::furnace(Furnace::smoker, Direction::north)),
                   place(blast, blocks::furnace(Furnace::blast_furnace, Direction::north)),
                   insert(oven, 0, items::dirt, 1), insert(oven, 1, items::coal, 1), insert(oven, 2, items::apple, 64),
                   insert(smoker, 0, items::dirt, 1), insert(smoker, 1, items::coal, 1)});
        site.step();
        require(site.engine->close_work() == CloseWork{}, "full output and missing recipe leave the column clean");
        site.step({InsertItem{oven, 2, {}, true}, insert(blast, 0, items::dirt, 1), insert(blast, 1, items::coal, 1)});
        site.step();
        const auto state = site.engine->dump();
        const auto* ordinary = block_entity_at(state, oven);
        const auto* fast = block_entity_at(state, blast);
        const auto* cold = block_entity_at(state, smoker);
        require(ordinary && fast && cold && ordinary->slots[2] == ItemStack{items::apple, 1} &&
                fast->slots[2] == ItemStack{items::iron_ingot, 1} && cold->slots[1] == ItemStack{items::coal, 1},
                "recipe order and type");
    }
}

CIRCUIT_TEST("idle brewing stands and crafters keep their displays without marking a column") {
    for (auto version : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        Site site(bundle);
        site.step({area(1, {}, 0), SetGameRule{"randomTickSpeed", 0}});
        site.rest(4);
        const BlockPos stand{2, 0, 2}, crafter{4, 0, 2};
        site.step({place(stand, blocks::brewing_stand()), place(crafter, blocks::crafter(Direction::east)),
                   insert(stand, 2, items::glass_bottle, 1)});
        site.step();
        auto state = site.engine->dump();
        require(state_at(state, stand).level() == 4 && site.engine->close_work() == CloseWork{},
                "the unfueled stand shows its bottle and then rests");
        for (auto& [pos, be] : state.level(surface).block_entities)
            if (pos == crafter) be.crafting_ticks = 2;
        Site restored(bundle, &state);
        restored.step({insert(stand, 4, items::blaze_powder, 1)});
        const auto active = restored.engine->dump();
        const auto* brewing = block_entity_at(active, stand);
        const auto* crafting = block_entity_at(active, crafter);
        require(brewing && brewing->lit_time == 20 && brewing->slots[4].empty() && crafting && crafting->crafting_ticks == 1,
                "refuel even without a mix and advance the restored timer");
        restored.step();
        require(restored.engine->changes().block_entities.size() == 1, "only the timer finishes");
        restored.step();
        require(restored.engine->close_work() == CloseWork{}, "an unused charge is not a running brew");
    }
}

CIRCUIT_TEST("a steady beacon still gives powers and plays its sound without marking a column") {
    const BlockPos beacon{5, 1, 5};
    for (auto version : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        Site site(bundle);
        site.step({area(1, {}, 0), SetGameRule{"randomTickSpeed", 0}});
        site.rest(4);
        const auto iron = registry_block("iron_block");
        std::vector<CommandBody> build;
        for (int x = 4; x <= 6; ++x)
            for (int z = 4; z <= 6; ++z) build.push_back(place({x, 0, z}, iron));
        build.push_back(place(beacon, blocks::beacon()));
        site.step(std::move(build));
        site.rest(74);
        auto state = site.engine->dump();
        auto& be = state.level(surface).block_entities.at(0).second;
        require(be.levels == 1 && be.beam, "the default base blocks include iron");
        be.primary = effects::id("speed").value() + 1;
        auto data = std::make_shared<GameData>();
        data->beacon_base_blocks = {registry::block_of(iron.registry_state()).value()};
        Site restored(bundle, &state, data);
        restored.rest(80);
        const auto& events = restored.engine->events();
        const auto sounds = of_kind(events, TraceKind::sound_played);
        const auto powers = of_kind(events, TraceKind::beacon_effects);
        require(restored.engine->close_work() == CloseWork{} && sounds.size() == 1 &&
                sounds[0].a == static_cast<unsigned>(SoundEvent::beacon_ambient) &&
                powers.size() == 1 && powers[0].a == 1 && powers[0].b == be.primary, "the next cycle uses the pack tag");
        restored.step({place({5, 4, 5}, blocks::stone())});
        restored.rest(79);
        const auto blocked = restored.engine->block_entity(surface, beacon).value();
        require(blocked && !blocked->beam && blocked->levels == 1 && restored.engine->changes().block_entities.size() == 1 &&
                of_kind(restored.engine->events(), TraceKind::beacon_effects).empty(), "blocking the beam preserves its level");
    }
}

CIRCUIT_TEST("a hopper inspecting an empty double chest leaves the far column untouched") {
    for (auto version : versions) {
        Site site(**BundleRegistry::select_for_simulation(version));
        site.step({area(1, {}, 1), SetGameRule{"randomTickSpeed", 0}});
        site.rest(4);
        const BlockPos hopper{15, 1, 1}, left{15, 2, 1}, right{16, 2, 1};
        site.step({place(right, blocks::chest()), place(left, blocks::chest(Direction::north, blocks::ChestType::left)),
                   place(hopper, blocks::hopper())});
        site.step();
        const auto idle = site.engine->close_work();
        require(idle.columns == 1 && idle.records == 2, "only the hopper column needs comparison");
        site.step({insert(right, 26, items::stone, 2)});
        site.rest(8);
        const auto state = site.engine->dump();
        const auto* source = block_entity_at(state, right);
        const auto* target = block_entity_at(state, hopper);
        require(source && source->slots.back().empty() && target && target->slots.front().count == 2,
                "the hopper reaches the far half on both transfers");
        require(site.engine->close_work().columns == 2 && site.engine->changes().block_entities.size() == 2,
                "a successful pull publishes both sides even without an input");
    }
}

CIRCUIT_TEST("closing a tick ignores untouched maps, absent players and unloaded columns") {
    for (auto version : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        std::optional<CloseWork> small;
        for (int count : {0, 40}) {
            WorldDump initial;
            initial.entity_namespace = circuit::entity::Uuid{4, 17};
            initial.next_entity_id = 1;
            initial.last_map_id = count - 1;
            for (int i = 0; i < count; ++i) {
                initial.maps.emplace_back().id = i;
                auto& p = initial.players.emplace_back();
                p.player = {1, static_cast<std::uint64_t>(i + 1)};
                p.slots[9] = {1, 1};
            }
            Site site(bundle, &initial);
            site.step({area(1, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0}});
            site.step({site.item()});
            // Walk away and leave the visited columns behind.
            for (int i = 1; i <= count / 10; ++i) {
                site.step({area(2, {40 * i, 0}, 1)});
                site.step({RemoveTicket{2}});
            }
            site.rest(25);
            const auto state = site.engine->dump();
            require(state.maps.size() == static_cast<std::size_t>(count) && state.players.size() == state.maps.size() &&
                    state.overworld().chunks.size() == 25u + (count / 10) * 49, "nothing saved is lost");
            const auto work = site.engine->close_work();
            require(site.engine->changes().entities.size() == 1, "the item is the only change");
            if (!small) small = work;
            require(work == *small && work.records == 1, "untouched records are not visited");
        }
    }
}
} // namespace
