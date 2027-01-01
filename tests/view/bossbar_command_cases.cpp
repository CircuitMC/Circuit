// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/bossbar.hpp"
#include "../support/check.hpp"
#include <array>

namespace circuit::test {
namespace {
using contracts::BossColor;
using contracts::BossOverlay;
using contracts::BossTitle;
using contracts::PlayerKey;
using gameplay::BossBar;
using gameplay::BossBars;
using Write = contracts::BossMutation;
using protocol::nbt::Tag;
using server::Wire;
using namespace std::string_view_literals;

constexpr PlayerKey alice{3, 2}, bob{1, 6}, cory{4, 1};
constexpr server::CommandPlayer both[]{{alice, "Alice", {10, 20, 30}, 1}, {bob, "Bob", {11, 20, 30}, 0}};
constexpr protocol::Uuid display{0x1304517, 0xaabbccdd};
constexpr std::string_view label = "lane:meter"sv;

CIRCUIT_TEST("boss writes validate authority before arguments and own their resolved account ids") {
    for (int protocol : {769, 772}) {
        const auto parse = [&](std::string_view command) { return view::boss_write(true, protocol, command, alice, both); };
        for (auto command : {"bossbar", "bossbar remove x", R"(bossbar add a "text")", "bossbar set a players @"}) {
            auto denied = view::boss_write(false, protocol, command, alice, {});
            require(!denied && denied.error().cursor == 0 && denied.error().reason.find("translate") &&
                    denied.error().reason.find("translate")->text() == "command.unknown.command",
                    "disabled command fails at its root");
        }
        const auto add = parse(R"(bossbar add meter {"text":"Two   words","color":"red","bold":true,"italic":false})");
        require(add && add->id == "minecraft:meter" && std::get<Write::Create>(add->write).name ==
                BossTitle{"Two   words", "red", BossTitle::bold | BossTitle::italic, BossTitle::bold},
                "literal text, unquoted resource and explicit false");
        auto roster = std::to_array(both);
        const auto all = view::boss_write(true, protocol, "bossbar set lane:meter players @a", alice, roster);
        roster[0].key = cory;
        require(all && all->id == label && std::get<Write::Players>(all->write).members ==
                std::vector<PlayerKey>{bob, alice}, "canonical owned ids independent of roster order");
        for (auto command : {"bossbar set meter players bOB", "bossbar set meter players @a[name=Bob,limit=1]",
                             "bossbar set meter players @a[name=Bob]"}) {
            auto match = parse(command);
            require(match && std::get<Write::Players>(match->write).members == std::vector<PlayerKey>{bob},
                    "shared single-player selector and exact target");
        }
        require(std::get<Write::Players>(parse("bossbar set meter players @s")->write).members ==
                std::vector<PlayerKey>{alice}, "source account");
        require(std::get<Write::Players>(parse("bossbar set meter players")->write).members.empty(),
                "empty set has no target");
        require(parse("bossbar set meter name Plain").has_value() == (protocol == 772), "version-specific names");
        for (auto bad : {"bossbar set meter players @a[name=Bob,limit=0]", "bossbar set meter players Missing",
                         "bossbar set meter players Alice Bob", "bossbar set meter players ",
                         "bossbar remove meter extra", "bossbar add not:valid:here x",
                         "bossbar set meter value -1", "bossbar set meter max 0", "bossbar set meter value 2147483648",
                         "bossbar set meter value 1.0", "bossbar set meter style notched_8", "bossbar set meter visible YES",
                         "bossbar set meter color cyan", "bossbar set meter name {}", "bossbar set meter name",
                         R"(bossbar add meter "x" trailing)"})
            require(!parse(bad), bad);
        require(parse(R"(bossbar set meter name ["A","B"])").has_value(), "a name of two parts");
        std::vector<server::CommandPlayer> too_many(contracts::max_boss_players + 1, both[0]);
        require(!view::boss_write(true, protocol, "bossbar set meter players @a", alice, too_many) &&
                !parse("bossbar add meter \"" + std::string(1024, 'm') + "\""), "no truncated operation");
    }
}

CIRCUIT_TEST("boss audiences retain selector order for feedback and canonical keys for persistent membership") {
    for (int protocol : {769, 772}) {
        std::vector<PlayerKey> order;
        auto roster = std::to_array(both);
        const auto write = [&](std::string_view selector) {
            return view::boss_write(true, protocol, "bossbar set meter players " + std::string(selector),
                                    alice, roster, nullptr, &order);
        };
        for (auto group : {"@a", "@a[distance=..1]", "@p[limit=2]", "@e[type=player]"}) {
            const auto parsed = write(group);
            require(parsed && std::get<Write::Players>(parsed->write).members == std::vector<PlayerKey>{bob, alice} &&
                    order == std::vector<PlayerKey>{alice, bob}, group);
        }
        const auto ranked = write("@a[sort=furthest,limit=2]");
        require(ranked && std::get<Write::Players>(ranked->write).members == std::vector<PlayerKey>{bob, alice} &&
                order == std::vector<PlayerKey>{bob, alice}, "farthest name is first in the confirmation");
        require(write("@n[type=player]") && order == std::vector<PlayerKey>{alice}, "nearest typed entity");
        require(write("@a[name=!Alice]") && order == std::vector<PlayerKey>{bob}, "exclude a matching account");
        const auto none = write("@a[name=bob]");
        require(none && order.empty() && std::get<Write::Players>(none->write).members.empty(),
                "selector names use exact case and an empty result is a clearing write");
        const auto failure = write("@a[limit=0]");
        require(!failure && failure.error().cursor == std::string_view("bossbar set meter players @a[limit=").size() &&
                failure.error().reason.find("translate")->text() == "argument.entity.options.limit.toosmall",
                "a nonpositive limit points to the numeric value");
        roster[1].positioned = false;
        require(write("@a") && !order.empty() && !write("@a[distance=..1]") && order.empty() &&
                !write("@a[level=0]") && !write("@a[scores={Count=1}]") && !write("@r"),
                "an unresolved or unsupported filter is never a clearing mutation");
        roster[1].positioned = true;
        roster[1].xp_level = 4;
        roster[0].xp_level = 8;
        require(write("@a[level=..4]") && order == std::vector<PlayerKey>{bob}, "published level predicate");
    }
}

CIRCUIT_TEST("boss projection delivers only a visible transition for each committed operation") {
    for (int protocol : {769, 772}) {
        const Wire wire(protocol, {});
        BossBars bars;
        const auto step = [&](std::string_view command) {
            const auto parsed = view::boss_write(true, protocol, command, alice, both);
            require(parsed.has_value(), command);
            const auto prior = bars.find(label);
            const auto before = prior ? std::optional{*prior} : std::nullopt;
            require(bars.apply(*parsed).has_value(), command);
            return view::boss_changes(wire, display, before ? &*before : nullptr, bars.find(label));
        };
        const auto one = [&](std::string_view command, PlayerKey target, const protocol::Bytes& payload) {
            const auto delivery = step(command);
            require(delivery.size() == 1 && delivery.front().recipients == std::vector{target} &&
                    delivery.front().packet == payload, command);
        };
        require(step(R"(bossbar add lane:meter "Meter")").empty(), "unassigned bar");
        one("bossbar set lane:meter players Bob", bob,
            wire.boss_add(display, Tag::string("Meter"), 0, Wire::BossColor::white, Wire::BossOverlay::progress, {}));
        one("bossbar set lane:meter value 25", bob, wire.boss_progress(display, 0.25f));
        one("bossbar set lane:meter max 50", bob, wire.boss_progress(display, 0.5f));
        one("bossbar set lane:meter visible false", bob, wire.boss_remove(display));
        require(step("bossbar set lane:meter value 35").empty() && step("bossbar set lane:meter style notched_12").empty() &&
                step("bossbar set lane:meter color purple").empty() && step(R"(bossbar set lane:meter name "New")").empty(),
                "hidden edits are silent");
        one("bossbar set lane:meter visible true", bob,
            wire.boss_add(display, Tag::string("New"), 0.7f, Wire::BossColor::purple, Wire::BossOverlay::notched_12, {}));
        one("bossbar set lane:meter value 70", bob, wire.boss_progress(display, 1));
        require(step("bossbar set lane:meter max 51").empty(), "unchanged visible progress");
        one("bossbar set lane:meter players @a", alice,
            wire.boss_add(display, Tag::string("New"), 1, Wire::BossColor::purple, Wire::BossOverlay::notched_12, {}));
        const auto all = step("bossbar set lane:meter style notched_20");
        require(all.size() == 1 && all.front().recipients == std::vector{bob, alice} &&
                all.front().packet == wire.boss_style(display, Wire::BossColor::purple, Wire::BossOverlay::notched_20),
                "one shared payload for retained recipients");
        one("bossbar set lane:meter players @s", bob, wire.boss_remove(display));
        one("bossbar remove lane:meter", alice, wire.boss_remove(display));
    }
}

CIRCUIT_TEST("boss confirmations use the text palette while the bar retains its display color") {
    constexpr std::string_view expected[]{"red", "blue", "dark_red", "green", "yellow", "dark_blue", "white"};
    for (int version : {769, 772}) {
        for (std::size_t n = 0; n < std::size(expected); ++n) {
            gameplay::BossBar bar;
            bar.name.text = "Meter";
            bar.color = static_cast<BossColor>(n);
            const Write update{std::string(label), Write::Color{bar.color}};
            const auto response = view::boss_success(update, bar, version == 772);
            require(response.keys() == std::vector<std::string>{"with", "translate"} &&
                    response.find("translate")->text() == "commands.bossbar.set.color.success",
                    "the first argument precedes the translation key");
            const auto& name = response.find("with")->items().at(0);
            require(name.find("color")->text() == expected[n] &&
                    name.find("insertion")->text() == label &&
                    name.find(version == 772 ? "hover_event" : "hoverEvent"), "interactive bar label");
        }
    }
}

CIRCUIT_TEST("boss rejoin uses account membership and only committed visible state") {
    for (int protocol : {769, 772}) {
        const Wire wire(protocol, {});
        BossBar bar{{"Saved"}, 7, 19, BossColor::yellow, BossOverlay::notched_10};
        bar.players = {bob, alice};
        const BossBars::Image image{{{std::string(label), bar}}};
        BossBars bars;
        require(bars.restore(image).has_value(), "validated restore");
        const auto& stored = *bars.find(label);
        constexpr protocol::Uuid second{1, 2};
        require(view::boss_join(wire, second, stored, alice) ==
                wire.boss_add(second, Tag::string("Saved"), 7.f / 19.f,
                              Wire::BossColor::yellow, Wire::BossOverlay::notched_10, {}),
                "rejoin receives one complete state with the current display identity");
        require(!view::boss_join(wire, second, stored, cory), "non-member");
        auto changed = stored;
        changed.players = {alice, cory};
        changed.create_fog = true;
        const auto delta = view::boss_changes(wire, second, &stored, &changed);
        require(delta.size() == 3 && delta[0].recipients == std::vector{bob} &&
                delta[0].packet == wire.boss_remove(second) && delta[1].recipients == std::vector{cory} &&
                delta[1].packet == view::boss_join(wire, second, changed, cory) &&
                delta[2].recipients == std::vector{alice} && delta[2].packet == wire.boss_flags(second, {false, false, true}),
                "disjoint add, remove and retained sets");
        changed.visible = false;
        require(!view::boss_join(wire, display, changed, alice) &&
                view::boss_changes(wire, display, &changed, &changed).empty(), "no hidden resync");
    }
}
} // namespace
} // namespace circuit::test
