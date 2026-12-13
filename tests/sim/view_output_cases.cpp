// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <array>
#include <vector>

namespace {
using namespace circuit::test;
constexpr auto level = DimensionId::overworld;
constexpr ChunkKey source{level, {0, 0}}, neighbor{level, {1, 0}};
constexpr BlockPos emitter{15, 0, 8}, target{16, 0, 8};

void check_neighbor(const circuit::runtime::Engine& engine, bool on) {
    const auto& feed = engine.changes();
    require(feed.blocks.empty() && feed.chunks.empty(), "no writes to explain this light update");
    const auto candidates = engine.light_candidates();
    require(std::ranges::is_sorted(candidates) && std::ranges::adjacent_find(candidates) == candidates.end() &&
            std::ranges::binary_search(candidates, neighbor), "include the adjacent column once, even when the light disappears");
    const auto column = engine.column(neighbor).value();
    require(column.key == neighbor && column.tick == engine.time() && column.light_tick == engine.time() - 1,
            "the blocks and light refer to consecutive states");
    require(column.light.size() == 24 && column.sections.size() == 24 && !column.sections[4], "light reaches empty sections");
    // Section 4 starts at y=0. X=16 and x=17 occupy the low and high nibbles.
    constexpr auto i = section_local_index(target) / 2;
    constexpr auto below = section_local_index({16, -1, 8}) / 2;
    require(column.light[4].block[i] == (on ? 0xde : 0) && column.light[3].block[below] == (on ? 0xcd : 0) &&
            column.light[4].sky[i] == 0xff, "both affected sections expose the packed light");
    require(engine.light_candidates() == candidates, "reading one column leaves the batch intact");
}
} // namespace

CIRCUIT_TEST("ordered events preserve dimensions and sound exclusions without trace diagnostics") {
    const TraceRecord sound{{7, Phase::commands, 3, 8}, TraceKind::sound_played, {5, 1, 4}, 5, 101, 202, DimensionId::the_nether};
    auto repeat = sound;
    repeat.key.seq += 2;
    const std::array trace{sound, TraceRecord{{7, Phase::commands, 3, 9}, TraceKind::level_random_draw, {}, 1}, repeat};
    require(circuit::runtime::visible_events(trace) == std::vector{sound, repeat},
            "keep both sounds with their original payloads and command-phase dimension");
}

CIRCUIT_TEST("column snapshots separate final blocks from delayed light across a border") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        auto engine = make_engine(bundle, 7);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 0)}));
        const auto first = engine->column(source).value();
        require(!first.light_tick && first.light.empty(), "newly loaded column has no prior light");
        const auto glow = registry_block("glowstone");
        engine->advance(admit({place(emitter, glow)}));
        const auto placed = engine->column(source).value();
        require(std::ranges::binary_search(engine->light_candidates(), neighbor), "the first light sample is announced");
        require(placed.min_y == -64 && placed.tick == 2 && placed.light_tick == 1 &&
                placed.light.at(4).block[section_local_index(emitter) / 2] == 0, "placement precedes light propagation");
        const auto restored = restore_engine(bundle, 7, engine->dump());
        const auto baseline = restored->column(neighbor).value();
        require(baseline.light_tick == 2 && baseline.light.at(4).block[section_local_index(target) / 2] == 0xde &&
                restored->light_candidates().empty(), "restore establishes fresh light without replaying updates");
        engine->advance({});
        check_neighbor(*engine, true);
        engine->advance(admit({place(emitter, blocks::air())}));
        engine->advance({});
        check_neighbor(*engine, false);
        engine->advance(admit({RemoveTicket{1}}));
        require(!engine->column(source) && !engine->column(neighbor) && engine->light_candidates().empty(),
                "prior light cannot expose unloaded columns");
        engine->advance(admit({ticket(2, source.pos, 0)}));
        const auto reloaded = engine->column(source).value();
        require(reloaded.generation == first.generation + 1 && !reloaded.light_tick && reloaded.light.empty(),
                "a new generation cannot inherit light");
        engine.reset();
        require(placed.sections.at(4) && (*placed.sections[4])[section_local_index(emitter)] == glow,
                "owned section survives mutation, reload and engine destruction");
    }
}

CIRCUIT_TEST("dispenser events keep sound and smoke in firing order across restore") {
    constexpr std::array<BlockPos, 2> machines{{{15, 0, 10}, {15, 0, 2}}};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        auto engine = make_engine(bundle, 7);
        Admissions admit;
        engine->advance(admit({ticket(1, source.pos, 1)}));
        std::vector<CommandBody> setup, power;
        for (auto p : machines) {
            append(setup, {place(p, blocks::dispenser(Direction::east)), insert(p, 0, items::stone, 1)});
            power.push_back(place(p.relative(Direction::west), blocks::redstone_block()));
        }
        engine->advance(admit(std::move(setup)));
        engine->advance(admit(std::move(power)));
        engine->advance({});
        engine->advance({});
        auto resumed = restore_engine(bundle, 7, engine->dump());
        engine->advance({});
        resumed->advance({});
        const auto events = engine->events();
        require(events == resumed->events(), "restore before firing preserves the event stream");
        const auto effects = [](const auto& records) {
            std::vector<TraceRecord> out;
            for (const auto& e : records)
                if (e.kind == TraceKind::entity_spawned || e.kind == TraceKind::entity_spawn_position ||
                    e.kind == TraceKind::entity_spawn_velocity || e.kind == TraceKind::level_event) out.push_back(e);
            return out;
        };
        const auto fired = effects(events);
        require(fired.size() == 10 && fired == effects(engine->trace()), "two full spawn payloads and four level effects in order");
        for (std::size_t i = 0; i < machines.size(); ++i) {
            const auto& spawn = fired[5 * i];
            const auto& sound = fired[5 * i + 3];
            const auto& smoke = fired[5 * i + 4];
            for (const auto* e : {&spawn, &sound, &smoke})
                require(e->dimension == level && e->key.tick == 6 && e->key.phase == Phase::block_ticks, "event source");
            require(spawn.kind == TraceKind::entity_spawned && spawn.pos == machines[i].relative(Direction::east) &&
                    spawn.a == i + 1 && spawn.b == pack_stack({items::stone, 1}), "item in adjacent column");
            require(fired[5 * i + 1].kind == TraceKind::entity_spawn_position &&
                    fired[5 * i + 2].kind == TraceKind::entity_spawn_velocity, "position and velocity follow the spawn");
            require(sound.kind == TraceKind::level_event && sound.pos == machines[i] && sound.a == 1000 && !sound.b, "sound first");
            require(smoke.kind == TraceKind::level_event && smoke.pos == machines[i] && smoke.a == 2000 && smoke.b == 5, "eastward smoke");
        }
        const auto& changed = engine->changes().block_entities;
        require(changed.size() == 2 && changed[0].second == machines[1] && changed[1].second == machines[0],
                "the canonical delta has the opposite order");
        const auto state = engine->dump();
        const auto& world = state.overworld();
        const auto devices = engine->column(source).value();
        const auto drops = engine->column(neighbor).value();
        require(devices.block_entities == world.block_entities && devices.entities.empty() &&
                drops.entities.size() == 2 && drops.entities == world.entities && drops.block_entities.empty(), "final column payloads");
        require(engine->events() == events && restore_engine(bundle, 7, state)->events().empty(),
                "reads do not consume events and restoring after firing does not replay them");
        engine->advance(admit({RemoveTicket{1}}));
        engine->advance(admit({ticket(2, source.pos, 1)}));
        require(engine->column(neighbor).value().entities.empty(), "pending returns are hidden");
    }
}
