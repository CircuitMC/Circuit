// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/gameplay/nether_travel.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/runtime/strict.hpp>

// Two engines that must agree on every traveller, with the portals they use.
namespace circuit::test::transit {
namespace rt = circuit::runtime;
constexpr auto surface = DimensionId::overworld;
constexpr auto destination = DimensionId::the_end;
constexpr BlockPos gate{0, 64, 0};

struct Transit {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    rt::EngineOptions config{};

    explicit Transit(std::string_view game, std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(game, rules)) {
        WorldDump start;
        start.entity_namespace = circuit::entity::Uuid{179, 77};
        start.next_entity_id = 1;
        open(start);
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, config, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, config, &state);
        require(strict->dump() == oracle->dump(), "same initial owners");
    }
    WorldDump advance(const std::vector<Command>& input) {
        strict->advance(input);
        oracle->advance(input);
        const auto state = strict->dump();
        require(state == oracle->dump() && digest(state) == digest(oracle->dump()), "matching arrivals and timers");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events(), "matching ordered effects");
        require(strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "matching ownership and storage changes");
        require(strict->light_candidates() == oracle->light_candidates(), "matching landing light changes");
        return state;
    }
    WorldDump enter() {
        advance(admit({ticket(2, {}, 1), SetGameRule{"doTileDrops", 0}}));
        const auto portal = registry_block("end_portal");
        return advance(admit({place(gate, portal), SpawnItem{{0.5, 64.5, 0.5}, {}, {items::coal, 2}, 17, 84}}));
    }
};

constexpr auto lower = DimensionId::the_nether;
using Opening = circuit::gameplay::detail::NetherOpening;
constexpr Opening wide{{10, 75, 1}, Direction::south, 5, 6};
constexpr Opening small{{80, 72, 8}, Direction::east, 2, 3};

inline void ignite(Transit& world, DimensionId level, Opening frame, std::uint32_t id) {
    const auto where = [level](auto) { return level; };
    world.advance(world.admit({ticket(id, chunk_of(frame.origin), 1)}, where));
    std::vector<CommandBody> build;
    for (int u = -1; u <= frame.width; ++u)
        for (int v = -1; v <= frame.height; ++v)
            if (u < 0 || u == frame.width || v < 0 || v == frame.height)
                build.push_back(place(frame.origin.relative(frame.along, u).relative(Direction::up, v), blocks::obsidian()));
    build.push_back(place(frame.origin, registry_block("fire")));
    const auto state = world.advance(world.admit(std::move(build), where));
    require(state_at(state, frame.origin, level) == circuit::gameplay::detail::nether_portal(frame.along), "lit opening");
}

} // namespace circuit::test::transit
