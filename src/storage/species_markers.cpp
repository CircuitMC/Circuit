// SPDX-License-Identifier: AGPL-3.0-only
#include "species_markers.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <array>
#include <utility>
#include <vector>

namespace circuit::storage::detail {

SpeciesMarker species_marker(gameplay::EntityKind kind) noexcept {
    using enum gameplay::EntityKind;
    using Format = CheckpointFormat;
    if (gameplay::equipped_kind(kind))
        return {nullptr, std::uint64_t{1} << (std::to_underlying(gameplay::ground_species(kind)) -
                                              std::to_underlying(contracts::GroundSpecies::horse))};
    if (gameplay::fish_species(kind) != contracts::FishSpecies::none) return {&Format::fish};
    switch (kind) {
    case chicken:
    case cow:
    case sheep:
    case pig: return {&Format::animals};
    case endermite: return {&Format::endermites};
    case zombie: return {&Format::zombies};
    case zombie_villager: return {&Format::infected};
    case drowned: return {&Format::drowned};
    case zombified_piglin: return {&Format::piglins};
    case skeleton:
    case stray:
    case bogged: return {&Format::skeletons};
    case husk:
    case wither_skeleton: return {&Format::husks_and_wither_skeletons};
    case creeper: return {&Format::creepers};
    case spider:
    case cave_spider: return {&Format::spiders};
    case silverfish: return {&Format::silverfish};
    case iron_golem: return {&Format::iron_golems};
    case slime:
    case magma_cube: return {&Format::slimes};
    case enderman: return {&Format::endermen};
    case warden: return {&Format::wardens};
    case blaze: return {&Format::blazes};
    case ghast: return {&Format::ghasts};
    case witch: return {&Format::witches};
    case cat: return {&Format::cats};
    case villager: return {&Format::villagers};
    case breeze: return {&Format::breezes};
    default: return {};
    }
}

bool carries(const gameplay::Entity& body, SharedRecord record) noexcept {
    const bool simple = gameplay::animal_species(body.kind) || body.kind == gameplay::EntityKind::endermite ||
                        body.fish_family() || body.has_ground_body();
    const bool piglin = body.kind == gameplay::EntityKind::zombified_piglin;
    switch (record) {
    case SharedRecord::attacker: return simple || body.undead_family();
    // The other undead keep their names and effects in records of their own.
    case SharedRecord::name:
    case SharedRecord::effects: return simple || piglin;
    case SharedRecord::undead_effects: return body.undead_family() && !piglin;
    case SharedRecord::undead_traits: return body.undead_family();
    case SharedRecord::ground_roam: return body.ground_hunter();
    }
    return false;
}

bool CheckpointFormat::hosts(SharedRecord record) const noexcept {
    // Collect the markers of every species that can carry each record once.
    static const auto table = [] {
        std::array<std::vector<SpeciesMarker>, shared_records> out;
        for (unsigned raw = 1; raw < gameplay::entity_kind_count; ++raw) {
            const gameplay::Entity body(static_cast<gameplay::EntityKind>(raw));
            const auto marker = species_marker(body.kind);
            if (!marker) continue;
            for (std::size_t i = 0; i < shared_records; ++i) {
                if (!carries(body, static_cast<SharedRecord>(i))) continue;
                auto& list = out[i];
                if (marker.equipment && !list.empty() && list.front().equipment) list.front().equipment |= marker.equipment;
                else if (marker.equipment) list.insert(list.begin(), marker);
                else list.push_back(marker);
            }
        }
        return out;
    }();
    for (const auto& marker : table[static_cast<std::size_t>(record)])
        if (marker.in(*this)) return true;
    return false;
}

} // namespace circuit::storage::detail
