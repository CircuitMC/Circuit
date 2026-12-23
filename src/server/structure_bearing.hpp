// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cmath>

namespace circuit::server::jigsaw {
// The serialized bearing is signed. Opposite but equivalent turns can
// retain different signs across the half-turn boundary.
inline float bearing(float input, unsigned quarter) {
    const float base = std::fmod(input, 360.f);
    const float shift = base >= 180.f ? -360.f : base < -180.f ? 360.f : 0.f;
    const float turned = (base + shift) + 90.f * quarter;
    return std::fmod(turned + shift, 360.f);
}
} // namespace circuit::server::jigsaw
