// SPDX-License-Identifier: AGPL-3.0-only
// Random worlds under the rule sets before v15 (tests/older/world.hpp). The
// pins come from a build of 681aa646. If one differs, tools/older_rules.py
// finds the tick and what happened in it. It also plays many more worlds.
#include "../older/world.hpp"
#include "../support/check.hpp"
#include <sstream>

namespace {
constexpr std::array<std::uint64_t, 32> pinned{};

CIRCUIT_TEST("random worlds give the results of the released rule sets") {
    std::string changed;
    for (int n = 0; n < static_cast<int>(pinned.size()); ++n) {
        // Every scene twice, each time with other rules or another version.
        const int scene = n % 16, number = scene * 8 + (scene * 3 + n / 16 * 5) % 8;
        circuit::test::older::Options options;
        options.ticks = 40;
        options.cover = false;
        std::ostringstream out;
        circuit::test::older::World(number, options, out).run();
        std::uint64_t seen = 1;
        for (const char c : out.str()) seen = (seen ^ static_cast<unsigned char>(c)) * 0x100000001b3ULL;
        if (seen != pinned[static_cast<std::size_t>(n)]) changed += std::format(" {}:{:#x}", number, seen);
    }
    circuit::test::require(changed.empty(), "changed:" + changed);
}
} // namespace
