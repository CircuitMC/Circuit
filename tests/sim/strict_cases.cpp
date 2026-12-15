// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
constexpr auto overworld = DimensionId::overworld;

CIRCUIT_TEST("strict attaches cross-border drops when the adjacent column first loads or returns") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        const auto gourd = registry::find_block(bundle.schema.content_release, "pumpkin");
        const auto pumpkin = BlockState::registered(registry::state_of(*gourd, {}).value());
        for (bool saved : {false, true}) for (bool late : {false, true}) {
            auto strict = circuit::runtime::strict_engine_factory()(bundle, 17, {}, nullptr);
            auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 17, {}, nullptr);
            Admissions admit;
            const auto step = [&](std::vector<CommandBody> bodies) {
                const auto batch = admit(std::move(bodies));
                strict->advance(batch);
                oracle->advance(batch);
                require(strict->trace() == oracle->trace() && strict->dump() == oracle->dump(), "drop state and trace");
                require(strict->changes() == oracle->changes() && strict->events() == oracle->events() &&
                        strict->persistence() == oracle->persistence(), "all output channels");
            };
            const AddTicket left{1, {0, 0}, 0, TicketType::unknown, 33, 0};
            const AddTicket right{2, {1, 0}, 0, TicketType::unknown, 33, 0};
            step({left});
            if (saved) {
                step({right});
                step({RemoveTicket{2}});
            }
            constexpr PlayerKey alex{4, 2};
            constexpr BlockPos pos{15, 0, 0};
            std::vector<CommandBody> batch{SetPlayerSlot{alex, 36, {items::shears, 1}}, place(pos, pumpkin),
                PlayerUse{alex, 36, pos, Direction::east, Direction::east, Direction::east, false, true, 3, 3}};
            if (!late) batch.push_back(right);
            step(std::move(batch));
            const auto state = strict->dump();
            require(state.overworld().entities.size() == 1 && state.overworld().entities.front().item().stack.count == 4, "four seeds");
            if (late) {
                require(!strict->entity(overworld, {1}), "hidden outside loaded columns");
                if (!saved) {
                    for (auto factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
                        for (int invalid = 0; invalid < 3; ++invalid) {
                            auto bad = state;
                            auto& drop = bad.level(overworld).entities.front();
                            if (invalid == 0) drop.position.x += 16;
                            if (invalid == 1) drop.returns = state.time + 1;
                            if (invalid == 2) ++drop.tick_count;
                            bool rejected = false;
                            try { (void)factory(bundle, 17, {}, &bad); }
                            catch (const std::invalid_argument&) { rejected = true; }
                            require(rejected, "only a new drop next to a known column can await a first load");
                        }
                    }
                }
                strict = circuit::runtime::strict_engine_factory()(bundle, 17, {}, &state);
                oracle = circuit::oracle::oracle_engine_factory()(bundle, 17, {}, &state);
                require(strict->dump() == state && oracle->dump() == state, "restart before the destination loads");
                step({right});
            }
            require(strict->entity(overworld, {1}).has_value() == !saved, "only a reload defers return");
            const auto loaded = strict->dump();
            strict = circuit::runtime::strict_engine_factory()(bundle, 17, {}, &loaded);
            step({});
            require(strict->entity(overworld, {saved ? 2u : 1u}).has_value(), "visible with the expected logical id");
        }
    }
}

CIRCUIT_TEST("strict and oracle reject saved and live columns beyond the world border before multiplying their origins") {
    constexpr auto bound = world_border / 16;
    const auto& bundle = **BundleRegistry::select_for_simulation("java-1.21.8");
    for (auto factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
        for (auto pos : {ChunkPos{bound, 0}, ChunkPos{0, -bound - 1}, ChunkPos{INT32_MIN, INT32_MAX}}) {
            for (bool loaded : {false, true}) {
                WorldDump state;
                state.next_entity_id = 1;
                auto& c = state.level(overworld).chunks.emplace_back();
                c.pos = pos;
                if (loaded) {
                    c.load = c.simulation = 33;
                    c.level = ChunkLevel::border;
                }
                bool rejected = false;
                try { (void)factory(bundle, 0, {}, &state); }
                catch (const std::invalid_argument&) { rejected = true; }
                require(rejected, "impossible column refused");
            }
        }
    }
}

CIRCUIT_TEST("strict and oracle reject ambiguous scheduled order and stop at day clock exhaustion") {
    const auto& bundle = **BundleRegistry::select_for_simulation("java-1.21.8");
    for (auto factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
        auto engine = factory(bundle, 0, {}, nullptr);
        engine->advance({{1, ticket(1, {0, 0}, 0)}});
        auto state = engine->dump();
        auto& level = state.level(overworld);
        level.next_suborder = 2;
        level.ticks.push_back({TickList::block, {{16, 0, 0}, BlockType::other, 5, 0, 0}});
        level.ticks.push_back({TickList::block, {{0, 0, 0}, BlockType::other, 5, 0, 1}});
        (void)factory(bundle, 0, {}, &state);
        for (unsigned order : {0, 2}) {
            level.ticks.back().tick.suborder = order;
            bool rejected = false;
            try { (void)factory(bundle, 0, {}, &state); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "duplicate or not yet assigned suborder");
        }
        bool overflow = false;
        try { engine->advance({{2, SetDayTime{INT64_MAX}}}); }
        catch (const std::overflow_error&) { overflow = true; }
        require(overflow, "stop before wrapping day time");
        bool poisoned = false;
        try { engine->advance({}); }
        catch (const std::logic_error&) { poisoned = true; }
        require(poisoned, "never advance after a failed tick");
    }
}
} // namespace
