// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include <algorithm>
#include <utility>

// The cracks other players see on a block somebody digs, as both official
// servers send them: the first stage with the start of the dig, a further one
// whenever its number changes, and -1 when the dig ends.
namespace circuit::view {
using namespace contracts;

std::int32_t Sessions::dig_stage_after(float progress, Tick turns) {
    return static_cast<std::int32_t>(std::min(progress * static_cast<float>(turns) * 10.f, 1e9f));
}

void Sessions::dig_stage(const Player& p, BlockPos at, std::int32_t stage, net::Outbox& out) {
    if (!avatars() || config_.chunk_projection != ChunkProjection::current) return;
    // The distance counts from the corner of the block.
    auto viewers = nearby({static_cast<double>(at.x), static_cast<double>(at.y), static_cast<double>(at.z)}, 32, p.dimension);
    std::erase(viewers, p.id);
    if (!viewers.empty()) out.send(viewers, out.share(wire_.block_destruction(p.number, {at.x, at.y, at.z}, stage)));
}

// The client names the block, which need not be the one it started. Both lose
// their cracks, also when there was no dig.
void Sessions::cancel_dig(const Player& p, BlockPos at, net::Outbox& out) {
    auto& dig = clients_.at(p.id).digging;
    if (dig && dig->dimension == p.dimension && dig->at != at) dig_stage(p, dig->at, -1, out);
    dig_stage(p, at, -1, out);
    dig.reset();
}

void Sessions::dig_stages(const runtime::Engine& engine, net::Outbox& out) {
    for (const auto& block : std::exchange(dug_, {}))
        if (const auto* p = find(block.digger)) dig_stage(*p, block.at, block.stage, out);
    if (!avatars() || config_.chunk_projection != ChunkProjection::current) return;
    for (auto& [id, client] : clients_) {
        auto& dig = client.digging;
        const auto& p = players_.at(id);
        // A dead player's cracks stay until the clients drop them.
        if (!dig || dig->dimension != p.dimension) continue;
        if (client.avatar && client.avatar->previous && client.avatar->previous->living.dead) continue;
        const auto state = engine.block(p.dimension, dig->at);
        if (!state || state->is_air() || state->is_unloaded()) {
            dig_stage(p, dig->at, -1, out);
            dig.reset();
            continue;
        }
        const auto progress = dig_progress(p, *state, engine);
        if (!progress) continue;
        const auto stage = dig_stage_after(*progress, engine.time() - dig->start);
        if (stage != dig->stage) dig_stage(p, dig->at, dig->stage = stage, out);
    }
}

} // namespace circuit::view
