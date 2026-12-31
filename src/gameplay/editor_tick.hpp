// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/errors.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/template_host.hpp>
#include <circuit/gameplay/world_generator.hpp>
#include <functional>

// The rules of structure blocks and jigsaw blocks.
namespace circuit::gameplay::editor_cell {

using Plan = contracts::Result<std::function<void()>>;
[[nodiscard]] Plan place(RuleContext&, const contracts::SetBlock&, BlockState, bool* changed);
[[nodiscard]] Plan edit(RuleContext&, const contracts::EditEditor&);
// A block that a player put down carries the name of that player.
void placed_by(RuleContext&, contracts::BlockPos, contracts::PlayerKey);
// A redstone signal saves or loads when it arrives.
void neighbor(RuleContext&, contracts::BlockPos, BlockState);

struct Placing {
    TemplatePose pose;
    float integrity{1};
    std::int64_t seed{};
    bool actors{true};
    bool strict{}; // no block reacts
    bool soaks{true}; // a block that can hold water keeps the water it replaces
};
// The blocks and entities of a box; no value when a part is not loaded or it
// is larger than a template can be.
[[nodiscard]] std::optional<contracts::editor::Template> collect(RuleContext&, contracts::BlockPos low, contracts::BlockPos size, bool actors);
void build(RuleContext&, const contracts::editor::Template&, const Placing&);
// Puts other contents into the block that is there, as commands do. False for
// blocks whose contents nobody would be told about.
[[nodiscard]] bool rewrite(RuleContext&, contracts::BlockPos, BlockEntity contents);
void apply_generated(RuleContext&, const GeneratedPlacement&);

} // namespace circuit::gameplay::editor_cell
