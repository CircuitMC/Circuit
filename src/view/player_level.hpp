// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "sessions.hpp"
#include "../server/server_data.hpp"

namespace circuit::view {
inline std::uint8_t ability_flags(std::uint8_t mode, bool flying = false) {
    if (mode == 1) return flying ? 0x0f : 0x0d;
    return mode == 3 ? 7 : 0;
}

// Resolve spawn fields for the same registry layout that the peer
// received during configuration. A dimension key is not a type index.
inline server::Wire::JoinGame player_level(const contracts::VersionBundle& bundle, const Sessions::Config& config,
                                           std::int32_t overworld_type, const Sessions::Player& player,
                                           const gameplay::PlayerAvatar* body, bool keep = false) {
    using contracts::DimensionId;
    server::Wire::JoinGame j{player.number, config.max_players, config.view_distance, config.simulation_distance,
                             overworld_type, static_cast<std::uint8_t>(player.profile.game_mode), config.hashed_seed};
    j.secure_chat = config.secure_chat;
    j.hardcore = config.host_rules.hardcore;
    if (bundle.rules->id != contracts::portal_rules || config.chunk_projection != ChunkProjection::current) return j;
    j.dimensions = contracts::level_order;
    j.dimension = player.dimension;
    if (j.dimension != DimensionId::overworld) {
        const auto& types = config.data ? config.data->registries : *server::synced_registries(bundle.protocol);
        j.dimension_type = server::registry_index(types, "minecraft:dimension_type", contracts::dimension_name(j.dimension)).value();
        j.sea_level = j.dimension == DimensionId::the_nether ? 32 : 0;
    }
    j.keep_data = keep ? 3 : 0;
    if (!body) return j;
    j.portal_cooldown = body->portal.cooldown;
    if (body->last_death) {
        const auto& d = *body->last_death;
        const auto p = d.position;
        // Checkpoint heights are wider than a packed block coordinate.
        if (protocol::packable({p.x, p.y, p.z}))
            j.last_death = server::Wire::JoinGame::DeathLocation{d.dimension, p};
    }
    return j;
}
} // namespace circuit::view
