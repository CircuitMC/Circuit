// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"

namespace circuit::view {
using namespace contracts;

void Sessions::prepare_frozen_players(const runtime::Engine& engine) {
    if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current ||
        !ticking_.frozen || ticking_.steps || published_ != engine.time() || (prefix_ && prefix_->pending)) return;

    // A player turn follows movement, hand use and Riptide. Reserve the
    // entire group so that a saturated queue cannot favour the first peers.
    struct Turn { PlayerKey key; DimensionId level; bool dead; };
    std::vector<Turn> ready;
    for (const auto& [id, player] : players_) {
        const auto& client = clients_.at(id);
        if (!client.avatar || client.transfer) continue;
        const auto snapshot = inventory_at(engine, player.key());
        if (!snapshot || !snapshot->avatar) continue;
        const auto& state = *snapshot->avatar;
        if (state.awaiting_credits || state.dimension != player.dimension || client.avatar->respawning) continue;
        ready.push_back({player.key(), player.dimension, state.living.dead});
    }
    // The border moves on during a freeze. The turns meet it where the
    // clients and the block checks of this server already see it.
    if (ready.empty() || !commands_.can_admit(ready.size() + 1)) return;
    prepare_border();
    for (const auto& [key, level, dead] : ready) {
        if (dead) (void)commands_.admit(PlayerStatistic{key, StatisticAction::death_screen}, level);
        else (void)commands_.admit(PlayerFrozenTick{key}, level);
    }
}
} // namespace circuit::view
