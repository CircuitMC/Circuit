// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay::fish {

struct Dimensions {
    float width, height, eyes;
};

// Compute the scale in single precision before widening for collision
// queries. The pufferfish eye height also scales from the full form.
[[nodiscard]] constexpr Dimensions dimensions(EntityKind kind, const FishPayload& body) noexcept {
    switch (kind) {
    case EntityKind::cod: return {.5f, .3f, .195f};
    case EntityKind::salmon: {
        const float scale = body.variant == 0 ? .5f : body.variant == 2 ? 1.5f : 1.f;
        return {.7f * scale, .4f * scale, .26f * scale};
    }
    case EntityKind::tropical_fish: return {.5f, .4f, .26f};
    case EntityKind::pufferfish: {
        const float scale = body.puff == 0 ? .5f : body.puff == 1 ? .7f : 1.f;
        return {.7f * scale, .7f * scale, .455f * scale};
    }
    default: return {};
    }
}

} // namespace circuit::gameplay::fish
