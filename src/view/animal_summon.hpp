// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal.hpp>
#include <circuit/contracts/version.hpp>
#include <optional>
#include <span>
#include <string_view>

namespace circuit::server { class Wire; }

namespace circuit::view {

std::optional<contracts::AnimalSpecies> summon_species(std::string_view name);
std::optional<contracts::SpawnAnimal> animal_summon(const contracts::VersionBundle& bundle,
    contracts::AnimalSpecies species, std::span<const std::string_view> arguments,
    contracts::DimensionId level = contracts::DimensionId::overworld,
    std::optional<contracts::Vec3> source = {}, const server::Wire* wire = nullptr);

} // namespace circuit::view
