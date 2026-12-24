// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include <circuit/gameplay/jukebox.hpp>
#include <circuit/gameplay/rules.hpp>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;

void Sessions::jukebox_play(const TraceRecord& e, net::Outbox& out) {
    if (e.kind != TraceKind::jukebox_playback || e.c ||
        (e.a == 1010 ? e.b > INT32_MAX : e.a != 1011 || e.b))
        throw std::logic_error("invalid jukebox playback");
    const auto p = e.pos;
    const auto ids = nearby({double(p.x), double(p.y), double(p.z)}, 64, e.dimension);
    if (!ids.empty())
        out.send(ids, out.share(wire_.level_event(static_cast<int>(e.a), {p.x, p.y, p.z}, static_cast<int>(e.b))));
}

void Sessions::check_jukebox(const Command& command, std::span<const TraceRecord> events,
                             std::span<const gameplay::Entity>& drops,
                             std::map<EntityView::Target, gameplay::Entity>& spawned, BlockUseNotice& notice) const {
    using enum TraceKind;
    const auto fail = [] { throw std::logic_error("inconsistent frozen jukebox interaction"); };
    const auto& use = contracts::get<PlayerUse>(command.body);
    if (events.front().kind == command_rejected) {
        if (events.size() != 1) fail();
        return;
    }
    if (events.front().kind != command_applied || events.size() < 4) fail();
    notice.accepted = true;
    // Start follows insertion. Ejecting a playing disc stops it before
    // clearing the slot. Ejecting a finished song emits no second stop.
    std::size_t i = 1;
    if (events[i].kind == jukebox_playback) {
        const auto& cue = events[i++];
        if (cue.pos != use.pos || cue.a != 1011 || cue.b || cue.c) fail();
        notice.cue = cue;
    }
    const auto& slot = events[i++];
    const bool insert = !slot.b;
    notice.inserted = insert;
    const auto packed = insert ? slot.c : slot.b;
    if (slot.kind != inventory_changed || slot.pos != use.pos || slot.a || packed >> 48 ||
        !(packed & 0xffff00) || (packed & 255) != 1 || (!insert && (slot.c || use.slot == offhand_slot))) fail();
    if (insert) {
        if (notice.cue || use.cooling) fail();
        const auto& cue = events[i++];
        if (cue.kind != jukebox_playback || cue.a != 1010 || cue.b > INT32_MAX || cue.c || cue.pos != use.pos) fail();
        notice.cue = cue;
    }
    bool changed = false, debit = false;
    for (; i < events.size(); ++i) {
        const auto& e = events[i];
        if (e.kind == entity_spawned) {
            if (!changed) {
                if (insert || !notice.drops.empty() || drops.empty() ||
                    drops.front().kind != gameplay::EntityKind::item) fail();
                const auto& item = drops.front().item();
                if (pack_stack(item.stack) != packed || item.pickup_delay != 10 || item.age) fail();
            }
            check_block_drop(command, events.subspan(i), drops, spawned, notice);
            i += 2;
            continue;
        }
        if (e.kind == block_changed && e.pos == use.pos) {
            if (changed || (!insert && notice.drops.empty())) fail();
            const auto prior = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.a));
            const auto next = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.b));
            if (!prior || !next || gameplay::jukebox_record(*prior) != !insert ||
                gameplay::jukebox_record(*next) != insert) fail();
            changed = true;
        } else if (e.kind == player_slot_changed) {
            if (!changed || !insert || !use.survival || debit || e.c >> 48 != use.slot) fail();
            debit = true;
        } else if (!changed || e.kind == jukebox_playback || e.kind == entity_spawn_position ||
                   e.kind == entity_spawn_velocity) fail();
    }
    if (!changed || debit != (insert && use.survival)) fail();
}

} // namespace circuit::view
