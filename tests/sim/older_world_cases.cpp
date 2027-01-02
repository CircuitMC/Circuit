// SPDX-License-Identifier: AGPL-3.0-only
// Random worlds under the rule sets before v15 (tests/older/world.hpp). The
// pins come from a build of 681aa646. If one differs, tools/older_rules.py
// finds the tick and what happened in it. It also plays many more worlds.
#include "../older/world.hpp"
#include "../support/check.hpp"
#include <sstream>

namespace {
constexpr std::array<std::uint64_t, 32> pinned{
    0x57ec3a2e3c98af0c, 0x8b1e7393e0ee2fc0, 0x23a762fb12988260, 0xf5bbf688ecec7c69,
    0x5d6d80f2fdaa4786, 0xd3e659db2168fe58, 0xa47efe1b3be38e80, 0x9997ccd22ad39603,
    0x33974ace0fe35b35, 0xf93f763689a81a41, 0x452aef54e0b01197, 0x1bb181add58baf16,
    0xffaaed4249e2590c, 0x627f7e4767377ba2, 0xb0c75c9b1ad25f82, 0x6a9bc681bf79f31d,
    0xf592f2c73fd14019, 0x16daadcccef0d181, 0x80019e9f0adb97f4, 0x40ee799803f3c6f5,
    0x65104780564e0fe9, 0xbb1418a43d85087d, 0x41bef82d6222a863, 0x2afadc574da3cfba,
    0x639c678b0ccbe02b, 0x49d15d9d01516d57, 0x47de3f7fafd67d01, 0xd44156de7d26bc8f,
    0x8a1ff3e0c82fa730, 0x3aa8f8110fd2ce23, 0x3058fbfe61134f98, 0xbc03115435d7692d};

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
