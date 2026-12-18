// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
CIRCUIT_TEST("score command declarations preserve seven supported leaves in both ordered graphs") {
    // Original operator declarations projected by exact command path.
    // All supported combinations of difficulty, seed and player targets.
    constexpr std::string_view hashes[][2] = {
        {"999f298a96884fdc3da99e3b8cb04bff56b963262b1d1443a617a59e888825fc",
         "3b1c490225858dfb9d02d24dd1c6ae56a98beb6eb8f0307a61b0327ec5316f59"},
        {"c3451bb96a7bea9a5e81f2fe0a5e1f459917046f94b860c69ce4e98feffbf399",
         "cb3633b48664a7d0515cd8787dc134ce4a97fa9376dc66f00fc4b318d1faa4ab"},
        {"a914436564a2a5c647b332c225088a945475805f708db8a54ecbd26e62026ad8",
         "7f444351aad64f277b99fdd77fd44df44465a79f88e61f606c317fd9f98c3683"},
        {"ec1e0ac1c9447ed9ea76e934fc218d3d754af20d8880fc4e738860d45b8f87f4",
         "2b7fd4d49290bc7db574a5138b1ea9f896f60b3001c8de81df524a76f9efb71f"},
        {"eff4ded063b041a6276974f1bf4b55f6e98338f5b3aa828537b26565a32cf3be",
         "cac4c4bec610a5f44a35302d56b6711fa4224f863744e68d49bcbc70f5728958"},
        {"9103c5a01af6a2a703e7b8d657ab2690bff31541f04461655d0a2d5fcd0524d3",
         "cf5076167dd17d76abfd0ef2dec6c22f6e52ca0389ad1e6304e25d20ff7f7ba9"},
        {"5720c37a87e9a51e2116d8ea1050c53d3b413a39599760715864b2c271b01eb7",
         "c52f523892340c5950713c2d1c405fc551151bcf3a97b57a43bcce2b1da53c73"},
        {"dc332d8ac984d2a8a36f873cfa3a28ac49b1847b917210d87530dde4732f11c7",
         "216975f283c2ef30a24b9c2dd1af6964246734a523d0e87572fcbc70ad8ed77b"}
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(game, rules);
            for (unsigned flags = 0; flags < 8; ++flags) {
                const bool seed = flags & 1, targets = flags & 4;
                const std::optional<std::uint8_t> difficulty = flags & 2 ? std::optional<std::uint8_t>{1} : std::nullopt;
                const auto original = view::local_command_tree(bundle, difficulty, seed, targets);
                const auto tree = view::local_command_tree(bundle, difficulty, seed, targets, true);
                require(view::local_command_tree(bundle, difficulty, seed, targets, false) == original,
                        "projection requires explicit opt-in");
                if (rules == portal_rules)
                    require(storage::sha256_hex(tree) == hashes[flags][bundle.protocol == 772],
                            "both declarations keep argument IDs, redirects and shared nodes");
                else
                    require(tree == original, "never present the newer declaration to older histories");
            }
        }
    }
}
} // namespace circuit::test::avatar
