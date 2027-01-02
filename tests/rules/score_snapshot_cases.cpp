// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/runtime/engine.hpp>

namespace {
using namespace circuit::gameplay;
using circuit::test::require;

CIRCUIT_TEST("score snapshots share immutable data and preserve the exact empty representation") {
    Scoreboard board;
    const ScoreSnapshot empty(board.image());
    require(empty.empty() && empty == ScoreSnapshot{} && empty.image() == Scoreboard::Image{}, "empty image");
    require(board.create("main") && board.set({"#a", "main"}, 0), "zero is a real entry");
    auto current = ScoreSnapshot(board.image());
    const auto copy = current;
    const auto independent = ScoreSnapshot(board.image());
    require(copy == independent && &copy.image() == &current.image() && &copy.image() != &independent.image(),
            "copy shares, two independent snapshots compare by value");
    require(board.set({"#a", "main"}, -1).has_value(), "change after publication");
    current = ScoreSnapshot(board.image());
    require(current != copy && Scoreboard::restore(copy.image())->get({"#a", "main"}) == 0, "prior immutable value");
    require(board.remove("main").has_value() && ScoreSnapshot(board.image()).empty(), "remove last objective");
    auto bad = Scoreboard::Image{};
    bad.capacity = 32;
    const ScoreSnapshot noncanonical(std::move(bad));
    require(!noncanonical.empty() && !Scoreboard::restore(noncanonical.image()), "invalid data must reach validation");
}

CIRCUIT_TEST("command prefixes own the ordered score outcomes including failures and zeroes") {
    using Change = circuit::contracts::ScoreMutation;
    using Operation = circuit::contracts::ScoreOperation;
    circuit::runtime::CommandPrefix prefix{1, 2, {}, {}};
    require(prefix.scores.empty(), "old prefixes have no score events");
    prefix.scores.push_back({4, Change{Change::Set{{"Alice", "A"}, 0}}, 0});
    prefix.scores.push_back({6, Change{Change::Operate{{"Bob", "A"}, Operation::divide, {"Alice", "A"}}},
                             std::unexpected(ScoreError::division_by_zero), 0});
    const auto copy = prefix;
    prefix.scores.clear();
    require(copy != prefix && copy.scores.size() == 2 && copy.scores.front().admission == 4 &&
            copy.scores.front().result == 0 && !copy.scores.front().source &&
            copy.scores.back().admission == 6 && copy.scores.back().source == 0 &&
            copy.scores.back().result == std::unexpected(ScoreError::division_by_zero), "ordered outcomes");
    auto newer = copy;
    newer.scores.back().source.reset();
    require(newer != copy, "absent and zero source are distinct");
}

CIRCUIT_TEST("a name of several parts survives the image of the scoreboard for an objective, a holder and a team") {
    using Control = circuit::contracts::ScoreControl;
    const circuit::contracts::BossTitle name{R"({"text":"[","extra":[{"text":"VIP","color":"gold"},{"text":"] "}]})", "component"};
    Scoreboard board;
    auto style = name;
    style.text.clear();
    require(board.create("A", name.text, "dummy", style) && board.create("B") && board.set({"x", "A"}, 1), "created with the name");
    require(board.control({Control::Action::title, "B", {}, 0, {}, name}).has_value() &&
            board.control({Control::Action::name, "A", "x", 0, {}, name}).has_value(), "named later");
    auto image = board.image();
    auto& team = image.teams["red"];
    team.display = team.prefix = name;
    const auto back = Scoreboard::restore(image);
    require(back && back->image() == image, "the same board");
    image.objectives.front().display.clear();
    require(!Scoreboard::restore(image), "a whole component is never empty");
}

CIRCUIT_TEST("score snapshots retain empty objectives and an exact probing layout after clearing and rebuilding") {
    Scoreboard board;
    require(board.create("A") && board.display(0, "A"), "empty visible objective");
    const auto empty = ScoreSnapshot(board.image());
    require(!empty.empty() && empty.image().capacity == 0 && Scoreboard::restore(empty.image()) == board,
            "an empty table can still have visible objectives");
    const auto populate = [](Scoreboard& target) {
        for (auto name : {"Wrap90", "Aa", "BB", "Wrap701"})
            require(target.set({name, "A"}, 0).has_value(), "collision");
        for (int i = 0; i < 45; ++i)
            require(target.set({std::to_string(i), "A"}, i).has_value(), "grow");
    };
    populate(board);
    const auto populated = ScoreSnapshot(board.image());
    auto reloaded = Scoreboard::restore(populated.image()).value();
    require(reloaded.remove("A") && reloaded.image() == Scoreboard::Image{}, "drop the final populated objective");
    reloaded = Scoreboard::restore(reloaded.image()).value();
    require(reloaded.create("A") && reloaded.display(0, "A"), "recreate the same board");
    populate(reloaded);
    require(reloaded == board && reloaded.image() == populated.image() && reloaded.holders() == board.holders(),
            "same future order from the cleared, reloaded state");
    auto bad = empty.image();
    bad.capacity = 32;
    require(!Scoreboard::restore(bad), "nonzero capacity with no holder");
    bad = populated.image();
    bad.capacity = 0;
    require(!Scoreboard::restore(bad), "zero capacity with nonempty rows");
}
CIRCUIT_TEST("score snapshots compare by value and dirty the world header only") {
    WorldDump blank;
    Scoreboard board;
    require(board.create("main") && board.set({"#a", "main"}, 0), "zero is a real entry");
    auto state = blank;
    state.scores = ScoreSnapshot(board.image());
    auto copy = state;
    copy.scores = ScoreSnapshot(board.image());
    require(copy == state && digest(copy) == digest(state) && first_difference(copy, state).empty(), "value comparison");
    require(state != blank && digest(state) != digest(blank) && first_difference(blank, state) == "global scoreboard",
            "zero entry is distinct from an empty board");
    require(!circuit::runtime::changes_between(copy, state).world && !circuit::runtime::persistence_between(copy, state).world,
            "equal but separately allocated copies are clean");
    const auto check = [](const WorldDump& from, const WorldDump& to) {
        const auto feed = circuit::runtime::changes_between(from, to);
        const auto dirty = circuit::runtime::persistence_between(from, to);
        require(feed.world && feed.blocks.empty() && feed.entities.empty() && feed.chunks.empty() &&
                feed.block_entities.empty() && dirty.world && dirty.columns.empty() && dirty.levels.empty(),
                "world-only change");
    };
    check(blank, state);
    require(board.set({"#a", "main"}, -1).has_value(), "change a score");
    copy.scores = ScoreSnapshot(board.image());
    check(state, copy);
    require(Scoreboard::restore(state.scores.image())->get({"#a", "main"}) == 0, "original remains immutable");
    require(board.remove("main").has_value(), "drop the last objective");
    state.scores = ScoreSnapshot(board.image());
    check(copy, state);
    require(state.scores.empty() && state == blank && digest(state) == digest(blank), "original empty representation");
}

} // namespace
