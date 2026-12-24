// SPDX-License-Identifier: AGPL-3.0-only
#include "fish_spawn.hpp"
#include "internal.hpp"
#include <array>
#include <bit>

namespace circuit::gameplay::detail {
namespace {
// These 22 common patterns recur in both 384-actor samples. Their
// order here is numeric. The sampled frequencies and local seed do
// not prescribe the sequence of variants in an external world.
constexpr std::array<std::int32_t, 22> common{
    65536, 459008, 917504, 918273, 918529, 16778497, 50660352, 50726144,
    67108865, 67110144, 67371009, 67699456, 67764993, 101253888, 117441025,
    117441793, 117506305, 117899265, 118161664, 185008129, 234882305, 235340288
};
}

std::int32_t sample_fish_variant(EntityKind kind, std::int32_t fixed, std::uint32_t mask, LevelRandom& random) noexcept {
    if (!mask) return fixed;
    if (kind == EntityKind::salmon) {
        // Relative weights fitted to the small, medium and large
        // counts observed in both release samples.
        const int roll = random.next_int(19);
        return roll < 6 ? 0 : roll < 16 ? 1 : 2;
    }
    if (kind != EntityKind::tropical_fish) return fixed;
    std::int32_t variant{};
    if (random.next_float() < .9f) {
        variant = common[random.next_int(static_cast<int>(common.size()))];
    } else {
        variant = random.next_int(2);
        variant |= random.next_int(6) << 8;
        variant |= random.next_int(16) << 16;
        variant |= random.next_int(16) << 24;
    }
    return std::bit_cast<std::int32_t>((static_cast<std::uint32_t>(variant) & mask) |
                                       (static_cast<std::uint32_t>(fixed) & ~mask));
}

void prepare_fish(RuleContext& ctx, Entity& body, std::uint32_t mask) {
    LevelRandom random(ctx.random_draws([](auto& r) { return r.next_long(); }));
    auto& fish = body.fish();
    const auto first = random.next_double();
    fish.follow_bonus = (first - random.next_double()) * .11485;
    fish.left_handed = random.next_float() < .05f;
    fish.variant = sample_fish_variant(body.kind, fish.variant, mask, random);
    fish.zero_chances = ctx.bundle().protocol == 769 && !fish.from_bucket;
    keep_random(body, random);
}
} // namespace circuit::gameplay::detail
