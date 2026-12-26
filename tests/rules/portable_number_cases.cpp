// SPDX-License-Identifier: AGPL-3.0-only
// Results that must not depend on the compiler, its library or the processor.
#include "../../src/gameplay/internal.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/rng.hpp>

namespace {
using namespace circuit::gameplay;
using circuit::test::require;

CIRCUIT_TEST("a text gives the same seed on every platform") {
    require(text_seed("") == 0x553E93901E462A6EULL && text_seed("a") == 0x454DDEE488C1ED6BULL, "short texts");
    require(text_seed("minecraft:iron_ingot_from_smelting_iron_ore") == 0x6BBF761438735D27ULL, "a recipe id");
    require(text_seed("\xff\x80 bytes above 127") == 0xFB7EBDC5437DCE59ULL, "bytes count without a sign");
    static_assert(text_seed("12345678") != text_seed("12345679"));
}

CIRCUIT_TEST("the experience of a furnace stays within an award for any recipe a pack can hold") {
    using detail::cooked_points;
    using Points = std::pair<std::int32_t, float>;
    require(cooked_points(64, 0.5f) == Points{32, 0.0f} && cooked_points(1, 0.25f) == Points{0, 0.25f}, "ordinary recipes");
    constexpr float most = std::numeric_limits<float>::max(), none = std::numeric_limits<float>::quiet_NaN();
    require(cooked_points(32767, 65536.f) == Points{2147418112, 0.0f}, "the last amount below the limit");
    for (const auto& [count, each] : {std::pair{32768, 65536.f}, std::pair{1, 3e9f}, std::pair{INT32_MAX, most}})
        require(cooked_points(count, each) == Points{INT32_MAX, 0.0f}, "a larger one gives the most");
    for (const auto& [count, each] : {std::pair{5, -1.f}, std::pair{INT32_MAX, -most}, std::pair{0, 1.f}, std::pair{1, none}})
        require(cooked_points(count, each) == Points{}, "nothing");
}
} // namespace
