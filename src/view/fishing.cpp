// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include <circuit/contracts/fishing.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
namespace {
[[noreturn]] void malformed() { throw std::logic_error("inconsistent frozen fishing action"); }
}

void Sessions::fishing_sound(const TraceRecord& e, net::Outbox& out) {
    if (!fishing_event::sound(e)) throw std::logic_error("invalid fishing sound");
    using Cue = server::Wire::FishingSound;
    const auto cue = e.kind == TraceKind::fishing_cast ? Cue::cast : e.kind == TraceKind::fishing_reel ? Cue::reel :
                     e.kind == TraceKind::fishing_bite ? Cue::bite : Cue::splash;
    const bool entry = cue == Cue::splash;
    const auto eighth = [](std::uint64_t n) { return static_cast<std::int32_t>(n) / 8.; };
    const auto at = entry ? contact_position::origin(e) : Vec3{eighth(e.b >> 32), eighth(e.c >> 32), eighth(e.b)};
    const auto pitch = fishing_event::lower(entry ? e.b : e.c);
    const auto volume = entry ? fishing_event::lower(e.b >> 32) : cue == Cue::cast ? .5f : cue == Cue::bite ? .25f : 1.f;
    const auto listeners = nearby(at, 16, e.dimension);
    if (listeners.empty()) return;
    const auto unit = [](double n) { return static_cast<std::int32_t>(8 * n); };
    const auto seed = static_cast<std::int64_t>(sound_seed_++);
    out.send(listeners, out.share(wire_.fishing_sound(cue, unit(at.x), unit(at.y), unit(at.z), volume, pitch, seed)));
}

void Sessions::fishing_particles(const TraceRecord& sound, const TraceRecord& point, net::Outbox& out) {
    const auto at = fishing_event::particles(sound, point);
    if (!at) throw std::logic_error("invalid fishing particles");
    const Vec3 center{at->x, at->y + .5, at->z};
    const auto viewers = nearby(center, 32, point.dimension);
    if (viewers.empty()) return;
    using Particle = server::Wire::Particle;
    for (auto type : {Particle::bubble, Particle::fishing})
        out.send(viewers, out.share(wire_.particles(type, center, {.25, 0, .25}, .2f, 6)));
}

void Sessions::check_rod(const PlayerFishing& use, std::span<const TraceRecord> events,
                         std::span<const gameplay::Entity>& births, std::set<EntityView::Target>& removed,
                         std::map<EntityView::Target, gameplay::Entity>& spawned) const {
    using enum TraceKind;
    using Kind = gameplay::EntityKind;
    if (events.empty()) malformed();
    if (events.front().kind == command_rejected) {
        if (events.size() != 1) malformed();
        return;
    }
    if (events.front().kind != command_applied || events.size() < 2) malformed();
    auto key = events.front().key;
    const auto level = events.front().dimension;
    for (const auto& e : events.subspan(1)) {
        if (key.seq == UINT32_MAX) malformed();
        ++key.seq;
        if (e.key != key || e.dimension != level) malformed();
    }
    std::size_t i = 1;
    const auto at = [&](TraceKind kind) { return i < events.size() && events[i].kind == kind; };
    const auto spawn = [&](Kind kind) -> const gameplay::Entity& {
        if (births.empty() || i + 2 >= events.size() || !at(entity_spawned)) malformed();
        auto body = births.front();
        if (kind == Kind::experience_orb && body.kind == kind && body.matches_kind()) {
            // The saved appearance was captured just before launching the reward.
            if (body.seeded || body.velocity != Vec3{}) malformed();
            gameplay::launch_orb(body, bundle_.rules->orbs);
        }
        const auto& born = events[i];
        const auto same = [&](const TraceRecord& e, TraceKind expected, Vec3 v) {
            return e.kind == expected && e.pos == born.pos && e.a == double_bits(v.x) &&
                   e.b == double_bits(v.y) && e.c == double_bits(v.z);
        };
        const EntityView::Target target{level, body.id};
        if (!born.a || born.a == UINT64_MAX || born.a != body.id.value || body.kind != kind ||
            !body.matches_kind() || !body.has_active_kind(portal_rules) || gameplay::entity_payload_fault(body) ||
            born.c != std::to_underlying(kind) || born.b != gameplay::entity_payload(body) ||
            !within_border(body.position) || !gameplay::entity_level(bundle_, bundle_.shape(level), body.position.y) ||
            !finite(body.velocity) || born.pos != block_of(body.position) || body.tick_count || body.returns ||
            !same(events[i + 1], entity_spawn_position, body.position) ||
            !same(events[i + 2], entity_spawn_velocity, body.velocity) ||
            removed.contains(target) || (prefix_ && (prefix_->snapshot.spawned.contains(target) ||
                                                     prefix_->snapshot.captured.contains(target))) ||
            !spawned.emplace(target, body).second) malformed();
        i += 3;
        births = births.subspan(1);
        return spawned.at(target);
    };
    if (at(fishing_cast)) {
        const auto& cue = events[i++];
        const auto& hook = spawn(Kind::fishing_bobber);
        const auto& line = hook.fishing();
        if (i != events.size() || !fishing_event::sound(cue) || cue.a != hook.id.value ||
            line.owner != use.player || line.state != gameplay::FishingState::flying || line.attached() ||
            line.ground_ticks || line.left_owner || hook.on_ground) malformed();
        return;
    }
    const TraceRecord* pull{};
    const gameplay::Entity* fish{};
    if (at(fishing_pull)) {
        pull = &events[i++];
        if (PlayerKey{pull->b, pull->c} == use.player) malformed();
    } else if (at(entity_spawned)) {
        fish = &spawn(Kind::item);
        const auto& reward = spawn(Kind::experience_orb);
        if (fish->item().age || fish->item().pickup_delay || fish->item().stack.empty() ||
            reward.id.value != fish->id.value + 1 || reward.orb().experience < 1 ||
            reward.orb().experience > 6 || reward.orb().orbs != 1) malformed();
    }
    if (!at(entity_removed)) malformed();
    const auto& gone = events[i++];
    const EntityView::Target dead{level, {gone.a}};
    if (!gone.a || gone.a == UINT64_MAX || gone.c || gone.b != std::to_underlying(gameplay::RemovalReason::despawned) ||
        (pull && (pull->a != gone.a || pull->pos != gone.pos)) ||
        (fish && (fish->id.value <= gone.a || block_of(fish->position) != gone.pos)) ||
        !removed.insert(dead).second || (prefix_ && prefix_->snapshot.captured.contains(dead))) malformed();
    const auto verify = [&](const auto& table) {
        if (const auto it = table.find(dead); it != table.end() &&
            (it->second.kind != Kind::fishing_bobber || it->second.fishing().owner != use.player ||
             block_of(it->second.position) != gone.pos || pull || fish)) malformed();
    };
    verify(spawned);
    if (prefix_) verify(prefix_->snapshot.spawned);
    // A line already out of range is detached without reeling or wear.
    if (i == events.size() && !pull && !fish) return;
    const bool broken = at(player_bow_broken);
    if (broken) {
        const auto& cue = events[i++];
        if (PlayerKey{cue.a, cue.b} != use.player || cue.c != use.slot) malformed();
    }
    if (!at(fishing_reel) || events[i].a != gone.a || !fishing_event::sound(events[i])) malformed();
    ++i;
    if (pull && !pull->b && !pull->c) {
        if (i + 2 > events.size()) malformed();
        const auto speed = fishing_event::impulse(events.subspan(1, i + 1));
        if (!speed || !gameplay::valid_velocity(*speed)) malformed();
        i += 2;
    }
    if (at(player_slot_changed)) {
        const auto& change = events[i++];
        const auto payload = change.c & ((std::uint64_t{1} << 48) - 1);
        if (PlayerKey{change.a, change.b} != use.player || change.c >> 48 != use.slot || broken != !payload) malformed();
    } else if (broken) malformed();
    if (i != events.size()) malformed();
}

void EntityView::fishing_motion(std::span<const TraceRecord> records, net::Outbox& out, std::size_t& staged) {
    // Status 31 handles the local player. Non-player targets also receive their
    // actual post-pull velocity after the line is retired and the reel sounds.
    const std::size_t size = records.size();
    const unsigned count = size >= 6 && records[size - 4].kind == TraceKind::player_bow_broken ? 6 : 5;
    if (size < count) throw std::logic_error("truncated fishing pull");
    const auto speed = fishing_event::impulse(records.last(count));
    if (!speed || !gameplay::valid_velocity(*speed)) throw std::logic_error("inconsistent fishing pull");
    const auto& identity = records[size - 2];
    const Target target{identity.dimension, {identity.b}};
    const auto seen = subscribers_.find(target);
    if (seen == subscribers_.end()) return;
    for (auto peer : seen->second) {
        const auto id = network_id(peer, target);
        if (!id) continue;
        out.send(peer, wire_.entity_motion(*id, *speed));
        auto& candidate = observers_.at(slot(peer)).candidates.at(target.second);
        if (candidate.walk) candidate.walk->sent = *speed;
        if (candidate.wound) candidate.wound->sent = *speed;
        if (++staged == 4096) {
            out.flush();
            staged = 0;
        }
    }
}

void Sessions::frozen_rod(const RodNotice& notice, const EntityView::Shooter& shooter, net::Outbox& out,
                          std::vector<EntityView::BirthUpdate>& items, std::size_t& staged) {
    using enum TraceKind;
    const auto action = actions_.extract(notice.admission);
    const auto* owner = action.empty() ? nullptr : find(action.mapped().id);
    if (owner) {
        auto& client = clients_.at(owner->id);
        const bool applied = notice.events.front().kind == command_applied;
        if (!applied) client.resync = true;
        if (client.avatar) {
            auto timer = client.avatar->cooldowns.resolve(notice.admission);
            if (applied && timer) client.avatar->cooldowns.start(owner->id, std::move(*timer), wire_, out);
        }
    }
    for (std::size_t i = 0; i < notice.events.size(); ++i) {
        const auto& e = notice.events[i];
        const EntityView::Target target{e.dimension, {e.a}};
        if (e.kind == fishing_cast || e.kind == fishing_reel) fishing_sound(e, out);
        else if (e.kind == fishing_pull) view_.burst_throw(target, out, staged, 31);
        else if (e.kind == fishing_impulse) view_.fishing_motion(std::span{notice.events}.first(i + 1), out, staged);
        else if (e.kind == entity_spawned)
            view_.announce(e.dimension, prefix_->snapshot.spawned.at(target), out, true, &items, nullptr, shooter);
        else if (e.kind == entity_removed) (void)view_.retire(target, out, {});
        else if (e.kind == player_bow_broken) {
            const auto found = online_.find({e.a, e.b});
            if (found == online_.end()) continue;
            const auto& player = players_.at(found->second);
            if (player.dimension != e.dimension) continue;
            const auto broken = wire_.entity_event(player.number, e.c == offhand_slot ? 48 : 47);
            out.send(player.id, broken);
            if (const auto seen = followers_.find(player.id); seen != followers_.end())
                for (auto peer : seen->second) out.send(peer, broken);
        }
    }
}

} // namespace circuit::view
