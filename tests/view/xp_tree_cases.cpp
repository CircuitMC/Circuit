// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/sessions.hpp"
#include "../support/check.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace {
CIRCUIT_TEST("live player command declarations preserve the experience alias and versioned shared nodes") {
    using namespace circuit;
    using namespace contracts;
    using view::HudCommands;
    using view::local_command_tree;
    using test::require;
    // Full operator packets projected from the observed graphs, retaining
    // original parser flags, node order, shared edges and alias redirects.
    constexpr std::string_view hashes[2][4] = {
        {
            "9cb33b5a89b9473ca0bf69662a4f8aaf362d9611d30735ad8b8fbb248434499b",
            "d0f277a6f036115ff9acee489d60929cb39e2a9974fdb743142be93ccc0ae68b",
            "93ec8aa7d998902a17e5d8bf68533b75c4ea7f37a55c239071107a23bca03997",
            "8a51b426cc5ffd4b6c66b4831b8ae693920e35739bddf37214458a92ffcfc66b"
        },
        {
            "17f6a7ed739e0a107e1dc55b9dbf8f35e4b08f5384e07e59231a2b7198dfd9da",
            "87200d92c3b0cb3226e1506f1ac8ef9af15e7740ab563f8cd7df44fc84e5aa5c",
            "cb93f0b19ce12fb8c965a90364849163ab76ea5c9180a3b6e65a83e15ca463d3",
            "33649ff6098b88f371c0f95301f6aff132370092ae6650a76f160989ee83e3d3"
        }
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(game, rules);
            for (auto difficulty : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{1}}) {
                const auto tree = [&](bool targets, bool enabled) {
                    return local_command_tree(bundle, difficulty, true, targets, true, HudCommands::with_queries, enabled);
                };
                require(tree(false, true) == tree(false, false), "no declaration without live player targets");
                require(tree(true, false) == local_command_tree(bundle, difficulty, true, true, true, HudCommands::with_queries),
                        "existing callers remain unchanged");
                if (rules == identity_rules) {
                    require(tree(true, true) == tree(true, false), "old rules cannot enable the branches");
                } else {
                    const auto variant = (rules == portal_rules ? 2 : 0) + difficulty.has_value();
                    require(storage::sha256_hex(tree(true, true)) == hashes[bundle.protocol == 772][variant],
                            "operator projection with and without difficulty");
                }
            }
        }
    }
}
} // namespace
