// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("official advancement definitions, shared grants, rewards, recipe preferences and native restoration") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const bool modern = bundle.protocol == 772;
        const auto jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        const auto& book = *data->recipe_book;
        require(book.journal && book.advancements.size() == (modern ? 1520 : 1481) &&
                book.advancement_ids.size() == book.advancements.size() &&
                book.order.size() == book.advancements.size(), "all advancement names and resolved parents");
        const auto& banner = book.advancements.at(book.advancement_ids.at("minecraft:adventure/voluntary_exile"));
        const auto& pot = book.advancements.at(book.advancement_ids.at("minecraft:adventure/craft_decorated_pot_using_only_sherds"));
        require(banner.display && banner.display->icon.components.added().size() == 4 &&
                pot.display && pot.display->icon.components.added().size() == 1, "display metadata");
        Host h(version, portal_rules, nullptr, 0, true, data);
        h.join();
        h.tick();
        h.tick();
        const auto update = h.packet("update_advancements");
        const auto tab = h.packet("select_advancements_tab");
        (void)h.selected({update});
        h.command("advancement grant @s only story/root");
        h.tick();
        const auto packets = h.selected({update});
        require(packets.size() == 1, "single path update");
        const auto open = protocol::open_packet(packets.front()).value();
        auto r = open.fields;
        require(!r.boolean().value() && r.varint().value() == 3, "root and two levels of descendants");
        const auto select = [&](std::string_view id) {
            h.input(h.play("seen_advancements").varint(0).string(id).take());
            h.tick();
            return h.selected({tab});
        };
        require(select("minecraft:story/root") == std::vector<Bytes>{h.wire.select_advancements_tab("minecraft:story/root")} &&
                select("minecraft:story/root").empty() &&
                select("minecraft:story/mine_stone") == std::vector<Bytes>{h.wire.select_advancements_tab({})}, "tab selection");
        h.command("advancement grant @s only husbandry/balanced_diet apple");
        h.command("advancement grant @s only nether/all_effects");
        h.input(h.play("recipe_book_change_settings").varint(2).boolean(true).boolean(false).take());
        h.tick();
        auto granted = h.engine->player(player).value();
        const auto& profile = granted.knowledge.data();
        require(granted.xp_total == 1000 && profile.settings[4] && !profile.settings[5] &&
                profile.advancements.at("minecraft:husbandry/balanced_diet").size() == 1 &&
                profile.advancements.at("minecraft:husbandry/balanced_diet").contains("apple") &&
                profile.advancements.at("minecraft:nether/all_effects").contains("all_effects"), "partial and complete awards");
        h.command("advancement grant @s only nether/all_effects");
        h.tick();
        require(h.engine->player(player)->xp_total == 1000 &&
                h.engine->player(player)->knowledge == granted.knowledge, "no second payment or retiming");
        const storage::Checkpoint point{version, std::string(portal_rules), 7, h.engine->dump(), {}};
        const auto saved = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        require(saved == point, "journal survives a full independent checkpoint");
        Host next(version, portal_rules, &saved.state, 0, true, data);
        next.join();
        next.tick();
        next.tick();
        require(next.engine->player(player)->xp_total == 1000 &&
                next.engine->player(player)->knowledge == granted.knowledge, "rejoin restores, never pays");
        next.command("advancement revoke @s only nether/all_effects");
        next.tick();
        require(!next.engine->player(player)->knowledge.data().advancements.contains("minecraft:nether/all_effects") &&
                next.engine->player(player)->xp_total == 1000, "revoke keeps experience");
        next.command("advancement grant @s only nether/all_effects");
        next.tick();
        require(next.engine->player(player)->xp_total == 2000, "a new completion pays once");
    }
}

} // namespace
} // namespace circuit::test::avatar
