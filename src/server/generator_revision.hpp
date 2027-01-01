// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>

namespace circuit::server {

// How closely a world follows official output. A world keeps the revision it
// was created with, because its saved columns continue into new ones; the
// built-in presets always had at least `official`.
enum class GeneratorRevision : std::int32_t {
    original, // worlds without a saved revision
    official, // tree decorations, dripstone, ore replacement, height anchors and the work of a structure
    revised,  // features inside structure pieces see the pieces of earlier columns; shriekers around a sculk patch; a start beside a ruin or portal
    vegetation, // leaf support across column borders
    placement, // where plants, springs, magma, basalt, deltas and the supports of mineshafts go, and how writes of neighbouring columns meet
    latest = placement
};
// The steps that the assembly of one start may take; a start that needs more
// is left out. Villages of the official packs need more than the first.
constexpr std::size_t structure_allowance(GeneratorRevision revision) noexcept {
    return std::size_t{1} << (revision >= GeneratorRevision::official ? 24 : 20);
}

} // namespace circuit::server
