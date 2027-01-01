// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <array>

namespace {
using namespace circuit::test;
constexpr auto surface = DimensionId::overworld;
constexpr BlockPos at{15, 3, 4};
constexpr BlockPos adjacent{16, 3, 4};
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

struct Targets {
    const VersionBundle& bundle;
    std::unique_ptr<circuit::runtime::Engine> strict, oracle;
    Admissions admit;

    explicit Targets(std::string_view version, std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(version, rules)) {
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{23, 15};
        initial.next_entity_id = 1;
        open(initial);
    }
    void open(const WorldDump& state) {
        strict = circuit::runtime::strict_engine_factory()(bundle, 23, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 23, {}, &state);
        require(strict->dump() == oracle->dump(), "same restored targets");
    }
    WorldDump step(std::vector<CommandBody> bodies = {}) {
        const auto inputs = admit(std::move(bodies));
        strict->advance(inputs);
        oracle->advance(inputs);
        auto state = strict->dump();
        const auto reference = oracle->dump();
        require(state == reference && digest(state) == digest(reference), "same tick state and digest");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events(), "same root order and matches");
        require(strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(), "same column deltas");
        return state;
    }
    WorldDump start() { return step({ticket(1, {0, 0}, 1), SetGameRule{"randomTickSpeed", 0}}); }
};

void queue(WorldDump& state, BlockPos pos, std::uint32_t target, Tick delay = 1) {
    auto& lv = state.level(surface);
    lv.ticks.push_back({TickList::block, {pos, BlockType::other, state.time + delay, 0, lv.next_suborder++, target}});
}

CIRCUIT_TEST("scheduled registry targets survive replacement and match properties independently") {
    const auto birch = registry_block("birch_leaves", {{"distance", "7"}, {"persistent", "true"}});
    const auto target = registry_tick_target(registry_block("birch_leaves"));
    for (auto version : versions) {
        Targets sim(version);
        auto state = sim.start();
        state.level(surface).blocks = {{at, birch.raw()}, {adjacent, registry_block("oak_log").raw()}};
        queue(state, at, registry_tick_target(registry_block("oak_leaves")));
        queue(state, at, target, 2);
        sim.open(state);
        const auto first = sim.step();
        auto trace = of_kind(sim.strict->trace(), TraceKind::tick_executed);
        require(trace.size() == 1 && trace[0].b == 0, "the old species cannot run against the replacement");
        require(first.overworld().blocks.front().second == birch.raw(), "the replacement remains untouched");
        require(first.overworld().ticks.size() == 1 && first.overworld().ticks.front().tick.registry_target == target,
                "the later root survives the earlier drain");
        sim.open(first);
        const auto next = sim.step();
        trace = of_kind(sim.strict->trace(), TraceKind::tick_executed);
        require(trace.size() == 1 && trace[0].b == 1, "the same species matches through a state change and restart");
        const auto near = registry_block("birch_leaves", {{"distance", "1"}, {"persistent", "true"}});
        require(next.overworld().blocks.front().second == near.raw(), "the log across the seam shortens distance");
    }
}

CIRCUIT_TEST("scheduled registry targets admit different species and suppress repeated shape updates") {
    const auto leaf = registry_block("oak_leaves", {{"distance", "7"}, {"persistent", "true"}});
    const auto oak = registry_tick_target(leaf);
    const auto birch = registry_tick_target(registry_block("birch_leaves"));
    for (auto version : versions) {
        for (const auto old : {0u, birch, oak}) {
            Targets sim(version);
            auto state = sim.start();
            state.level(surface).blocks = {{at, leaf.raw()}};
            queue(state, at, old, 7);
            sim.open(state);
            const auto next = sim.step({place(adjacent, blocks::stone()), place(adjacent, blocks::air()),
                                        place(adjacent, registry_block("oak_log"))});
            const auto added = of_kind(sim.strict->trace(), TraceKind::tick_scheduled);
            require(added.size() == (old == birch ? 1 : 0), "only another species may enter beside the first");
            const auto roots = of_kind(sim.strict->trace(), TraceKind::tick_executed);
            require(roots.size() == added.size(), "the admitted one-tick appointment runs once");
            require(next.overworld().ticks.size() == 1 && next.overworld().ticks.front().tick.registry_target == old,
                    "an existing appointment keeps its captured target and time");
            require(next.overworld().next_suborder == 1 + added.size(), "no extra suborders for duplicate updates");
        }
    }
}

CIRCUIT_TEST("scheduled registry targets are captured at admission and kept by both executors") {
    for (auto version : versions) for (auto rules : {player_rules, portal_rules}) {
        Targets sim(version, rules);
        sim.start();
        const auto sand = registry_block("sand");
        const auto state = sim.step({place(at, sand)});
        const auto& ticks = state.overworld().ticks;
        require(ticks.size() == 1 && ticks.front().tick.pos == at, "falling sand schedules once");
        require(ticks[0].tick.registry_target == (rules == portal_rules ? registry_tick_target(sand) : 0),
                "historical rules keep their coarse record");
        sim.open(state);
        const auto next = sim.step({place(at, registry_block("gravel"))});
        const auto trace = of_kind(sim.strict->trace(), TraceKind::tick_executed);
        require(trace.size() == 1 && trace[0].b == (rules == player_rules), "only the old rules run sand against gravel");
        if (rules == portal_rules) {
            require(next.overworld().ticks.size() == 1 &&
                    next.overworld().ticks.front().tick.registry_target == registry_tick_target(registry_block("gravel")),
                    "gravel keeps its own delay");
            sim.open(next);
            sim.step();
            const auto gravel = of_kind(sim.strict->trace(), TraceKind::tick_executed);
            require(gravel.size() == 1 && gravel[0].b == 1, "gravel runs on its own turn");
        }
    }
}

CIRCUIT_TEST("scheduled registry targets reject malformed history before either executor advances") {
    const auto target = registry_tick_target(registry_block("oak_leaves"));
    for (auto version : versions) {
        Targets sim(version);
        const auto empty = sim.start();
        for (int bad = 0; bad < 7; ++bad) {
            auto state = empty;
            queue(state, at, bad == 2 ? 0 : target);
            if (bad <= 2) queue(state, at, bad == 1 ? 0 : target, 9);
            auto& pending = state.level(surface).ticks.front();
            if (bad == 3) pending.list = TickList::fluid;
            if (bad == 4) pending.tick.block = BlockType::observer;
            if (bad == 5) pending.tick.registry_target = UINT32_MAX;
            const auto& rules = bad == 6 ? **BundleRegistry::select_for_replay(version, player_rules) : sim.bundle;
            for (auto factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
                bool refused = false;
                try { (void)factory(rules, 23, {}, &state); }
                catch (const std::invalid_argument&) { refused = true; }
                require(refused, "exact duplicates, ambiguous keys, mistyped targets and old rules are invalid");
            }
        }
    }
}

// The open side of the slab in waterlogged_flow and the last channel of
// lava_edges, with the outlet across a column boundary in both scenes.
CIRCUIT_TEST("waterlogged slabs and lava resume their pending flow across a column boundary") {
    const auto slab = registry_block("oak_slab", {{"type", "bottom"}, {"waterlogged", "true"}});
    const auto grate = registry_block("copper_grate", {{"waterlogged", "true"}});
    const auto wall = blocks::stone();
    for (auto version : versions) {
        for (bool lava : {false, true}) {
            Targets sim(version);
            sim.start();
            const auto source = lava ? lava_source() : slab;
            const auto due = sim.strict->time() + (lava ? 30 : 5);
            sim.step({place(at.relative(Direction::down), wall), place(adjacent.relative(Direction::down), wall),
                      place(at.relative(Direction::west), wall), place(at.relative(Direction::north), wall),
                      place(adjacent.relative(Direction::east), lava ? grate : wall),
                      place(at, source), place(at.relative(Direction::south), wall)});
            sim.step({RemoveTicket{1}});
            while (sim.strict->time() <= due) sim.step();
            const auto saved = sim.strict->dump();
            const auto& level = saved.overworld();
            const auto chunk = std::ranges::find(level.chunks, chunk_of(at), &LevelDump::Chunk::pos);
            require(chunk != level.chunks.end() && chunk->level == ChunkLevel::unloaded && chunk->saved_at < due,
                    "the channel paused before its first flow");
            require(level.ticks.size() == 1 && level.ticks.front().list == TickList::fluid &&
                    level.ticks.front().tick.pos == at && level.ticks.front().tick.due == due &&
                    level.ticks.front().tick.registry_target == (lava ? fluid_ticks::lava : fluid_ticks::water),
                    "one pending source with the original fluid identity and delay");
            sim.open(saved);
            const auto loaded = sim.step({ticket(2, {}, 1)});
            const auto resumed = loaded.time + (due - chunk->saved_at);
            while (sim.strict->time() + 1 < resumed) sim.step();
            require(sim.strict->block(surface, adjacent) == blocks::air(), "outlet waits for the remaining delay");
            const auto result = sim.step();
            require(state_at(result, at) == source &&
                    state_at(result, adjacent) == (lava ? registry_block("cobblestone") : blocks::water_flowing(1)),
                    "water spreads one level and lava hardens beside the wet grate");
        }
    }
}

CIRCUIT_TEST("precise fluid ticks only execute against the matching fluid variant") {
    for (auto version : versions) {
        for (auto current : {blocks::stone(), blocks::water_source(), registry_block("lava"),
                             registry_block("lava", {{"level", "4"}}), registry_block("oak_leaves", {{"waterlogged", "true"}})}) {
            Targets sim(version);
            auto state = sim.start();
            auto& level = state.level(surface);
            level.blocks = {{at, current.raw()}};
            constexpr std::array keys{fluid_ticks::water, fluid_ticks::flowing_water, fluid_ticks::lava, fluid_ticks::flowing_lava};
            for (const auto key : keys) {
                const auto type = fluid_ticks::is_water(key) ? BlockType::water : BlockType::other;
                level.ticks.push_back({TickList::fluid, {at, type, state.time + 1, 0, level.next_suborder++, key}});
            }
            sim.open(state);
            sim.step();
            const auto trace = of_kind(sim.strict->trace(), TraceKind::tick_executed);
            require(trace.size() == 4, "each distinct name is drained exactly once");
            for (std::size_t i = 0; i < keys.size(); ++i)
                require(trace[i].b == (fluid_ticks::target(current) == keys[i]), "only the held fluid can run");
        }
    }
}
} // namespace
