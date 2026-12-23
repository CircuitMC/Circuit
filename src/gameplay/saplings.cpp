// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"

// Saplings and mangrove propagules (propagules_hanging, saplings_covered,
// sapling_stage, sapling_meal; the official 1.21.8 server, minecraft.wiki
// "Sapling"):
// - a propagule that hangs ages a step in each random tick, up to 4, without
//   a draw;
// - a planted one and a sapling, with light 9 or more in the cell above, draw
//   nextInt(7) in a random tick and on 0 go to their second stage; bone meal
//   does so at nextFloat() < 0.45, whatever the light, and is used either way.
// From the second stage they grow a tree, which no rule set does yet: they
// stay as they are.
namespace circuit::gameplay::detail::growth {
namespace {
bool ripens(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (value_of(s, "stage") != "0") return false;
    set_block_quiet(ctx, pos, with(s, "stage", "1"));
    return true;
}
} // namespace

bool sapling(BlockState s) {
    if (!s.is(BlockType::other)) return false;
    const auto n = name_of(s);
    return n.ends_with("_sapling") ? n != "bamboo_sapling" : n == "mangrove_propagule";
}

void sapling_random_tick(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (value_of(s, "hanging") == "true") {
        if (const int age = std::stoi(value_of(s, "age")); age < 4) set_block_quiet(ctx, pos, with(s, "age", std::to_string(age + 1)));
        return;
    }
    if (ctx.light(pos.relative(Direction::up)) >= 9 && ctx.random_int(7) == 0) (void)ripens(ctx, pos, s);
}

bool sapling_bone_meal(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (static_cast<double>(ctx.random_float()) < 0.45) (void)ripens(ctx, pos, s);
    return true;
}

} // namespace circuit::gameplay::detail::growth
