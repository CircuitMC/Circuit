// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trial_event.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <functional>

namespace circuit::gameplay::detail::trial_rules {

using contracts::trial::Config;
using contracts::trial::Profile;
using contracts::trial::Spawner;
using contracts::trial::Spawn;
using contracts::trial::Vault;
using contracts::trial_event::Sound;
using Plan = contracts::Result<std::function<void()>>;

struct Selection {
    const RewardTable* table{};
    RewardRandom random{};
    bool private_stream{};
    std::vector<ItemStack> items{};
    void commit(RuleContext&) const;
};

[[nodiscard]] std::optional<Selection> draw(RuleContext&, BlockPos, const std::string&, const PlayerAvatar* = nullptr,
                                             std::int64_t private_seed = 0);
[[nodiscard]] const Config* resolve(const GameData*, const Profile&);
void emit(RuleContext&, BlockPos, ItemStack);
void sound(RuleContext&, BlockPos, Sound, float pitch = 1.f);
void signal(RuleContext&, BlockPos, int event, unsigned data);
void apply(RuleContext&, BlockPos, BlockState, contracts::trial::Record, bool notify);
[[nodiscard]] bool in_range(BlockPos, const Presence&, double range);
[[nodiscard]] const PlayerAvatar* viewer(RuleContext&, const Presence&);

[[nodiscard]] Plan interact(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&, BlockState);
void tick_vault(RuleContext&, BlockPos, BlockState);
void tick_spawner(RuleContext&, BlockPos, BlockState);

} // namespace circuit::gameplay::detail::trial_rules
