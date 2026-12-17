// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
constexpr auto ow = DimensionId::overworld;

WorldDump initial() {
    WorldDump world;
    world.entity_namespace = circuit::entity::Uuid{11, 79};
    world.next_entity_id = 1;
    return world;
}

WorldDump saved(EntityKind kind) {
    auto world = initial();
    world.next_entity_id = 2;
    auto& level = world.level(ow);
    level.chunks.push_back({{-1, 0}, 1, ChunkLevel::unloaded, 34, 34});
    auto& e = level.entities.emplace_back(kind);
    e.id = {1};
    e.uuid = {29, 30};
    e.position = {-0.25, 8, 2};
    e.seeded = true;
    e.own_random = 17;
    e.animal().no_gravity = e.animal().timers.no_ai = true;
    if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 0;
    require(!entity_payload_fault(e), "valid stationary record");
    return world;
}

CIRCUIT_TEST("stationary timers and random state dirty their owning column") {
    const auto before = saved(EntityKind::chicken);
    const auto change = [&](auto update) {
        auto after = before;
        update(after.level(ow).entities.front());
        require(digest(before) != digest(after) && before != after, "distinguish timer and random data");
        require(runtime::persistence_between(before, after) == runtime::PersistenceChanges{false, {}, {{ow, {-1, 0}}}},
                "only the owning column changes");
    };
    change([](Entity& e) { e.animal().timers.age = -1; });
    change([](Entity& e) { e.animal().timers.in_love = INT32_MIN; });
    change([](Entity& e) { e.animal().timers.egg_lay_time = INT32_MAX; });
    change([](Entity& e) { e.own_random = 18; });
}

CIRCUIT_TEST("inactive animal kinds are unavailable to restoration and legacy summon") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        for (const auto& factory : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            auto start = initial();
            auto engine = factory(bundle, 7, {}, &start);
            Admissions admit;
            engine->advance(admit({AddTicket{1, {-1, 0}, 0, TicketType::unknown, 33}}));
            for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::sheep}) {
                const auto state = saved(kind);
                bool refused = false;
                try {
                    factory(bundle, 7, {}, &state);
                } catch (const std::invalid_argument& ex) {
                    refused = std::string_view(ex.what()).contains("inactive entity kind");
                }
                require(refused, "inactive kind must not enter simulation");
                const auto before = engine->dump().next_entity_id;
                engine->advance(admit({SummonEntity{std::string(entity_kind_name(kind)), {-0.25, 8, 2}, {}}}));
                const auto after = engine->dump();
                require(after.next_entity_id == before && after.overworld().entities.empty(), "no allocation on refusal");
                require(std::ranges::any_of(engine->trace(), [](const auto& r) {
                    return r.kind == TraceKind::command_rejected && r.b == static_cast<std::uint64_t>(ErrorCode::unknown_command);
                }), "legacy input has no stationary animal state");
            }
        }
    }
}
} // namespace
