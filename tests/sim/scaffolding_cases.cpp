// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/scaffolding.hpp>

namespace {
using namespace circuit::test;
constexpr PlayerKey builder{11, 91};
constexpr BlockPos origin{7, 64, 7};
constexpr auto base = origin.relative(Direction::down);
constexpr auto games = {"java-1.21.4", "java-1.21.8"};

struct Span : dispenser::Rack {
    explicit Span(const char* game, DimensionId dim = DimensionId::overworld, std::string_view rules = portal_rules)
        : Rack(game, dim, rules) {
        step({place({6, 63, 7}, blocks::stone()), PlayerPresence{builder, {6.5, 64, 7.5}},
              PlayerMode{builder, 0}, SetPlayerSlot{builder, hotbar_first, {items::scaffolding, 32}}});
    }
    PlayerUse use(BlockPos at, Direction side, bool sneak = false, bool inside = false) const {
        PlayerUse action{builder, hotbar_first, at, side, Direction::east, Direction::east, sneak, true, 3, 0};
        action.scaffold_only = true;
        action.scaffold_inside = inside;
        return action;
    }
    BlockState part(int distance, bool bottom, bool wet = false) const {
        const auto type = registry::find_block(bundle.schema.content_release, "scaffolding").value();
        const std::vector<registry::Property> props{{"bottom", bottom ? "true" : "false"},
            {"distance", std::to_string(distance)}, {"waterlogged", wet ? "true" : "false"}};
        return BlockState::registered(registry::state_of(type, props).value());
    }
    BlockState at(BlockPos p) const { return strict->block(level, p).value(); }
    auto cues() const { return of_kind(strict->events(), TraceKind::scaffold_place); }
    auto left() const { return strict->player(builder)->slots[hotbar_first].count; }
};

CIRCUIT_TEST("scaffolding uses the clicked support, continues through six spans and rejects an eighth extension") {
    for (auto game : games) {
        Span s(game);
        auto use = s.use(origin, Direction::up);
        std::vector<CommandBody> actions{place(base, blocks::stone()), s.use(base, Direction::up)};
        for (int i = 0; i < 8; ++i) actions.emplace_back(use);
        s.step(actions);
        const auto cues = s.cues();
        require(cues.size() == 8 && s.left() == 24 && s.at(origin) == s.part(0, false), "one post and seven spans");
        for (int i = 0; i < 8; ++i) {
            const auto& e = cues[i];
            require(e.pos == origin.relative(Direction::east, i) && e.a == s.part(i, i != 0).raw() &&
                    PlayerKey{e.b, e.c} == builder, "first empty cell and correct distance");
        }
        for (int i = 0; i < 2 && !s.at(origin.relative(Direction::east, 7)).is_air(); ++i) s.step();
        const auto falling = of_kind(s.strict->events(), TraceKind::entity_spawned);
        require(falling.size() == 1 && s.strict->appearance(s.level, {falling.front().a})->falling().carried == s.part(7, true),
                "new unsupported span becomes a falling block");
        for (int i = 1; i <= 6; ++i)
            require(s.at(origin.relative(Direction::east, i)) == s.part(i, true), "other spans remain attached");
    }
}

CIRCUIT_TEST("scaffold secondary action uses the inside hit and allows tall towers through the same target") {
    for (auto game : games) {
        Span s(game);
        const auto east = origin.relative(Direction::east), west = origin.relative(Direction::west);
        s.step({place(base, blocks::stone()), s.use(base, Direction::up),
                s.use(origin, Direction::east, true), s.use(origin, Direction::east, true, true)});
        require(s.at(west) == s.part(0, false) && s.at(east) == s.part(1, true), "inside reverses east to west");
        s.step({s.use(east, Direction::up, true, true)});
        require(s.cues().size() == 1 && s.cues().front().pos == east.relative(Direction::down), "inside upper face selects down");
        std::vector<CommandBody> tower;
        for (int i = 0; i < 12; ++i) tower.emplace_back(s.use(origin, Direction::south, false, i % 2));
        s.step(tower);
        require(s.cues().size() == 12 && s.at(origin.relative(Direction::up, 12)) == s.part(0, false), "vertical extension");
        s.step({place(origin.relative(Direction::up, 13), blocks::stone()), s.use(origin, Direction::south)});
        require(s.cues().empty() && s.left() == 16, "obstruction stops the scan without a debit");
    }
}

CIRCUIT_TEST("a scaffold loses support through scheduled updates and returns a water source after reload") {
    for (auto game : games) {
        Span s(game);
        const auto right = origin.relative(Direction::east);
        const auto over = right.relative(Direction::up);
        s.step({place(base, blocks::stone()), place(origin, blocks::water_source()), s.use(base, Direction::up),
                s.use(origin, Direction::up), s.use(right, Direction::south)});
        require(s.at(origin) == s.part(0, false, true) && s.at(right) == s.part(1, true) &&
                s.at(over) == s.part(1, false), "source, span, stacked span");
        s.step();
        auto cold = s.step({place(base, blocks::air())});
        s.open(cold);
        unsigned breaks{};
        for (int i = 0; i < 10; ++i) {
            s.step();
            for (const auto& e : of_kind(s.strict->events(), TraceKind::level_event)) breaks += e.a == 2001;
        }
        require(breaks == 3 && s.at(origin) == blocks::water_source() &&
                !scaffold::present(s.at(right)) && !scaffold::present(s.at(over)), "three supported segments break once");
    }
}

CIRCUIT_TEST("ordinary placement must have support and legacy scaffolding stays inert") {
    for (auto game : games) {
        Span s(game);
        auto use = s.use(origin, Direction::east);
        use.scaffold_only = false;
        s.step({place(origin, blocks::stone()), use});
        require(s.left() == 32 && s.cues().empty(), "ordinary placement cannot start with distance seven");
        s.step({place(base.relative(Direction::east), blocks::stone()), use});
        require(s.left() == 31 && s.at(origin.relative(Direction::east)) == s.part(0, false), "no player exclusion box");
        Span old(game, DimensionId::overworld, player_rules);
        old.step({place(origin, old.part(7, false))});
        old.step();
        require(old.at(origin) == old.part(7, false), "earlier rules do not schedule the block");
    }
}
} // namespace
