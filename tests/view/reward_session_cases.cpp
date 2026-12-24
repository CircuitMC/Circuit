// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/density_pack.hpp"
#include "../../src/view/command_help.hpp"

namespace circuit::test::avatar {
namespace {
std::shared_ptr<const server::ServerData> reward_pack(const VersionBundle& bundle) {
    DensityPack pack;
    std::erase_if(pack.files, [](const auto& part) { return part.first != "pack.mcmeta"; });
    pack.files["data/lab/loot_table/gift.json"] = R"({"type":"generic","pools":[{"rolls":1,"entries":[
      {"type":"item","name":"apple","functions":[{"function":"set_count","count":3}]}]}]})";
    pack.files["data/lab/advancement/welcome.json"] = R"({"criteria":{"here":{"trigger":"minecraft:tick"}},
      "rewards":{"experience":5,"loot":["lab:gift"],"function":"lab:welcome"}})";
    pack.files["data/lab/function/welcome.mcfunction"] = "setblock 2 0 2 stone\n";
    pack.save();
    auto loaded = server::load_server_data(bundle, {{}, {pack.root}});
    require(loaded.has_value(), loaded ? "" : loaded.error());
    return std::make_shared<const server::ServerData>(std::move(*loaded));
}

unsigned apples(Host& h) {
    const auto inv = h.engine->player(player);
    require(inv.has_value(), "joined inventory");
    unsigned count{};
    for (const auto& s : inv->slots) if (s.item == items::apple) count += s.count;
    return count;
}

CIRCUIT_TEST("pack rewards run once with player commands disabled and do not grant function access") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto data = reward_pack(b);
        Host h(version, portal_rules, nullptr, 0, false, data);
        h.join();
        for (int i = 0; i < 5; ++i) h.tick();
        const auto block = h.engine->block(level, {2, 0, 2});
        require(block && block->is(BlockType::stone), "configured reward function");
        require(apples(h) == 3 && h.engine->player(player)->xp_total == 5, "one payment");
        h.command("loot give @s loot lab:gift");
        h.command("setblock 2 0 2 air");
        h.tick();
        require(apples(h) == 3 && h.engine->block(level, {2, 0, 2}) == block, "ordinary player remains restricted");
        const auto world = h.engine->dump();
        Host next(version, portal_rules, &world, 0, false, data);
        next.join();
        for (int i = 0; i < 4; ++i) next.tick();
        require(apples(next) == 3 && next.engine->player(player)->xp_total == 5, "restart does not pay again");
    }
}

CIRCUIT_TEST("loot give reports one accepted stack, missing keys leave the inventory unchanged") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto data = reward_pack(b);
        const auto menu = view::operator_menu(b, 2, true, false, {.loot = true});
        require(menu.help && view::loot_command_enabled(*menu.help), "v15 local command");
        Host h(version, portal_rules, nullptr, 0, true, data, false, 2, false,
               runtime::server_engine_factory(), std::numeric_limits<std::size_t>::max(),
               view::ChunkProjection::current, menu.help);
        h.join();
        for (int i = 0; i < 4; ++i) h.tick();
        require(apples(h) == 3, "initial reward");
        const auto chat = h.packet("system_chat");
        (void)h.selected({chat});
        h.command("loot give @s loot lab:gift");
        h.tick();
        require(apples(h) == 6 && !h.selected({chat}).empty(), "grant and feedback");
        h.command("loot give @s loot lab:missing");
        h.tick();
        require(apples(h) == 6 && !h.selected({chat}).empty(), "no substitution");
        h.command("advancement revoke @s only lab:welcome");
        h.tick();
        h.tick();
        require(apples(h) == 9 && h.engine->player(player)->xp_total == 10, "revocation permits a fresh completion");
    }
}
} // namespace
} // namespace circuit::test::avatar
