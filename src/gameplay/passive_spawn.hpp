// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include "cow_group.hpp"
#include <string_view>

namespace circuit::gameplay::animal {

[[nodiscard]] contracts::AnimalVariant climate_variant(std::string_view biome) noexcept;

// Only the four supported plains animals have an active walking profile.
// Other draws must retain their share of the distribution.
[[nodiscard]] std::optional<contracts::AnimalSpecies> plains_species(unsigned draw) noexcept;
[[nodiscard]] std::size_t passive_limit(std::span<const Presence> players);
[[nodiscard]] bool natural_range(std::span<const Presence> players, BlockPos spawn, Vec3 feet);

// The caller checks the trigger (population or cage) before checking the
// terrain and takes the reservation immediately before applying a group.
[[nodiscard]] bool grass_site(RuleContext&, SpawnSite site, std::span<const physics::Aabb> occupied);
void place_passive(RuleContext&, SpawnSite site, bool cage = false);
void tick_spawner(RuleContext&, BlockPos pos);

// One serial root in an opted-in plains overworld. Only fully resumed,
// entity-ticking chunks are candidates. Candidate order is canonical.
void natural_groups(RuleContext&, BlockPos spawn, std::vector<ChunkPos> ticking);

} // namespace circuit::gameplay::animal
