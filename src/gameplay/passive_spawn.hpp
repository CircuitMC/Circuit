// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/population_traits.hpp>
#include <circuit/gameplay/context.hpp>
#include "cow_group.hpp"
#include "spawn_population.hpp"
#include <string_view>

namespace circuit::gameplay::animal {

// Only the four supported plains animals have an active walking profile.
// Other draws must retain their share of the distribution.
[[nodiscard]] std::optional<contracts::AnimalSpecies> plains_species(unsigned draw) noexcept;
[[nodiscard]] std::size_t passive_limit(std::span<const Presence> players);
using spawning::natural_range;

// The caller checks the trigger (population or cage) before checking the
// terrain and takes the reservation immediately before applying a group.
// `born`: for an animal of a new column, whose light is not solved yet.
[[nodiscard]] bool grass_site(RuleContext&, SpawnSite site, std::span<const physics::Aabb> occupied, bool born = false);
void place_passive(RuleContext&, SpawnSite site, bool cage = false, bool baby = false);
void tick_spawner(RuleContext&, BlockPos pos);
void tick_cart_spawner(RuleContext&, EntityId id);

// One serial root in an opted-in plains overworld. Only fully resumed,
// entity-ticking chunks are candidates. Candidate order is canonical.
void natural_groups(RuleContext&, BlockPos spawn, std::vector<ChunkPos> ticking);

// The animals of a column of generated terrain in the tick it first loads.
void first_animals(RuleContext&, ChunkPos column, std::uint64_t seed);

} // namespace circuit::gameplay::animal
