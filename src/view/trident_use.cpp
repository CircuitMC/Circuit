// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;

void Sessions::trident_report(const TraceRecord& event, net::Outbox& out) {
    using enum TraceKind;
    using Cue = server::Wire::TridentSound;
    const auto coord = [](std::uint64_t word) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(word)); };
    const auto x = coord(event.b >> 32), y = coord(event.c >> 32), z = coord(event.b);
    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(event.c));
    if (!event.a || !std::isfinite(pitch) || pitch <= 0)
        throw std::logic_error("invalid trident sound");
    const bool launch = event.kind == trident_throw_sound;
    const bool returning = event.kind == trident_return_sound;
    const bool thunder = event.kind == trident_thunder_sound;
    const auto listeners = nearby({x / 8., y / 8., z / 8.}, returning ? 160 : thunder ? 80 : 16, event.dimension);
    if (listeners.empty()) return;
    const auto seed = static_cast<std::int64_t>(sound_seed_++);
    if (launch && event.key.phase == Phase::commands) {
        // A player throws with an entity-attached sound. A drowned makes
        // a hostile sound at its own feet instead.
        for (auto id : listeners)
            if (const auto n = view_.network_id(id, {event.dimension, {event.a}}))
                out.send(id, wire_.trident_launch(*n, 0, seed));
        return;
    }
    if (event.key.phase != Phase::entities) throw std::logic_error("misplaced trident impact");
    const auto cue = launch ? Cue::drowned : returning ? Cue::loyalty : thunder ? Cue::thunder :
        event.kind == trident_ground_sound ? Cue::ground : Cue::hit;
    out.send(listeners, out.share(wire_.trident_sound(cue, x, y, z, pitch, seed)));
}

void Sessions::start_spin(const TraceRecord& event, const TraceRecord& impulse, net::Outbox& out) {
    auto key = event.key;
    ++key.seq;
    const Vec3 velocity{bits_double(impulse.a), bits_double(impulse.b), bits_double(impulse.c)};
    if (event.kind != TraceKind::trident_spin_sound || event.key.phase != Phase::commands ||
        !event.c || event.c > UINT8_MAX || impulse.kind != TraceKind::player_impulse ||
        impulse.key != key || impulse.dimension != event.dimension ||
        !std::isfinite(velocity.x) || !std::isfinite(velocity.y) || !std::isfinite(velocity.z))
        throw std::logic_error("invalid Riptide impulse");
    const auto current = online_.find({event.a, event.b});
    if (current == online_.end()) return;
    const auto& p = players_.at(current->second);
    if (p.dimension != event.dimension) return;
    const auto seed = static_cast<std::int64_t>(sound_seed_++);
    const auto tier = static_cast<std::uint8_t>(event.c);
    out.send(p.id, wire_.trident_launch(p.number, tier, seed));
    const auto watchers = followers_.find(p.id);
    if (watchers != followers_.end()) {
        const auto listeners = nearby(p.position, 16, p.dimension);
        for (const auto id : watchers->second) {
            const auto n = clients_.at(id).others.at(p.id);
            if (std::ranges::find(listeners, id) != listeners.end())
                out.send(id, wire_.trident_launch(n, tier, seed));
            // The user already predicts the thrust. Only observers get
            // the immediate velocity update on the release turn.
            out.send(id, wire_.entity_motion(n, velocity));
        }
    }
}

void Sessions::spin_pose(PlayerKey key, std::uint8_t turns, bool release, net::Outbox& out) {
    const auto current = online_.find({key.hi, key.lo});
    if (current == online_.end()) return;
    const auto& p = players_.at(current->second);
    auto& a = AvatarView::of(clients_.at(p.id).avatar);
    server::Wire::PlayerData data{};
    if (release) {
        const auto side = a.released.value_or(a.data.living.value_or(0)) & 2;
        data.living = a.data.living = static_cast<std::uint8_t>(side | 4);
        a.released.reset();
        a.hand_dirty = false;
    } else {
        a.spin_turns = turns;
        if (!turns && (a.data.living.value_or(0) & 4))
            data.living = a.data.living = static_cast<std::uint8_t>(*a.data.living & ~4);
        const auto pose = turns ? 4 : a.forced_pose ? a.forced_pose : p.sneaking && !a.flying ? 5 : 0;
        if ((turns || a.data.pose == 4) && a.data.pose != pose) data.pose = a.data.pose = pose;
    }
    if (!data.pose && !data.living) return;
    out.send(p.id, wire_.player_data(p.number, data));
    if (const auto watchers = followers_.find(p.id); watchers != followers_.end())
        for (const auto id : watchers->second)
            out.send(id, wire_.player_data(clients_.at(id).others.at(p.id), data));
}

void Sessions::prepare_frozen() {
    if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) return;
    for (const auto& [id, p] : players_) {
        auto& client = clients_.at(id);
        auto& a = client.avatar;
        // A deferred command remains in the queue until the next world
        // tick. Never count the same turn twice while waiting for it.
        if (!a || !a->spin_turns || a->spin_pending || a->trident_pending || client.transfer ||
            p.dimension != DimensionId::overworld || !commands_.can_admit(1)) continue;
        const auto admission = commands_.next_admission();
        admit(PlayerSpinTick{p.key()}, Action{id});
        a->spin_pending = admission;
    }
}

void Sessions::frozen_contact(const TridentNotice& notice, const EntityView::Shooter& shooter, net::Outbox& out) {
    using enum TraceKind;
    std::size_t staged{};
    std::vector<EntityView::BirthUpdate> drops;
    std::span<const TraceRecord> melee;
    std::uint8_t broken{};
    const auto records = std::span{notice.impacts};
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& event = records[i];
        if (event.kind == player_attack) {
            const auto& target = records[i + 1];
            auto group = records.subspan(i);
            if (target.kind == player_strike) {
                // The primary callback also visits any thorns counters.
                if (!(target.c & strike::thorns)) avatar_strike(group, out);
            } else {
                melee = group;
                melee_contact(melee, shooter, out, staged);
            }
        } else if (event.kind == entity_spawned) {
            const auto& body = prefix_->snapshot.spawned.at({event.dimension, {event.a}});
            view_.announce(event.dimension, body, out, true, &drops);
        } else if (event.kind == player_slot_changed && PlayerKey{event.a, event.b} == notice.actor &&
                   !std::uint8_t(event.c) && (event.c >> 48) >= hotbar_first && (event.c >> 48) <= offhand_slot) {
            broken = static_cast<std::uint8_t>(event.c >> 48);
        }
    }
    if (!melee.empty()) {
        if (melee[1].c & strike::killed)
            view_.animal_event({melee[1].dimension, {melee[1].a}}, out, staged, 3);
        melee_finish(melee, broken, out);
    }
    view_.finish_births(drops, out);
}

void Sessions::frozen_vitals(net::Outbox& out) {
    for (const auto& [key, status] : prefix_->spin_vitals) {
        const auto current = online_.find({key.hi, key.lo});
        if (current == online_.end()) continue;
        auto& p = players_.at(current->second);
        if (p.dimension != DimensionId::overworld) continue;
        auto& client = clients_.at(p.id);
        auto& a = AvatarView::of(client.avatar);
        if (a.impulse || a.pending_hit()) avatar_velocity(p, out);
        server::Wire::PlayerData fields{};
        if (a.data.health != status.health) fields.health = a.data.health = status.health;
        if (a.data.absorption != status.absorption)
            fields.absorption = a.data.absorption = status.absorption;
        if (fields.health || fields.absorption) {
            out.send(p.id, wire_.player_data(p.number, fields));
            if (auto it = followers_.find(p.id); it != followers_.end())
                for (auto id : it->second)
                    out.send(id, wire_.player_data(clients_.at(id).others.at(p.id), fields));
        }
        if (!client.health || std::get<0>(*client.health) != status.health ||
            std::get<1>(*client.health) != status.food ||
            (std::get<2>(*client.health) == 0) != (status.saturation == 0)) {
            client.health = std::tuple{status.health, status.food, status.saturation};
            client.health_after_slots = true;
        }
    }
    prefix_->spin_vitals.clear();
}

void Sessions::frozen_trident(const TridentNotice& notice, const EntityView::Shooter& shooter, net::Outbox& out) {
    const auto action = actions_.extract(notice.admission);
    const auto* owner = action.empty() ? nullptr : find(action.mapped().id);
    if (owner && (owner->key() != notice.actor || owner->dimension != DimensionId::overworld)) owner = nullptr;
    if (notice.tick) {
        if (!notice.impacts.empty()) frozen_contact(notice, shooter, out);
        if (owner) {
            auto& a = *clients_.at(owner->id).avatar;
            if (a.spin_pending == notice.admission) a.spin_pending.reset();
            spin_pose(notice.actor, notice.remaining, false, out);
        }
        return;
    }
    std::optional<ItemCooldown> timer;
    if (owner) {
        auto& a = *clients_.at(owner->id).avatar;
        if (a.trident_pending == notice.admission) a.trident_pending.reset();
        timer = a.cooldowns.resolve(notice.admission);
    }
    if (notice.cue) {
        const auto& event = *notice.cue;
        const EntityView::Target target{event.dimension, {event.a}};
        if (notice.impulse) start_spin(event, *notice.impulse, out);
        else {
            view_.announce(event.dimension, prefix_->snapshot.spawned.at(target), out, true, nullptr, nullptr, shooter);
            trident_report(event, out);
        }
        if (owner && timer) clients_.at(owner->id).avatar->cooldowns.start(owner->id, std::move(*timer), wire_, out);
        if (notice.impulse) {
            if (owner) {
                spin_pose(notice.actor, notice.remaining, true, out);
                // A live launch already sampled the remaining turns in avatar_publish.
                clients_.at(owner->id).avatar->spin_turns = notice.remaining;
            }
        } else view_.finish_shot(target, out);
    }
    if (owner) {
        auto& a = *clients_.at(owner->id).avatar;
        if (std::exchange(a.hand_dirty, false)) frozen_hand(*owner, a, out);
    }
}

} // namespace circuit::view
