// SPDX-License-Identifier: AGPL-3.0-only
// A rail set in the place of another rail, as recorded on both releases
// (tools/probe blocks/setting_rails), and what older rule sets may leave there.
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <array>
#include <format>
#include <optional>

namespace {
using namespace circuit::test;
using blocks::RailKind;
using blocks::RailShape;
constexpr auto overworld = DimensionId::overworld;
constexpr BlockPos at{8, 64, 8};

struct Ground {
    const VersionBundle& bundle;
    circuit::runtime::EngineOptions options;
    std::unique_ptr<circuit::runtime::Engine> strict, oracle;
    Admissions admit;

    Ground(std::string_view game, std::string_view rules) : bundle(**BundleRegistry::select_for_replay(game, rules)) {
        WorldDump fresh;
        fresh.next_entity_id = 1;
        if (persistent_rules(bundle.rules->id)) fresh.entity_namespace = circuit::entity::Uuid{27, 51};
        open(fresh);
        step({ticket(11, {0, 0}, 1), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}});
        std::vector<CommandBody> floor;
        for (int x = 5; x < 12; ++x) for (int z = 5; z < 12; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
        step(std::move(floor));
    }
    void open(const WorldDump& state) {
        strict = circuit::runtime::strict_engine_factory()(bundle, 7, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, options, &state);
    }
    WorldDump step(std::vector<CommandBody> input = {}) {
        const auto batch = admit(std::move(input));
        strict->advance(batch);
        oracle->advance(batch);
        auto state = strict->dump();
        require(state == oracle->dump() && strict->trace() == oracle->trace(), "both engines agree");
        return state;
    }
    void reopen(const WorldDump& state) {
        const circuit::storage::Checkpoint c{std::string(bundle.id), std::string(bundle.rules->id), 7, state, {}};
        const auto back = circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(c));
        require(back.has_value() && *back == c, "the save keeps the state");
        open(back->state);
        require(strict->dump() == state, "the saved world opens");
    }
};
BlockState standing(const WorldDump& state, BlockPos pos = at) {
    for (const auto& [p, raw] : state.level(overworld).blocks)
        if (p == pos) {
            const auto s = BlockState::decode(raw);
            require(s.has_value(), std::format("a block no save opens: {:#x}", raw));
            return *s;
        }
    return blocks::air();
}
BlockState leaning(RailKind kind, bool wet) { return blocks::rail(kind, RailShape::ascending_north).with_extra(wet ? 1 : 0); }
} // namespace

CIRCUIT_TEST("a rail in the place of another takes its shape before the neighbors hear of the change") {
    struct Beside { std::vector<BlockPos> cells; std::optional<RailShape> curved, straight; };
    const std::array sides{Beside{{}, {}, {}}, Beside{{{8, 64, 7}, {7, 64, 8}}, RailShape::north_west, {}},
                           Beside{{{9, 64, 8}}, RailShape::east_west, RailShape::east_west},
                           Beside{{{8, 64, 9}, {9, 64, 8}}, RailShape::south_east, {}}};
    const std::array before{blocks::rail(RailKind::rail, RailShape::east_west), blocks::rail(RailKind::activator, RailShape::east_west),
                            blocks::rail(RailKind::detector, RailShape::east_west, true), blocks::rail(RailKind::powered, RailShape::north_south, true)};
    for (const std::string_view game : {"java-1.21.4", "java-1.21.8"}) {
        Ground g(game, portal_rules);
        for (const auto kind : {RailKind::rail, RailKind::powered, RailKind::activator, RailKind::detector})
            for (const bool wet : {false, true}) for (const auto& old : before) for (std::size_t side = 0; side < sides.size(); ++side) {
                if (old.variant() == static_cast<std::uint8_t>(kind)) continue;
                std::vector<CommandBody> setup;
                for (int x = 6; x < 11; ++x) for (int z = 6; z < 11; ++z) setup.push_back(place({x, 64, z}, blocks::air()));
                setup.push_back(place(at, old));
                for (const auto& p : sides[side].cells) setup.push_back(place(p, blocks::rail()));
                setup.push_back(place(at, blocks::air()));
                setup.push_back(place(at, old));
                require(standing(g.step(std::move(setup))).is(BlockType::rail), "a rail to replace");
                const auto is = standing(g.step({place(at, leaning(kind, wet))}));
                const auto shape = kind == RailKind::rail ? sides[side].curved : sides[side].straight;
                const auto gone = wet ? blocks::water_source() : blocks::air();
                const auto expected = shape ? leaning(kind, wet).with_level(static_cast<std::uint8_t>(*shape)) : gone;
                require(is == expected, std::format("{} side {}: {} in the place of {}, not {}", game, side, block_notation(is), block_notation(old),
                                                    block_notation(expected)));
            }
    }
}

CIRCUIT_TEST("a rail that its neighbors destroy as it is set leaves a block that a save opens, under every rule set") {
    using Cells = std::vector<std::pair<BlockPos, BlockState>>;
    const auto line = blocks::rail(RailKind::activator, RailShape::east_west);
    const std::array layouts{Cells{{{9, 64, 8}, line}, {{10, 64, 8}, line}}, Cells{{{8, 64, 7}, blocks::rail()}, {{7, 64, 8}, blocks::rail()}},
                             Cells{{{8, 64, 7}, blocks::rail()}, {{9, 64, 8}, blocks::rail()}}, Cells{{{8, 64, 9}, blocks::rail()}, {{9, 64, 8}, blocks::rail()}},
                             Cells{{{8, 64, 9}, blocks::rail()}, {{7, 64, 8}, blocks::rail()}}, Cells{{{8, 65, 7}, blocks::rail()}}};
    for (const std::string_view game : {"java-1.21.4", "java-1.21.8"})
        for (const std::string_view rules : {std::string_view{}, identity_rules, player_rules, portal_rules}) {
            Ground g(game, rules.empty() ? (**BundleRegistry::select_for_simulation(game)).rules->id : rules);
            for (const auto& cells : layouts) for (const bool wet : {false, true}) {
                std::vector<CommandBody> setup;
                for (int x = 6; x < 11; ++x) for (int z = 6; z < 11; ++z) setup.push_back(place({x, 64, z}, blocks::air()));
                setup.push_back(place({8, 64, 7}, blocks::stone()));
                setup.push_back(place({8, 63, 8}, blocks::redstone_block()));
                setup.push_back(place(at, line));
                for (const auto& [p, s] : cells) setup.push_back(place(p, s));
                const auto lit = standing(g.step(std::move(setup)));
                require(lit.is(BlockType::rail) && lit.flag(), "a powered rail to replace, not " + block_notation(lit));
                auto state = g.step({place(at, leaning(RailKind::detector, wet))});
                for (const auto& [p, raw] : state.level(overworld).blocks) standing(state, p);
                g.reopen(state);
                for (int n = 0; n < 8; ++n) state = g.step();
                g.reopen(state);
            }
        }
}
