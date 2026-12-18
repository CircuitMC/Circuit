// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
CIRCUIT_TEST("player command trees retain projected argument types, node order and the tp redirect") {
    // Original operator declarations projected to the supported paths.
    // Each version has four combinations of the difficulty and seed roots.
    constexpr std::string_view hashes[][2] = {
        {"1a7b1bf01c770c91a398d47fc85fcc91492d92212361873c92800428943ed190",
         "004f411a2c76dccc96a8576b574c548565b783a8624f8754dcba7006d702e3cb"},
        {"cf32c861b0d13e5918f7c80f722220d0582ae606199533597cf80240d3aeda44",
         "89203a7bcc87cf655214d918288f2e43a2ec4f513f8318cec21a247b433dc062"},
        {"1ee14c84822a6d36d897065b7b3fc6f8af2fc8217b0de372a49c48e468cff0ec",
         "9f533681ac4d08091ff077aeee347a3374e2e9dd4e37ca05c231f01604c6d48a"},
        {"097c3c7952af1e5cb14b4dcc8550f6f78b1fb04a28e5f32989d430a563a61d57",
         "55dd90c74df41673d313fcabad8b0b16233f8d1c99c045829e06608d7b743ddb"}
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, player_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(game, identity_rules);
        for (unsigned flags = 0; flags < 4; ++flags) {
            const bool seed = flags & 1;
            const std::optional<std::uint8_t> difficulty = flags & 2 ? std::optional<std::uint8_t>{1} : std::nullopt;
            const auto tree = view::local_command_tree(bundle, difficulty, seed, true);
            const auto& portal = **BundleRegistry::select_for_replay(game, portal_rules);
            require(view::local_command_tree(portal, difficulty, seed, true) == tree,
                    "the portal rules retain player syntax for the same release");
            require(storage::sha256_hex(tree) == hashes[flags][bundle.protocol == 772],
                    "complete projection for the release and server options");
            require(view::local_command_tree(legacy, difficulty, seed, true) ==
                    view::local_command_tree(legacy, difficulty, seed), "legacy sessions keep the old declaration");
        }
    }
}

} // namespace circuit::test::avatar
