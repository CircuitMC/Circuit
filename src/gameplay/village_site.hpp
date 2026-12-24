// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/villager.hpp>
#include <circuit/gameplay/physics.hpp>

namespace circuit::gameplay::detail::village {

// Workstations can be either simulated blocks or registry-only states.
// Use the version-independent block name for both forms.
inline std::string_view site_name(BlockState state) {
    const auto s = physics::registry_state_of(state);
    if (!s) return {};
    const auto id = registry::block_of(*s);
    return id ? registry::game_name(*id) : std::string_view{};
}

inline contracts::Profession occupation(std::string_view name) {
    using P = contracts::Profession;
    if (name == "blast_furnace") return P::armorer;
    if (name == "smoker") return P::butcher;
    if (name == "cartography_table") return P::cartographer;
    if (name == "brewing_stand") return P::cleric;
    if (name == "composter") return P::farmer;
    if (name == "barrel") return P::fisherman;
    if (name == "fletching_table") return P::fletcher;
    if (name == "cauldron" || name == "water_cauldron" ||
        name == "lava_cauldron" || name == "powder_snow_cauldron") return P::leatherworker;
    if (name == "lectern") return P::librarian;
    if (name == "stonecutter") return P::mason;
    if (name == "loom") return P::shepherd;
    if (name == "smithing_table") return P::toolsmith;
    if (name == "grindstone") return P::weaponsmith;
    return P::none;
}

inline bool bed_head(BlockState state) {
    if (!site_name(state).ends_with("_bed")) return false;
    for (const auto& [name, value] : registry::properties(*physics::registry_state_of(state)))
        if (name == "part") return value == "head";
    return false;
}

inline bool point_of_interest(BlockState state) {
    const auto name = site_name(state);
    return name == "bell" || occupation(name) != contracts::Profession::none ||
           (name.ends_with("_bed") && bed_head(state));
}

} // namespace circuit::gameplay::detail::village
