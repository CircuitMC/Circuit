// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;

CIRCUIT_TEST("loaded entity visits track lookup through border, unload, pending return and replacement ids") {
    constexpr auto ow = DimensionId::overworld;
    constexpr auto other = DimensionId::the_nether;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (auto factory : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            WorldDump seed;
            seed.next_entity_id = 1;
            seed.entity_namespace = circuit::entity::Uuid{31, 55};
            auto engine = factory(bundle, 7, {}, &seed);
            const auto verify = [&](DimensionId level, std::size_t count) {
                const auto before = engine->dump();
                std::vector<Entity> seen, expected;
                for (const auto& body : before.level(level).entities)
                    if (engine->entity(level, body.id)) expected.push_back(body);
                require(engine->visit_loaded_entities(level, [&](const Entity& e) { seen.push_back(e); }),
                        "the roster is available even without a resident");
                std::ranges::sort(seen, {}, &Entity::id);
                require(seen.size() == count && seen == expected && engine->dump() == before,
                        "loaded lookup and the visitor agree without changing state");
            };
            verify(ow, 0);
            bool called{};
            require(!engine->visit_loaded_entities(ow, {}) &&
                    !engine->visit_loaded_entities(static_cast<DimensionId>(255), [&](const Entity&) { called = true; }) &&
                    !called, "invalid read cannot publish partial results");
            Admissions admit;
            engine->advance(admit({ticket(1, {}, 0)}));
            engine->advance(admit({SpawnItem{{4.5, 50, 4.5}, {}, {items::stone, 3}},
                                   SpawnItem{{8.5, 50, 4.5}, {}, {items::stone, 1}},
                                   SpawnItem{{32.5, 50, 4.5}, {}, {items::stone, 2}}}));
            verify(ow, 3);
            verify(other, 0);
            const auto first = engine->dump();
            const auto& columns = first.overworld().chunks;
            const auto border = std::ranges::find(columns, ChunkPos{2, 0}, &LevelDump::Chunk::pos);
            require(border != columns.end() && border->level == ChunkLevel::border, "the last item is outside simulation");
            (void)engine->apply_command_prefix(admit({SetDayTime{37}}));
            bool prevented{};
            try { (void)engine->visit_loaded_entities(ow, [&](const Entity&) { called = true; }); }
            catch (const std::logic_error&) { prevented = true; }
            require(prevented && !called, "the partly applied tick has no roster");
            engine->advance({});
            engine->advance(admit({RemoveTicket{1}}));
            verify(ow, 0);
            engine->advance(admit({ticket(2, {}, 0)}));
            verify(ow, 0);
            auto saved = engine->dump();
            require(saved.overworld().entities.size() == 3 && saved.overworld().entities.front().returns,
                    "loaded column waiting to rekey");
            engine = factory(bundle, 7, {}, &saved);
            verify(ow, 0);
            engine->advance({});
            verify(ow, 3);
            require(!engine->entity(ow, {1}) && engine->entity(ow, {4}), "only new ids can be selected");
        }
    }
}
} // namespace
