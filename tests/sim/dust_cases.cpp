// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include "../../src/gameplay/dust.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::gameplay::blocks;
constexpr auto surface = DimensionId::overworld;
constexpr auto games = {"java-1.21.4", "java-1.21.8"};

CIRCUIT_TEST("ordinary dust keeps hash bucket order and insertion order on ties") {
    namespace rules = circuit::gameplay::detail;
    for (int x : {-29999998, -65536, -1, 0, 65535, 29999998})
        for (int y : {-64, -1, 0, 319})
            for (int z = -32; z <= 32; ++z) {
                const BlockPos pos{x, y, z};
                std::vector<BlockPos> around{pos};
                for (auto d : all_directions) around.push_back(pos.relative(d));
                require(std::ranges::equal(rules::dust::power_order(pos), rules::hash_order(around, around.size())),
                        "same seven positions in order");
            }
}

CIRCUIT_TEST("ordinary dust revisits eight adjacent sections after writes and reload") {
    for (auto game : games) {
        dispenser::Rack line(game, surface);
        line.step({ticket(23, {}, 1)});
        std::vector<CommandBody> setup;
        for (int x : {-1, 0}) for (int z : {-1, 0}) {
            setup.push_back(place({x, -1, z}, stone()));
            setup.push_back(place({x, 0, z}, wire()));
        }
        line.step(std::move(setup));
        constexpr BlockPos source{-2, 0, -1};
        line.step({place(source, redstone_block())});
        const auto lit = line.strict->block(surface, {0, 0, 0}).value();
        require(lit.is(BlockType::redstone_wire) && lit.level(), "the line crosses both chunk boundaries");
        line.step({place(source, air()), place({-1, -1, 0}, air())});
        line.step({RemoveTicket{23}, RemoveTicket{22}});
        line.step({ticket(24, {}, 1)});
        line.step({place({-1, -1, 0}, glass()), place({-1, 0, 0}, wire()), place(source, redstone_block())});
    }
}

struct Line : dispenser::Rack {
    explicit Line(const char* game) : Rack(game, surface) {
        const auto data = std::make_shared<GameData>();
        data->redstone_experiments = true;
        options.data = data;
        open(strict->dump());
    }
    void lay(const std::vector<BlockPos>& cells, bool lights = false) {
        std::vector<CommandBody> setup;
        for (const auto p : cells) {
            setup.push_back(place(p.relative(Direction::down), stone()));
            if (lights) setup.push_back(place(p.relative(Direction::down, 2), lamp()));
        }
        for (const auto p : cells) setup.push_back(place(p, wire()));
        step(std::move(setup));
    }
    int power(BlockPos p) const {
        const auto s = strict->block(surface, p).value();
        require(s.is(BlockType::redstone_wire), "dust remains in the circuit");
        return s.level();
    }
    std::vector<BlockPos> writes(BlockType type) const {
        std::vector<BlockPos> result;
        for (const auto& r : of_kind(strict->trace(), TraceKind::block_changed)) {
            const auto s = BlockState::decode(static_cast<std::uint32_t>(r.a)).value();
            const auto t = BlockState::decode(static_cast<std::uint32_t>(r.b)).value();
            if (s.is(type) && t.is(type) && (type != BlockType::redstone_wire || s.level() != t.level()))
                result.push_back(r.pos);
        }
        return result;
    }
};

CIRCUIT_TEST("experimental dust orders straight, left and right in each local frame on both edges") {
    for (auto game : games) for (const auto d : {Direction::east, Direction::west, Direction::north, Direction::south}) {
        Line line(game);
        constexpr BlockPos center{7, 64, 7};
        auto at = [&](int along, int left = 0) {
            return center.relative(d, along).relative(counter_clockwise(d), left);
        };
        std::vector<BlockPos> cells;
        for (int i = -2; i <= 3; ++i) cells.push_back(at(i));
        for (int sign : {1, -1}) for (int i = 1; i <= 3; ++i) cells.push_back(at(0, i * sign));
        for (int sign : {1, -1}) for (int i : {-1, 1}) cells.push_back(at(i, 3 * sign));
        line.lay(cells, true);
        std::vector<BlockPos> expected, receivers;
        for (int i : {0, 1, 2, 3, 6, 9, 4, 7, 10, 5, 8, 11, 12, 13, 15, 14}) {
            expected.push_back(cells[i]);
            receivers.push_back(cells[i].relative(Direction::down, 2));
        }
        line.step({place(at(-3), redstone_block())});
        require(line.power(at(0)) == 13 && line.power(at(-1, -3)) == 9, "one signal level per edge");
        require(line.writes(BlockType::redstone_wire) == expected &&
                line.writes(BlockType::redstone_lamp) == receivers,
                "the same breadth-first order reaches loads through solid supports");
        line.open(line.strict->dump());
        line.step({place(at(-3), air())});
        require(line.writes(BlockType::redstone_wire) == expected, "no repeated fading sweep");
        for (auto p : cells) require(!line.power(p), "disconnected wire is dark");
    }
}

CIRCUIT_TEST("experimental dust preserves alternate inputs through a break, bridge and source removal") {
    for (auto game : games) {
        Line line(game);
        auto p = [](int x) { return BlockPos{x, 64, 8}; };
        std::vector<BlockPos> cells;
        for (int x = 2; x <= 14; ++x) cells.push_back(p(x));
        line.lay(cells);
        line.step({place(p(1), redstone_block()), place(p(15), redstone_block())});
        require(line.power(p(8)) == 9, "equal strength at the midpoint");
        line.step({place(p(1), air())});
        std::vector<BlockPos> west(cells.begin(), cells.begin() + 6);
        require(line.writes(BlockType::redstone_wire) == west, "the other half is never invalidated in public");
        for (int x = 2; x <= 14; ++x) require(line.power(p(x)) == x + 1, "surviving eastern feed");
        line.step({place(p(9), air())});
        require(!line.power(p(8)) && !line.power(p(2)) && line.power(p(10)) == 11, "only one side isolated");
        line.step({place(p(9), wire())});
        require(line.power(p(2)) == 3, "repair relights all cells");
        line.step({place(p(15), air())});
        require(!line.power(p(14)) && !line.power(p(2)), "both sides dark");
    }
}

CIRCUIT_TEST("experimental dust travels over a solid step in both directions") {
    for (auto game : games) {
        Line line(game);
        const BlockPos low{6, 64, 5}, high{7, 65, 5}, tip{8, 65, 5};
        line.lay({low, high, tip});
        const auto a = low.relative(Direction::west), b = tip.relative(Direction::east);
        line.step({place(a, redstone_block())});
        require(line.power(high) == 14 && line.power(tip) == 13, "step up");
        line.step({place(a, air()), place(b, redstone_block())});
        require(line.power(low) == 13 && line.power(tip) == 15, "step down");
        line.step({place(b, air())});
        require(!line.power(low), "step down loses power");
    }
}
} // namespace
