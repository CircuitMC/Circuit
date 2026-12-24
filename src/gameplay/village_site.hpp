// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/villager.hpp>
#include <circuit/gameplay/physics.hpp>
#include <vector>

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

inline bool named_site(BlockState state) {
    const auto name = site_name(state);
    return name == "bell" || occupation(name) != contracts::Profession::none ||
           (name.ends_with("_bed") && bed_head(state));
}

// The same from a table. Every villager without a home or work asks for all
// states around it.
inline bool point_of_interest(BlockState state) {
    static const auto sites = [] {
        std::vector<bool> out(registry::state_count() + 1);
        for (std::uint32_t s = 1; s < out.size(); ++s) out[s] = named_site(BlockState::registered(s));
        return out;
    }();
    const auto s = physics::registry_state_of(state);
    return s && *s < sites.size() && sites[*s];
}

} // namespace circuit::gameplay::detail::village
