// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
CIRCUIT_TEST("authorized HUD declarations preserve both original graphs and omit unhandled suggestions") {
    // Operator packets restricted to the supported leaves, in their original node order.
    // Bits select seed, difficulty, target commands and active v15 score commands.
    constexpr std::string_view hashes[][2] = {
        {"eefcb48b4681454aab71edb12cb61b3b009f760c5c2b2a47d6af6656267cded8",
         "959cc1cd7bd132e1b5280de5c37e13c16d1b9bd6dddbbf290abec5353b82a427"},
        {"da7ca5280dd628be3c09b10278dc0c4806f5cbd3d9c3c220535d2010a417ade5",
         "acf31c54c106b7fc77fcbdc8e86a31b97f54b7c5dfa6726ea1ddde59e3198333"},
        {"4d24287d37a2274bb50ef99aa0136a68c104273f94c497b02c12ce5cc9246cbd",
         "28dd1d97b3c7eca3a884676847dca12bce37e85f084463201dd568048ffc5de3"},
        {"1e28cc41ad67b8ebd6803ad1906af7200ddf3dbdcbeca4f75a0343e238a39f58",
         "6d24cb776636a4b25a578c75bf56b23bd067fd60c66dff8a682b554284037875"},
        {"c0afbf72bf269ca8250668cd10acc829f2d3e488d07ad8f499301794c0018cd2",
         "4800e4427b88d71267577ad4bb6f70282ed5b4d5e81afe167e1ff759a25ab89f"},
        {"27e32833a2aa98f99fd437f5ba40921e9c65979a22f5dc5a70a9bece6e8a085a",
         "2fe54a1e3c96f4d80a1e70ace33d4ff36c3c00214524572dad93d0c3f509e7ff"},
        {"0c0584c0728133ec3aa639fa4977be3ec86c3a7d39730bbb961268dc50bdc779",
         "d6446762cc2d61f5a3caa63327c8c64e570320ac7e349b52dd141bf2abbc6957"},
        {"925f57e38228d6398a4e7e754aa25165fd01c1fdaf114b5bf5e1310d0b34fab8",
         "85c8d2999584667fae78ee82e2a10686a149569094bf9e0a087b9fbbbebbdb78"},
        {"6cf5d4555f2084728701f28853d86ea4551272c92e87665d8ff6004d199308a4",
         "916590a07bb1f120b567c02079554ce0000e0ec933a42b47f845e6fc5f4cee60"},
        {"de9cbd1e6806e66243defd55f6254a98e92f31b7a5c4131f7c40877c269339e9",
         "4a5abef9ab6866a32670306ddda64d5924afc7f04b2abf6257482203f29c302b"},
        {"86251d9cbc992e9a83a37948ce8ef81b345f24e54643d12f7cf825cfe99a07d3",
         "d164e6d5d1f0b15c993240f712da4d52d3fc33515e9c01ae7962b1cc4322cbd7"},
        {"55b4f7964d77091579cb15253ee6b6d40daa212d590727ae6bc41579c772cfd0",
         "21a13fa7af5b9ffa79f92a340ba2d23bf59bdf3251f2fa245088ef68ecab1fc0"},
        {"51d6dc9acb5c0d5b89b763d7cdce2478762731e0fb312039643e75d75e3aecd4",
         "ae6f68242048f2e36c8d11804cd95118469d0b5d153ad040b88f62b20fa9e59c"},
        {"4cb8f5fc804c0b8870bb1de51c0e6284f6e00d7a71b3dfb7e7322c9e6cdcf4a8",
         "bdf4a44eabcefcb80d1c5373972b9dd9f97e2fe2af1e29f6c97c749b1a55ce7c"},
        {"e2282cb4875be41d8a8a06dc508ee7a92e9c3439e47a9c5dacce958039ff92ec",
         "58ea22bac0aae09141e3ad76ae6f423978dd36ce64681430267a10f36db3aaa7"},
        {"0112351e80c741f4eaeef217a796b7540bfb62a3a92213d5a0a5db7ecce422b5",
         "a6892ee2b00cc4bc4ad4bf22c92791ccce0884d53b9cd6e27c1dd7806942dd17"},
    };
    constexpr std::string_view with_completions[][2] = {
        {"aa62bd32dbd0cfb93424f14d0bf4ca3e77b5af80f351745fcfb61a6791ae6d82",
         "69f1806dafcdc902580694adbe5ebf11f512bd5e25f0d26cb5260bf3a69b22bc"},
        {"54556ff4221fc1e03032d36e3a0d33c6bbcc8557ba01dbae01cf7f5657e87948",
         "49bf8c3a64991216302b021a676c0dd104a2d59f9ece537d7a2ed7af89fe5da4"},
        {"bd963149bacd6cc867b03d26b40170d59de010c8936e48bb75385d7da8c584da",
         "c1bc8fad8e5a0173759d3108efaa895127746deed1c3a115c684f9f7808ef2d2"},
        {"b66054c0181f110701da6b33e28ebab8b6bbfc2e681ce9298dd6ef62e8ad1d4a",
         "f1d4b04a29fbe9b0febaa5f1754c101b9452977f112ecafac663962634def099"},
        {"0f6a33f31dddc9f192f621454c1126571ebed3bfae7781598088fb7a1aba1d55",
         "2c16f5c2097b018cbe6bf920d93d423f2b11977c014c389f39fdb9491a043f51"},
        {"7218b1fdcff7afba623d00faae6f34cfc41de7d189afc52053cbb88183c994c3",
         "3fd4693a62d106f375eb825c57f91e082da6162c32ae698fcd260ec126c70f65"},
        {"aa676622e5d8042ae81853fcf17cc649bd96fb1447e0cabb18a8ae0cbf69ddb8",
         "b67596b24a22d5571b588fbf1b0ab6932482a09870f15ef0516f3f7cd5049b44"},
        {"0c859a688f9a7c211ade5e8e3b8127643f8379d810d03388d1ac2e2820de4096",
         "f4137061ee09d864a268285a9e240722887f7b9c150b8c3c27decca528abcf83"},
    };
    constexpr std::string_view with_queries[][2] = {
        {"16a3bb76595daf5381aec488efd319a3092ea8da32d2dcdb27f97735f5f25c84",
         "94cc9938f09829d38bb1f534a2145a9e35cf0fe5be7750080f271ea1ea70b0eb"},
        {"8c4a253d7ae550e2d14285df3ef6512edb39260f96dc969c48650fa4a46856ce",
         "cb7170286c525685b4d2547a6ad4fb7c9250e48ff1e3f3de52e4ea734fa55b4e"},
        {"90436c9592dba5416df19e16bbd624c7828b985991facc74efb56af4c8b38a74",
         "e2d61b91f034d9756942f96fa9bb9dbc08b003219b29e6f5fea247bb402b0e76"},
        {"c7af3cae0399b62204712ab73250e9d1e064a4a90ae80735f0b4c07e1e3a4c7c",
         "d6b6edd58cebba35e927d676d55a7c98fd7501c1bc3fa3dccf8220e37b20a8e4"},
        {"4e66de22bda1b76a2e86702520c7d8d5f150fb16a1c60bded612903029cc550c",
         "0e0bc3f04581016721466fd10d3d4a2261b625a2d8441cd68420e9f84af689b8"},
        {"b8fab6e60a64b3df64e3bf5166d55b3ed328f16d194298036af272ef8f2e1e46",
         "cbe97b1b5c3cf217e60f6be52b5074b336224807b61ce3f8e8ca0ef0df9998c4"},
        {"8861b041ea820c6acf287b773c9dc3e330fafc81c88150260c00e64b92d87655",
         "7f5b212384c9eae73fb03348c0fe5adcfb49078824baa3bda6a189646711a800"},
        {"27c3edecce67fbf86bc9bf060c319ec02605e946a549a2aea1e461a73e5be243",
         "5dfc973a4035bb58ef3ab6f81f74c28ba53f8d5d8c424fa000a1084e1bdc1751"},
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(game, rules);
            for (unsigned flags = 0; flags < 16; ++flags) {
                const bool seed = flags & 1, targets = flags & 4, scores = flags & 8;
                const std::optional<std::uint8_t> difficulty = flags & 2 ? std::optional<std::uint8_t>{1} : std::nullopt;
                const auto old = view::local_command_tree(bundle, difficulty, seed, targets, scores);
                require(old == view::local_command_tree(bundle, difficulty, seed, targets, scores, view::HudCommands::disabled),
                        "existing callers keep the exact graph");
                const auto tree = view::local_command_tree(bundle, difficulty, seed, targets, scores, view::HudCommands::basic);
                if (rules == identity_rules)
                    require(tree == old, "older configurations have no HUD entry points");
                else
                    require(storage::sha256_hex(tree) == hashes[rules == portal_rules ? flags : flags & 7][bundle.protocol == 772],
                            "component parser, player targets, timing arguments and shared declarations");
                const auto live = view::local_command_tree(bundle, difficulty, seed, targets, scores,
                                                           view::HudCommands::with_completions);
                if (rules == portal_rules && scores)
                    require(storage::sha256_hex(live) == with_completions[flags & 7][bundle.protocol == 772],
                            "server suggestion providers on existing ids and all supported bar arguments");
                else require(live == tree, "no dynamic boss arguments on old configurations");
                const auto queries = view::local_command_tree(bundle, difficulty, seed, targets, scores,
                                                              view::HudCommands::with_queries);
                if (rules == portal_rules && scores)
                    require(storage::sha256_hex(queries) == with_queries[flags & 7][bundle.protocol == 772],
                            "complete list and get branches with the original shared literals");
                else require(queries == live, "older rules and configurations keep their declarations");
            }
        }
    }
}
} // namespace circuit::test::avatar
