// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;

void Sessions::frozen_avatar(const FrozenAvatarNotice& notice, const runtime::Engine& engine,
                             const EntityView::Shooter& shooter, net::Outbox& out) {
    using enum TraceKind;
    const auto& inventory = notice.inventory;
    const auto& avatar = inventory.avatar.value();
    const auto level = avatar.dimension;
    const std::span<const TraceRecord> records{notice.events};
    const auto owner = online_.find({notice.player.hi, notice.player.lo});
    Player* player = owner == online_.end() ? nullptr : &players_.at(owner->second);
    if (player && player->dimension != level) player = nullptr;
    // Reuse the same damage, equipment and effect transitions as an ordinary
    // turn. No world entity has advanced and no unrelated player is sampled.
    if (player) {
        auto& client = clients_.at(player->id);
        auto& view = AvatarView::of(client.avatar);
        const bool died = avatar.living.dead && view.previous && !view.previous->living.dead;
        const bool jumped = std::ranges::any_of(notice.protections, [](const auto& protection) {
            return std::ranges::any_of(protection.landings, [](const auto& point) { return point.has_value(); });
        });
        if (jumped && !client.transfer_slot) {
            // Each trial is announced by protected_hit. Move the camera
            // only to the last successful destination.
            if (!relocate_camera(*player, avatar.position)) {
                throw std::logic_error("unavailable frozen protection destination");
            }
            player->presence_dirty = false;
            player->yaw = std::fmod(avatar.yaw, 360.f);
            player->pitch = avatar.pitch;
            client.motion.reset();
            client.moving = client.correction = client.awaiting_resume = false;
            client.committed_position = client.turn_after_load = false;
            view.flight = {};
        }
        avatar_events(engine, out, &notice);
        avatar_publish(*player, inventory, engine, out, &notice);
        client.published_level = inventory.xp_level;
        if (avatar.living.dead) view.flight = {};
        const auto health = avatar.living.health;
        if (!view.hold_health && (!client.health || std::get<0>(*client.health) != health ||
            std::get<1>(*client.health) != avatar.food ||
            (std::get<2>(*client.health) == 0) != (avatar.saturation == 0))) {
            client.health.emplace(health, avatar.food, avatar.saturation);
            if (died || !notice.protections.empty()) client.health_after_slots = true;
            else out.send(player->id, wire_.set_health(health, avatar.food, avatar.saturation));
        }
    }

    // Death drops remain visible even if their owner left before publication.
    std::size_t next{};
    std::vector<EntityView::BirthUpdate> grants;
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& event = records[i];
        if (event.kind == entity_spawned) {
            const auto& drop = notice.drops.at(next++);
            view_.announce(level, drop, out, true, &grants);
        } else if (player) {
            switch (event.kind) {
            case slime_sound:
                slime_action(event, out);
                break;
            case slime_attack:
            case pufferfish_sting:
                direct_hit(engine, records.subspan(i), shooter, out);
                break;
            case player_hurt:
                protected_hit(*player, event.key, out);
                break;
            case pufferfish_poison:
                direct_effect(*player, event, out);
                break;
            case player_experience_changed:
            case player_level_reached:
                clients_.at(player->id).experience = true;
                break;
            default:
                break;
            }
        }
    }
    view_.finish_births(grants, out);
    if (player) {
        auto& view = *clients_.at(player->id).avatar;
        if (view.impulse || view.pending_hit() || view.hurt_velocity) avatar_velocity(*player, out);
    }
}
} // namespace circuit::view
