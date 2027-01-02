// SPDX-License-Identifier: AGPL-3.0-only
// Random worlds under the rule sets before v15 (tests/older/world.hpp). The
// pins come from a build of 681aa646. If one differs, tools/older_rules.py
// finds the tick and what happened in it. It also plays many more worlds.
#include "../older/world.hpp"
#include "../support/check.hpp"
#include <sstream>

namespace {
constexpr std::array<std::uint64_t, 34> pinned{
    0xe65635076e106bd2, 0x2fa1a1bdaba7faf5, 0x28c4687db64cc6e1, 0x95cff9edebf3870,
    0xfef9195f8343c99b, 0x106a05d184680bc2, 0xf97fd7f4d205d301, 0x2e2d659525360491,
    0x5837c26573a97dee, 0x72e8207997298717, 0x730f41e615f9af1, 0x3f8230c2e71e86b7,
    0xd0dbcddbff75de, 0x276f551b31b9d2a9, 0xf5f80d7c9005f5f5, 0x2c76a9dbdb961ac1,
    0x6e6c6c0cf627f24c, 0x664bd7a5ffb09b3c, 0x4cd93e13c921e4de, 0xa2a038d0b1c27950,
    0xd9fe68989c292a30, 0x5f1535abd8d78f70, 0xf549540a0daa630f, 0xa055e0b28476a531,
    0x49159d834b9a257f, 0xea198f4dda62083d, 0xc1f7bb4df385c381, 0xabdc6c59fa32abb2,
    0xc1610c76589fe862, 0x271d643cfea3e9d3, 0x6b4628a3b78da3ca, 0x66356158a9126855,
    0xd8cd4c80c7e38a6c, 0x56bbfa8c9c2f5dc};

CIRCUIT_TEST("random worlds give the results of the released rule sets") {
    std::string changed;
    for (int n = 0; n < static_cast<int>(pinned.size()); ++n) {
        // Every scene twice, each time with other rules or another version.
        const int scene = n % 17, number = scene * 8 + (scene * 3 + n / 17 * 5) % 8;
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
