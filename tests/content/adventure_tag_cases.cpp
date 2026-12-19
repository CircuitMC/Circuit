// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/adventure.hpp>
#include <circuit/protocol/codec.hpp>
#include <filesystem>
#include <fstream>

namespace {
using namespace circuit;
using test::require;

CIRCUIT_TEST("adventure block permissions bind nested tags to the loaded stack and release") {
    auto name = (std::filesystem::temp_directory_path() / "circuit-adventure-XXXXXX").string();
    require(::mkdtemp(name.data()) != nullptr, "create pack fixture");
    const std::filesystem::path root{name};
    const auto file = [&](std::filesystem::path rel, std::string_view content) {
        std::filesystem::create_directories((root / rel).parent_path());
        std::ofstream(root / rel) << content;
    };
    for (const auto pack : {"base", "top"})
        file(std::filesystem::path(pack) / "pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})");
    file("base/data/demo/tags/block/test.json", R"({"values":["glass"]})");
    file("base/data/demo/tags/block/mined.json", R"({"values":["stone","lever"]})");
    file("top/data/demo/tags/block/test.json", R"({"replace":true,"values":["lever","#demo:mined","stone"]})");
    file("base/data/demo/tags/item/test.json", R"({"values":["glass"]})");
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto base = server::load_server_data(bundle, {{}, {root / "base"}});
        const auto over = server::load_server_data(bundle, {{}, {root / "base", root / "top"}});
        require(base && over && base->game && over->game && base->fingerprint() != over->fingerprint(), "two valid stacks");
        protocol::Writer w;
        w.varint(1).u8(1).varint(0).string("demo:test").u8(0).u8(0);
        if (bundle.protocol == 769) w.u8(1);
        else w.varint(0).varint(0);
        const auto patch = contracts::ComponentPatch::make(bundle.protocol, {{12, w.bytes()}}, {}, {});
        const contracts::ItemStack tool{gameplay::items::diamond_pickaxe, 1, 0, patch};
        const auto accepts = [&](const server::ServerData& data, gameplay::BlockState state) {
            return gameplay::adventure::can_break(bundle, tool, state, data.game.get());
        };
        require(accepts(*base, gameplay::blocks::glass()) && !accepts(*base, gameplay::blocks::stone()) &&
                !accepts(*over, gameplay::blocks::glass()) && accepts(*over, gameplay::blocks::stone()) &&
                accepts(*over, gameplay::blocks::lever(true)) && over->game->block_tags.at("demo:test").size() == 2,
                "replacement uses resolved block members, independent of item tags and wire order");
    }
    std::filesystem::remove_all(root);
}

} // namespace
