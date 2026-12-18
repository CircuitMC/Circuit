// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/bossbar.hpp"
#include "../support/check.hpp"
#include <array>
#include <limits>

namespace circuit::test {
namespace {
using view::BossRead;
using Field = BossRead::Field;
using gameplay::BossBars;
using gameplay::BossOrder;
using Write = contracts::BossMutation;
using protocol::nbt::Tag;

CIRCUIT_TEST("boss bar reads require authority and retain only a qualified id and field") {
    for (int protocol : {769, 772}) {
        const auto parse = [&](auto command) { return view::boss_read(true, protocol, command); };
        for (auto command : {"bossbar list", "bossbar get tally max", "bossbar get bad", "bossbar get shadow value"}) {
            const auto result = view::boss_read(false, protocol, command);
            require(!result && result.error().cursor == 0 &&
                    result.error().reason.find("translate")->text() == "command.unknown.command", "denied at root");
        }
        require(parse("bossbar list") == BossRead{Field::list, {}} &&
                parse("bossbar get tally max") == BossRead{Field::maximum, "minecraft:tally"} &&
                parse("bossbar get key:x/y visible") == BossRead{Field::visible, "key:x/y"} &&
                parse("bossbar get tally players") == BossRead{Field::players, "minecraft:tally"},
                "all query shapes are separate from writes");
        std::string input = "bossbar get tally value";
        const auto result = parse(input);
        input.clear();
        require(result == BossRead{Field::value, "minecraft:tally"}, "owned id");
        for (auto invalid : {"bossbar", "bossbar list ", "bossbar get", "bossbar get  value",
                             "bossbar get tally", "bossbar get :bad max", "bossbar get BAD value",
                             "bossbar get tally maximum", "bossbar get tally value .", "bossbar get tally players\t",
                             "bossbar set tally value 2", "bossbar list extra"})
            require(!parse(invalid), "no partial query");
        require(!parse("bossbar get " + std::string(247, 'x') + " value") &&
                !parse("bossbar get " + std::string(1024, 'a') + " max"), "key and input bounds");
    }
    require(!view::boss_read(true, 771, "bossbar list"), "unsupported protocol");
}

CIRCUIT_TEST("boss bar queries retain raw integers, online labels and collision order without modifying the image") {
    for (bool modern : {false, true}) {
        BossBars bars;
        const auto empty = view::boss_query({}, bars, {}, modern);
        require(empty.find("translate")->text() == "commands.bossbar.list.bars.none" && !empty.find("with"),
                "empty list has no arguments");
        const std::string id = "circuit:c1";
        const auto change = [&](auto op) { require(bars.apply({id, std::move(op)}).has_value(), "setup"); };
        change(Write::Create{{"Item1"}});
        change(Write::Visible{false});
        change(Write::Maximum{1});
        change(Write::Value{std::numeric_limits<std::int32_t>::max()});
        change(Write::Players{{{2, 1}, {2, 2}}});
        const BossOrder first{4, {0}};
        const auto single = view::boss_query({}, bars, first, modern);
        const auto& names = single.find("with")->items();
        require(names.size() == 2 && names[0].find("")->integer() == 1 && names[1].find("insertion")->text() == id &&
                !names[1].find("extra") && names[1].find(modern ? "hover_event" : "hoverEvent"),
                "single hidden label is unwrapped and uses the correct hover protocol");
        require(bars.apply({"circuit:ao", Write::Create{{"Item2"}}}).has_value(), "second label");
        const BossOrder order{4, {1, 0}};
        const auto before = bars.image();
        const auto get = [&](Field field, std::span<const Tag> audience = {}) {
            return view::boss_query({field, id}, bars, order, modern, audience);
        };
        require(get(Field::value).find("with")->items()[1].find("")->integer() == 2147483647 &&
                get(Field::maximum).find("with")->items()[1].find("")->integer() == 1 &&
                get(Field::visible).find("translate")->text() == "commands.bossbar.get.visible.hidden",
                "hidden bars keep unscaled values");
        const auto list = view::boss_query({}, bars, order, modern);
        const auto& labels = list.find("with")->items()[1].find("extra")->items();
        require(labels.size() == 3 && labels[0].find("insertion")->text() == id &&
                labels[1].find("color")->text() == "gray" && labels[1].find("text")->text() == ", " &&
                labels[2].find("insertion")->text() == "circuit:ao", "observed order across a full hash tie");
        auto users = std::array{Tag::compound(), Tag::compound()};
        users[0].set("text", Tag::string("Bob"));
        users[1].set("text", Tag::string("Alice"));
        const auto online = get(Field::players, users);
        const auto one = get(Field::players, std::span(users).first(1));
        require(online.find("with")->items()[1].find("")->integer() == 2 &&
                online.find("with")->items()[2].find("extra")->items().front() == users.front() &&
                one.find("with")->items()[1].find("")->integer() == 1 &&
                one.find("with")->items()[2] == users.front() &&
                get(Field::players).find("translate")->text() == "commands.bossbar.get.players.none",
                "zero, one and two online player labels from the same saved membership");
        require(bars.image() == before, "read-only projection");
        bool rejected{};
        try { (void)view::boss_query({}, bars, first, modern); }
        catch (const std::logic_error&) { rejected = true; }
        require(rejected, "never truncate a malformed permutation");
    }
}

CIRCUIT_TEST("boss bar execution diagnostics identify missing, duplicate and all unchanged fields") {
    for (bool modern : {false, true}) {
        using enum gameplay::BossError;
        const std::string id = "minecraft:tally";
        const auto reason = [&](auto error, auto change) {
            const auto result = view::boss_failure(error, {id, std::move(change)}, modern);
            require(result.keys() == std::vector<std::string>{"color", "extra", "text"} &&
                    result.find("color")->text() == "red", "one red diagnostic without cursor");
            return result.find("extra")->items().at(0);
        };
        const auto absent = reason(missing, Write::Remove{});
        const auto collision = reason(duplicate, Write::Create{{"Other"}});
        require(absent.find("translate")->text() == "commands.bossbar.unknown" &&
                collision.find("translate")->text() == "commands.bossbar.create.failed" &&
                absent.find("with")->items()[0].text() == id && collision.find("with")->items()[0].text() == id &&
                view::boss_query({Field::maximum, id}, {}, {}, modern) ==
                    view::boss_failure(missing, {id, Write::Remove{}}, modern), "qualified identifiers");
        const auto unchanged_field = [&](auto op, std::string suffix) {
            const auto why = reason(unchanged, std::move(op));
            require(why.find("translate")->text() == "commands.bossbar.set." + suffix && !why.find("with"),
                    "the authoritative field and value determine the failure");
        };
        unchanged_field(Write::Rename{{"Tally"}}, "name.unchanged");
        unchanged_field(Write::Color{contracts::BossColor::white}, "color.unchanged");
        unchanged_field(Write::Overlay{contracts::BossOverlay::progress}, "style.unchanged");
        unchanged_field(Write::Players{}, "players.unchanged");
        unchanged_field(Write::Value{0}, "value.unchanged");
        unchanged_field(Write::Maximum{100}, "max.unchanged");
        unchanged_field(Write::Visible{false}, "visibility.unchanged.hidden");
        unchanged_field(Write::Visible{true}, "visibility.unchanged.visible");
    }
}
} // namespace
} // namespace circuit::test
