// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/bow.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace circuit::view {
using namespace contracts;

void Sessions::crossbow_input(const Player& p, std::uint8_t slot, const ItemStack& stack,
                              gameplay::PlayerInventory& current, float yaw, float pitch) {
    auto& a = *clients_.at(p.id).avatar;
    if (a.crossbow_pending || current.slots[slot] != stack) return;
    current.avatar->held = p.held;
    const auto* data = config_.data ? config_.data->game.get() : nullptr;
    const auto action = gameplay::crossbow_use(current, slot, p.profile.game_mode == 1, data);
    if (!action) return;
    if (action->charged) {
        crossbow_command(p, slot, 0, yaw, pitch);
        return;
    }
    if (!action->ticks) return;
    // The first turn raises the hand. Loading on the newer protocol
    // happens on the first turn *after* the full charge has elapsed.
    const int turns = action->ticks + 1;
    a.use.emplace(AvatarView::Use{stack, slot, turns, turns, false});
    a.use->crossbow.emplace(action->quick_charge);
    a.hand_dirty = true;
}

void Sessions::crossbow_command(const Player& p, std::uint8_t slot, std::uint16_t ticks, float yaw, float pitch) {
    auto& c = clients_.at(p.id);
    auto& a = *c.avatar;
    if (a.crossbow_pending || !commands_.can_admit(1) || p.awaiting_position || c.correction ||
        p.profile.game_mode == 3 || (slot != offhand_slot && slot != hotbar_first + p.held) ||
        c.tool(slot).item != gameplay::items::crossbow) return;
    const auto key = p.key();
    const auto next = commands_.next_admission();
    const auto stream = gameplay::Rng::derive_seed({static_cast<std::uint64_t>(config_.hashed_seed), key.hi, key.lo, next});
    Action action{p.id};
    action.hand = slot;
    admit(PlayerCrossbow{key, slot, ticks, yaw, pitch, stream}, std::move(action));
    a.crossbow_pending = AvatarView::CrossbowInput{next, ticks == 0};
}

void Sessions::crossbow_latch(const Player& p) {
    auto& c = clients_.at(p.id);
    auto& a = *c.avatar;
    auto& use = *a.use;
    if (a.crossbow_pending || use.crossbow->loaded || use.left > 1) return;
    const auto yaw = c.motion ? c.motion->yaw : p.yaw;
    const auto pitch = c.motion ? c.motion->pitch : p.pitch;
    crossbow_command(p, use.slot, static_cast<std::uint16_t>(use.ticks - 1),
                     std::fmod(yaw, 360.f), std::clamp(pitch, -90.f, 90.f));
}

void Sessions::release_crossbow(const Player& p, net::Outbox& out) {
    auto& c = clients_.at(p.id);
    auto& a = *c.avatar;
    const auto& use = *a.use;
    const auto& held = c.tool(use.slot);
    if (held.item == gameplay::items::crossbow && (use.slot == offhand_slot || use.slot == hotbar_first + p.held)) {
        // Only releasing a successful charge starts the item cooldown.
        // A shot from a previously loaded weapon does not start it again.
        if (use.crossbow->loaded) {
            if (auto timer = ItemCooldown::for_use(held))
                a.cooldowns.start(p.id, std::move(*timer), wire_, out);
        } else {
            crossbow_latch(p);
            if (a.crossbow_pending && !a.crossbow_pending->fire)
                a.cooldowns.reserve(a.crossbow_pending->admission, held, ItemCooldown::Trigger::bow);
        }
    }
    a.release_hand();
}

void Sessions::crossbow_cue(const Player& p, server::Wire::CrossbowSound cue, float pitch, net::Outbox& out) {
    const auto listeners = nearby(p.position, 16, p.dimension);
    if (listeners.empty()) return;
    const auto eighths = [](double v) { return static_cast<std::int32_t>(8 * v); };
    out.send(listeners, out.share(wire_.crossbow_sound(cue, eighths(p.position.x), eighths(p.position.y),
        eighths(p.position.z), pitch, static_cast<std::int64_t>(sound_seed_++))));
}

void Sessions::crossbow_turn(const Player& p, AvatarView& a, net::Outbox& out) {
    auto& use = *a.use;
    if (!use.left || use.crossbow->loaded) return;
    using enum server::Wire::CrossbowSound;
    const auto elapsed = use.ticks - use.left;
    const auto duration = use.ticks - 1;
    const auto quick = use.crossbow->quick;
    --use.left;
    if (elapsed == (duration + 4) / 5)
        crossbow_cue(p, !quick ? start : quick == 1 ? quick1 : quick == 2 ? quick2 : quick3, 1.f, out);
    if (!quick && elapsed == (duration + 1) / 2) crossbow_cue(p, middle, 1.f, out);
}

void Sessions::crossbow_result(net::ConnId id, std::uint64_t admission, bool accepted) {
    auto& client = clients_.at(id);
    auto& a = *client.avatar;
    if (!a.crossbow_pending || a.crossbow_pending->admission != admission) return;
    const bool firing = a.crossbow_pending->fire;
    a.crossbow_pending.reset();
    if (!accepted) return;
    if (firing) client.resync = true;
    else if (a.use && a.use->crossbow) a.use->crossbow->loaded = true;
}

void Sessions::crossbow_loaded(const TraceRecord& event, net::Outbox& out) {
    const auto slot = static_cast<std::uint8_t>(event.c);
    if ((event.c & 0xffffff00u) || slot < hotbar_first || slot > offhand_slot || event.key.phase != Phase::commands)
        throw std::logic_error("invalid crossbow load");
    const auto who = online_.find({event.a, event.b});
    if (who == online_.end()) return;
    const auto& p = players_.at(who->second);
    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(event.c >> 32));
    if (p.dimension == event.dimension) crossbow_cue(p, server::Wire::CrossbowSound::loaded, pitch, out);
}

void Sessions::crossbow_report(const TraceRecord& event, net::Outbox& out) {
    using Cue = server::Wire::CrossbowSound;
    const auto coord = [](std::uint64_t n) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(n)); };
    const auto x = coord(event.b >> 32), z = coord(event.b), y = coord(event.c >> 32);
    const auto listeners = nearby({x / 8., y / 8., z / 8.}, 16, event.dimension);
    if (listeners.empty()) return;
    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(event.c));
    const auto cue = event.kind == TraceKind::crossbow_hit_sound ? Cue::hit : Cue::shoot;
    out.send(listeners, out.share(wire_.crossbow_sound(cue, x, y, z, pitch, static_cast<std::int64_t>(sound_seed_++))));
}

void Sessions::frozen_crossbow(const CrossbowNotice& notice, const EntityView::Shooter& shooter,
                               net::Outbox& out, std::vector<EntityView::ShotUpdate>& volley) {
    const auto action = actions_.extract(notice.admission);
    const auto* owner = action.empty() ? nullptr : find(action.mapped().id);
    std::optional<ItemCooldown> timer;
    if (owner) {
        auto& a = *clients_.at(owner->id).avatar;
        crossbow_result(owner->id, notice.admission, notice.accepted);
        timer = a.cooldowns.resolve(notice.admission);
    }
    for (const auto& e : notice.effects) {
        if (e.kind == TraceKind::crossbow_loaded) {
            crossbow_loaded(e, out);
            if (owner) {
                auto& a = *clients_.at(owner->id).avatar;
                if (timer) a.cooldowns.start(owner->id, std::move(*timer), wire_, out);
                if (std::exchange(a.hand_dirty, false)) frozen_hand(*owner, a, out);
            }
        } else if (e.kind == TraceKind::crossbow_shot_sound) {
            const auto target = EntityView::Target{e.dimension, EntityId{e.a}};
            crossbow_report(e, out);
            auto& shot = volley.emplace_back(target);
            view_.announce(e.dimension, prefix_->snapshot.spawned.at(target), out, true, &shot.rockets, nullptr, shooter);
        } else if (owner && owner->dimension == e.dimension) {
            const auto broken = wire_.entity_event(owner->number, e.c == offhand_slot ? 48 : 47);
            out.send(owner->id, broken);
            if (const auto seen = followers_.find(owner->id); seen != followers_.end())
                for (auto id : seen->second) out.send(id, broken);
        }
    }
}
} // namespace circuit::view
