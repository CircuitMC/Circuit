// SPDX-License-Identifier: AGPL-3.0-only
// Two engines whose state is written to a checkpoint, read back and
// restored between ticks.
#pragma once
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/jukebox.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <array>
#include <format>
#include <map>

namespace circuit::test::saved {
namespace disk = circuit::storage;
constexpr std::array games{"java-1.21.4", "java-1.21.8"};
constexpr std::array away{DimensionId::the_nether, DimensionId::the_end};
constexpr PlayerKey user{41, 58};
constexpr PlayerPresence near{user, {8.5, 64, 2.5}};
constexpr BlockPos cage{8, 65, 8};

struct Host : dispenser::Rack {
    using Rack::Rack;
    // A server may save after any tick and must then open what it saved.
    void save(const WorldDump& state) {
        const disk::Checkpoint c{std::string(bundle.id), std::string(portal_rules), 23, state, {}};
        const auto back = disk::decode_checkpoint(disk::encode_checkpoint(c));
        require(back.has_value(), back ? "" : "unreadable checkpoint: " + back.error());
        require(*back == c, "the checkpoint keeps the whole state: " + first_difference(state, back->state).substr(0, 600));
        open(back->state);
        require(strict->dump() == state, "the restored world is the saved one");
    }
    std::size_t refused() const { return of_kind(strict->events(), TraceKind::command_rejected).size(); }
    WorldDump saved_step(std::vector<CommandBody> input = {}) {
        auto state = step(std::move(input));
        require(!refused(), "the input is accepted");
        save(state);
        return state;
    }
    BlockState part(std::string_view name) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(registry::block(id).default_state);
    }
    // A lit grass field under open air, without other sources of mobs.
    WorldDump prepare(int spawning = 0) {
        std::vector<CommandBody> field{SetDifficulty{2}, SetDayTime{18000}, SetGameRule{"randomTickSpeed", 0},
                                       SetGameRule{"doMobSpawning", spawning}, SetGameRule{"doWeatherCycle", 0}, near,
                                       PlayerMode{user, 0}};
        for (int x = 2; x <= 14; ++x)
            for (int z = 4; z <= 14; ++z) field.push_back(place({x, 63, z}, part("grass_block")));
        const auto list = admit(std::move(field), [&](std::size_t i) { return i < 5 ? DimensionId::overworld : level; });
        strict->advance(list);
        oracle->advance(list);
        require(refused() == 0, "the field is accepted");
        return strict->dump();
    }
    SetBlock spawner(EntityKind kind, int delay = 1) const {
        PassiveSpawner clock{AnimalSpecies::cow, static_cast<std::int16_t>(delay), 20, 20, 8, 3, 16, 3};
        require(set_spawner_target(clock, kind), "supported choice");
        return {cage, part("spawner").raw(), {}, true, clock};
    }
};

inline const Entity* born(const WorldDump& state, DimensionId level, EntityKind kind) {
    const auto& all = state.level(level).entities;
    const auto it = std::ranges::find(all, kind, &Entity::kind);
    return it == all.end() ? nullptr : &*it;
}
} // namespace circuit::test::saved
