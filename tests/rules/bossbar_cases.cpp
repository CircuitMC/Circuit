// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/bossbar.hpp>
#include <limits>

namespace circuit::test {
namespace {
using contracts::BossColor;
using contracts::BossOverlay;
using contracts::BossTitle;
using contracts::PlayerKey;
using gameplay::BossBars;
using gameplay::BossError;
using Write = contracts::BossMutation;

CIRCUIT_TEST("boss bars retain raw values while progress and recipient visibility change") {
    BossBars bars;
    const std::string key = "local:meter";
    constexpr PlayerKey a{1, 2}, b{1, 3};
    const auto apply = [&](auto value) { require(bars.apply({key, std::move(value)}).has_value(), "accepted write"); };
    apply(Write::Create{{"Meter"}});
    const auto* bar = bars.find(key);
    require(bar && bar->visible && bar->value == 0 && bar->maximum == 100 &&
            bar->color == BossColor::white && bar->overlay == BossOverlay::progress &&
            !bar->shown_to(a) && !bar->darken_screen && !bar->play_music && !bar->create_fog, "defaults");
    apply(Write::Players{{a, b}});
    apply(Write::Value{25});
    require(bar->shown_to(a) && bar->shown_to(b) && bar->progress() == 0.25f, "initial progress");
    apply(Write::Maximum{50});
    require(bar->progress() == 0.5f, "changed denominator");
    apply(Write::Visible{false});
    apply(Write::Value{70});
    apply(Write::Color{BossColor::yellow});
    apply(Write::Overlay{BossOverlay::notched_10});
    apply(Write::Rename{{"Power", "red", BossTitle::bold | BossTitle::italic, BossTitle::bold}});
    require(bar->progress() == 1 && bar->value == 70 && !bar->shown_to(a) && bars.memberships() == 2,
            "hidden edits retain excess value and account membership");
    apply(Write::Maximum{100});
    apply(Write::Visible{true});
    require(bar->progress() == 0.7f && bar->shown_to(a) && bar->name.enabled == BossTitle::bold &&
            (bar->name.present & BossTitle::italic), "raw value reappears and explicit false survives");
    apply(Write::Players{{b}});
    require(!bar->shown_to(a) && bar->shown_to(b) && bars.memberships() == 1, "replace recipients");
    apply(Write::Players{{}});
    require(!bar->shown_to(b) && bars.memberships() == 0, "clear recipients");
    apply(Write::Remove{});
    require(!bars.find(key) && bars.entries().empty(), "removed");
}

CIRCUIT_TEST("boss command shapes reject noncanonical names and unbounded or unresolved members") {
    const std::string key = "local:meter";
    const Write::Create create{{"Meter"}};
    require(Write{"a:path/to_a.b-2", create}.valid(), "namespace and path");
    for (auto invalid : {"bare", ":path", "bad:", "N:id", "a:X", "a:b:c", "a b:c", "a/b:bar"})
        require(!Write{invalid, create}.valid(), invalid);
    require(Write{"a:" + std::string(254, 'x'), create}.valid() &&
            !Write{"a:" + std::string(255, 'x'), create}.valid(), "resource limit");
    require(BossTitle{"你好", "light_purple"}.valid() && BossTitle{"x", "#12ABEF"}.valid() &&
            !BossTitle{"x", "#abcdef"}.valid() && !BossTitle{"x", "indigo"}.valid() &&
            !BossTitle{"x", "", 0, BossTitle::bold}.valid() && !BossTitle{"x", "", 32, 32}.valid() &&
            !BossTitle{"\xed\xa0\x80"}.valid(), "metadata and utf8");
    require(BossTitle{std::string(1024, 'x')}.valid() && !BossTitle{std::string(1025, 'x')}.valid(), "name limit");
    require(!Write{key, Write::Players{{{}}}}.valid() &&
            !Write{key, Write::Players{{{1, 2}, {1, 2}}}}.valid() &&
            !Write{key, Write::Players{{{1, 2}, {1, 1}}}}.valid(), "empty id, duplicate or unsorted");
    require(!Write{key, Write::Value{-1}}.valid() && !Write{key, Write::Maximum{0}}.valid() &&
            !Write{key, Write::Color{static_cast<BossColor>(7)}}.valid() &&
            !Write{key, Write::Overlay{static_cast<BossOverlay>(5)}}.valid(), "unsupported field values");
}

CIRCUIT_TEST("boss bar images validate all entries before replacing the live registry") {
    BossBars bars, restored;
    const std::string a = "a:title", b = "b:title";
    require(bars.apply({b, Write::Create{{"B"}}}) && bars.apply({a, Write::Create{{"A"}}}) &&
            bars.apply({a, Write::Value{std::numeric_limits<std::int32_t>::max()}}) &&
            bars.apply({b, Write::Players{{{9, 10}}}}), "prepare images");
    auto image = bars.image();
    require(image.entries.front().first == a && image.entries.back().first == b, "stable ordering");
    image.entries.front().second.play_music = true;
    image.entries.back().second.create_fog = true;
    image.entries.back().second.darken_screen = true;
    require(restored.restore(image) && restored.image() == image && restored.memberships() == 1, "complete restoration");
    const auto reject = [&](auto corrupt) {
        auto damaged = image;
        corrupt(damaged.entries);
        require(restored.restore(damaged) == std::unexpected(BossError::invalid_image) &&
                restored.image() == image && restored.memberships() == 1, "reject entire damaged image");
    };
    reject([](auto& entries) { entries[1].first = entries[0].first; });
    reject([](auto& entries) { std::swap(entries[0], entries[1]); });
    reject([](auto& entries) { entries[1].second.maximum = 0; });
    reject([](auto& entries) { entries[1].second.players.push_back({9, 10}); });
    reject([](auto& entries) { entries[1].second.name.text = "\xff"; });
    require(restored.apply({a, Write::Create{{"A"}}}) == std::unexpected(BossError::duplicate) &&
            restored.apply({a, Write::Visible{true}}) == std::unexpected(BossError::unchanged) &&
            restored.apply({"c:missing", Write::Remove{}}) == std::unexpected(BossError::missing) &&
            restored.apply({b, Write::Maximum{0}}) == std::unexpected(BossError::invalid_command) &&
            restored.image() == image, "rejected writes are atomic");
    require(restored.restore({}) && restored.memberships() == 0 && restored.entries().empty(), "empty restore");
}

CIRCUIT_TEST("boss budgets cover all members including hidden bars and allow replacement at capacity") {
    BossBars bars;
    const auto id = [](std::size_t i) { return "local:meter" + std::to_string(i); };
    Write::Players recipients;
    for (std::size_t i = 1; i <= contracts::max_boss_players; ++i) recipients.members.push_back({4, i});
    const auto occupied = BossBars::max_memberships / recipients.members.size();
    for (std::size_t i = 0; i < BossBars::max_bars; ++i) {
        require(bars.apply({id(i), Write::Create{{"x"}}}) && bars.apply({id(i), Write::Visible{false}}), "hidden bar");
        if (i < occupied) require(bars.apply({id(i), recipients}).has_value(), "fill members");
    }
    require(bars.apply({"local:full", Write::Create{{"Full"}}}) == std::unexpected(BossError::capacity) &&
            bars.apply({id(occupied), Write::Players{{{2, 1}}}}) == std::unexpected(BossError::capacity) &&
            bars.memberships() == BossBars::max_memberships, "capacity rejection");
    recipients.members.push_back({5, 1});
    require(bars.apply({id(0), recipients}) == std::unexpected(BossError::invalid_command), "per-entry rejection");
    recipients.members.erase(recipients.members.begin());
    require(bars.apply({id(0), recipients}) && bars.memberships() == BossBars::max_memberships, "replace at capacity");
    auto damaged = bars.image();
    for (auto& [_, bar] : damaged.entries) if (bar.players.empty()) { bar.players.push_back({1, 2}); break; }
    require(bars.restore(damaged) == std::unexpected(BossError::capacity) &&
            bars.memberships() == BossBars::max_memberships, "oversized image does not replace existing bars");
    require(bars.apply({id(0), Write::Remove{}}) && bars.apply({id(occupied), recipients}) &&
            bars.memberships() == BossBars::max_memberships, "remove releases reservations");
}
} // namespace
} // namespace circuit::test
