// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_feedback.hpp"
#include <circuit/gameplay/copper_bulb.hpp>
#include <circuit/gameplay/plain_placement.hpp>
#include <circuit/gameplay/campfire.hpp>
#include <circuit/gameplay/editor_cell.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/contracts/trial_event.hpp>
#include <circuit/gameplay/scaffolding.hpp>
#include "avatar.hpp"
#include <circuit/contracts/decorated_pot.hpp>
#include <circuit/gameplay/flower_pot.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rules.hpp>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;

void Sessions::check_block_drop(const Command& command, std::span<const TraceRecord> events,
                                std::span<const gameplay::Entity>& drops,
                                std::map<EntityView::Target, gameplay::Entity>& spawned,
                                BlockUseNotice& notice) const {
    using enum TraceKind;
    const auto fail = [] { throw std::logic_error("inconsistent frozen block drop"); };
    const auto& e = events.front();
    if (drops.empty() || events.size() < 3 || events[1].key.seq != e.key.seq + 1 ||
        events[2].key.seq != e.key.seq + 2) fail();
    const auto& body = drops.front();
    const EntityView::Target target{command.dimension, body.id};
    const auto matches = [&](const TraceRecord& r, Vec3 v) {
        return r.pos == e.pos && r.a == double_bits(v.x) && r.b == double_bits(v.y) && r.c == double_bits(v.z);
    };
    if (!e.a || body.kind != gameplay::EntityKind::item || body.item().stack.empty() ||
        e.a != body.id.value || e.c != std::to_underlying(body.kind) || e.b != gameplay::entity_payload(body) ||
        !within_border(body.position) || e.pos != block_of(body.position) ||
        events[1].kind != entity_spawn_position || !matches(events[1], body.position) ||
        events[2].kind != entity_spawn_velocity || !matches(events[2], body.velocity) ||
        (prefix_ && prefix_->snapshot.spawned.contains(target)) || !spawned.emplace(target, body).second) fail();
    notice.drops.push_back(target);
    drops = drops.subspan(1);
}

void Sessions::play_pot(const TraceRecord& e, net::Outbox& out) {
    if (e.key.phase != Phase::commands || !gameplay::in_world(bundle_.shape(e.dimension), e.pos))
        throw std::logic_error("invalid decorated pot use location");
    const auto bytes = wire_.pot_sound(e, static_cast<std::int64_t>(sound_seed_++));
    const auto p = e.pos;
    const auto listeners = nearby({p.x + .5, p.y + .5, p.z + .5}, 16, e.dimension);
    if (!listeners.empty()) out.send(listeners, out.share(bytes));
    if (e.a == 1) {
        const Vec3 at{p.x + .5, p.y + 1.2, p.z + .5};
        const auto viewers = nearby(at, 32, e.dimension);
        if (!viewers.empty()) out.send(viewers, out.share(wire_.particles(
            server::Wire::Particle::dust_plume, at, {}, 0, 7)));
    }
}

void Sessions::play_brush(const TraceRecord& e, net::Outbox& out, bool excavated) {
    using enum TraceKind;
    const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.a));
    const auto p = e.pos;
    const Vec3 at{p.x + .5, p.y + .5, p.z + .5};
    if (!state || state->is_air() || !gameplay::in_world(bundle_.shape(e.dimension), p) ||
        (e.kind != brush_shatter && e.key.phase != Phase::commands))
        throw std::logic_error("invalid brush event");
    if (e.kind == brush_stroke) {
        if ((e.a >> 32) > 5 || (!e.b && !e.c)) throw std::logic_error("invalid brush stroke");
        auto ids = nearby(at, 16, e.dimension);
        std::erase_if(ids, [&](auto id) { return players_.at(id).key() == PlayerKey{e.b, e.c}; });
        if (!ids.empty()) {
            protocol::Writer holder;
            int sound = 201;
            if (gameplay::brushable(*state)) {
                const auto block = gameplay::registry::block_of(state->registry_state());
                sound = gameplay::registry::game_name(*block) == "suspicious_sand" ? 202 : 203;
            }
            holder.varint(sound);
            out.send(ids, out.share(wire_.consume_sound(holder.bytes(), at, 1, 1,
                static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::block)));
        }
        if (!excavated) return;
    } else if (e.a > UINT32_MAX || e.b || e.c || (e.kind != brush_complete && e.kind != brush_shatter))
        throw std::logic_error("invalid brush result");
    if (!gameplay::brushable(*state)) throw std::logic_error("not a brushable block");
    const auto ids = nearby(at, 64, e.dimension);
    if (!ids.empty()) out.send(ids, out.share(wire_.level_event(e.kind == brush_shatter ? 2001 : 3008,
                                                               {p.x, p.y, p.z}, palette().wire(*state))));
}

void Sessions::check_brush(const Command& command, std::span<const TraceRecord> events,
                           std::span<const gameplay::Entity>& drops,
                           std::map<EntityView::Target, gameplay::Entity>& spawned, BlockUseNotice& notice) const {
    using enum TraceKind;
    const auto& use = contracts::get<PlayerUse>(command.body);
    const auto fail = [] { throw std::logic_error("inconsistent frozen excavation"); };
    if (events.empty()) fail();
    if (events.front().kind == command_rejected) {
        if (events.size() != 1) fail();
        return;
    }
    if (events.front().kind != command_applied || events.size() < 2 || !(use.reach & 1) || use.cooling ||
        !gameplay::in_world(bundle_.shape(command.dimension), use.pos)) fail();
    const auto& stroke = events[1];
    const auto raw = static_cast<std::uint32_t>(stroke.a);
    const auto before = gameplay::BlockState::decode(raw);
    if (stroke.kind != brush_stroke || stroke.pos != use.pos || (stroke.a >> 32) != std::to_underlying(use.face) ||
        PlayerKey{stroke.b, stroke.c} != use.player || !before || before->is_air()) fail();
    bool changed{}, finished{}, debited{};
    for (std::size_t i = 2; i < events.size(); ++i) {
        const auto& e = events[i];
        if (e.kind == brush_complete) {
            if (finished || changed || !gameplay::brushable(*before) || e.pos != use.pos ||
                e.a != raw || e.b || e.c) fail();
            finished = true;
        } else if (e.kind == entity_spawned && e.c == std::to_underlying(gameplay::EntityKind::item)) {
            if (!finished) {
                if (!notice.drops.empty() || drops.empty() || !gameplay::brushable(*before) ||
                    drops.front().velocity != Vec3{} || drops.front().item().pickup_delay) fail();
                const auto& p = drops.front().position;
                const auto delta = [](int a, int b) { return std::abs(static_cast<std::int64_t>(a) - b); };
                const auto d = delta(e.pos.x, use.pos.x) + delta(e.pos.y, use.pos.y) + delta(e.pos.z, use.pos.z);
                if (d != 1 || p != Vec3{e.pos.x + .5, e.pos.y + .625, e.pos.z + .5}) fail();
            }
            check_block_drop(command, events.subspan(i), drops, spawned, notice);
            i += 2;
        } else if (e.kind == block_changed && e.pos == use.pos) {
            const auto next = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.b));
            if (changed || !gameplay::brushable(*before) || e.a != raw || !next || !next->is(gameplay::BlockType::other) ||
                e.b > UINT32_MAX) fail();
            const auto old = gameplay::registry::game_name(*gameplay::registry::block_of(before->registry_state()));
            const auto name = gameplay::registry::game_name(*gameplay::registry::block_of(next->registry_state()));
            if (name != (finished ? old.substr(std::string_view("suspicious_").size()) : old)) fail();
            changed = true;
        } else if (e.kind == player_slot_changed) {
            if (!finished || !changed || !use.survival || debited || e.c >> 48 != use.slot ||
                PlayerKey{e.a, e.b} != use.player) fail();
            debited = true;
        } else if (e.kind == brush_stroke || e.kind == brush_shatter || e.kind == inventory_changed) fail();
    }
    if (finished ? !changed : !notice.drops.empty()) fail();
    notice.cue = stroke;
    notice.accepted = true;
    notice.excavated = finished;
}

void Sessions::check_trial_use(const Command& command, std::span<const TraceRecord> events,
                               BlockUseNotice& notice) const {
    using enum TraceKind;
    const auto& use = contracts::get<PlayerUse>(command.body);
    const auto fail = [] { throw std::logic_error("inconsistent frozen trial interaction"); };
    if (events.empty()) fail();
    if (events.front().kind == command_rejected) {
        if (events.size() != 1) fail();
        return;
    }
    if (events.front().kind != command_applied || !(use.reach & 1) || use.cooling || use.sneaking ||
        !gameplay::in_world(bundle_.shape(command.dimension), use.pos)) fail();
    bool changed{}, debited{}, unlock{};
    for (const auto& e : events.subspan(1)) {
        if (e.kind == trial_sound) {
            if (!use.vault_key_only || notice.cue || e.pos != use.pos || changed || !contracts::trial_event::sound(e)) fail();
            notice.cue = e;
            unlock = e.a == std::to_underlying(contracts::trial_event::Sound::unlock);
        } else if (e.kind == block_changed || e.kind == trial_update) {
            const auto raw = e.kind == block_changed ? e.b : e.a;
            const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(raw));
            if (changed || raw > UINT32_MAX || !state || e.pos != use.pos || !gameplay::trial_cell::block(*state)) fail();
            const auto to = gameplay::trial_cell::read(*state);
            if (use.trial_egg_only) {
                if (to.kind != gameplay::trial_cell::Kind::spawner ||
                    to.phase != gameplay::trial_cell::Phase::inactive || to.ominous) fail();
            } else if (!unlock || e.kind != block_changed || to.kind != gameplay::trial_cell::Kind::vault ||
                       to.phase != gameplay::trial_cell::Phase::unlocking) fail();
            if (e.kind == block_changed) {
                const auto old = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.a));
                if (e.a > UINT32_MAX || !old || gameplay::trial_cell::kind(*old) != to.kind) fail();
                const auto from = gameplay::trial_cell::read(*old);
                if (unlock && (from.phase != gameplay::trial_cell::Phase::active || from.ominous != to.ominous)) fail();
            } else if (e.b || e.c) fail();
            changed = true;
        } else if (e.kind == player_slot_changed) {
            if (!changed || debited || !use.survival || PlayerKey{e.a, e.b} != use.player || e.c >> 48 != use.slot) fail();
            debited = true;
        } else if (e.kind == entity_spawned || e.kind == entity_spawn_position || e.kind == entity_spawn_velocity ||
                   e.kind == inventory_changed || e.kind == trial_omen || e.kind == TraceKind::trial_event) fail();
    }
    // A repeated bad key inside the failure window is an accepted no-op.
    if (changed != (use.trial_egg_only || unlock) || debited != (changed && use.survival)) fail();
    notice.accepted = true;
    notice.inserted = changed;
}

void Sessions::check_pot_use(const Command& command, std::span<const TraceRecord> events,
                             BlockUseNotice& notice) const {
    using enum TraceKind;
    const auto fail = [] { throw std::logic_error("inconsistent frozen decorated pot use"); };
    const auto& use = contracts::get<PlayerUse>(command.body);
    if (events.empty()) fail();
    if (events.front().kind == command_rejected) {
        if (events.size() != 1) fail();
        return;
    }
    if (events.front().kind != command_applied || events.size() < 2 || !(use.reach & 1) ||
        !gameplay::in_world(bundle_.shape(command.dimension), use.pos)) fail();
    const bool inserted = events[1].kind == inventory_changed;
    std::size_t i = inserted ? 2 : 1;
    if (i >= events.size()) fail();
    const auto& cue = events[i++];
    if (cue.kind != decorated_pot_use || !pot::valid(cue) || cue.pos != use.pos || inserted != (cue.a == 1)) fail();
    if (inserted) {
        const auto& change = events[1];
        if (use.cooling || change.pos != use.pos || change.a || change.c >> 48 ||
            !gameplay::items::valid(static_cast<std::uint16_t>(change.c >> 8)) || (change.c & 255) != cue.b ||
            change.b != (cue.b == 1 ? pack_stack({}) : change.c - 1)) fail();
        if (use.survival) {
            if (i >= events.size()) fail();
            const auto& debit = events[i++];
            const auto left = debit.c & ((std::uint64_t{1} << 48) - 1);
            if (debit.kind != player_slot_changed || PlayerKey{debit.a, debit.b} != use.player ||
                debit.c >> 48 != use.slot || (left != pack_stack({}) &&
                ((left >> 8) != (change.c >> 8) || !(left & 255) || (left & 255) >= cue.c))) fail();
        }
        while (i < events.size() && events[i].kind == tick_scheduled) {
            const auto& tick = events[i++];
            const auto code = (static_cast<std::uint64_t>(TickList::block) << 8) |
                              std::to_underlying(gameplay::BlockType::comparator);
            if (tick.a != code || !gameplay::in_world(bundle_.shape(command.dimension), tick.pos) ||
                (tick.c != 127 && tick.c != 128)) fail();
        }
    } else if (use.slot == offhand_slot) fail();
    // A prior use may have already queued this same pot and result.
    if (i < events.size()) {
        const auto& event = events[i++];
        if (event.kind != block_event_queued || event.pos != use.pos ||
            event.a != std::to_underlying(gameplay::BlockType::other) || event.b != 2 || event.c != !inserted) fail();
    }
    if (i != events.size()) fail();
    notice.accepted = true;
    notice.inserted = inserted;
    notice.cue = cue;
}

void Sessions::play_hook(const TraceRecord& e, net::Outbox& out) {
    if (!gameplay::in_world(bundle_.shape(e.dimension), e.pos)) throw std::logic_error("invalid hook location");
    const auto bytes = wire_.hook_sound(e, static_cast<std::int64_t>(sound_seed_++));
    const auto p = e.pos;
    const auto listeners = nearby({p.x + .5, p.y + .5, p.z + .5}, 16, e.dimension);
    if (!listeners.empty()) out.send(listeners, out.share(bytes));
}

void Sessions::check_surface_use(const Command& command, std::span<const TraceRecord> events,
                              std::span<const gameplay::Entity>& drops,
                              std::map<EntityView::Target, gameplay::Entity>& spawned,
                              BlockUseNotice& notice) const {
    using enum TraceKind;
    const auto fail = [] { throw std::logic_error("inconsistent frozen surface placement"); };
    const auto& use = contracts::get<PlayerUse>(command.body);
    if (events.front().kind == command_rejected) {
        if (events.size() != 1) fail();
        return;
    }
    if (use.cook_only) {
        if (!(use.reach & 1) || use.sneaking || use.cooling ||
            events.front().kind != command_applied || events.size() != (use.survival ? 4u : 3u)) fail();
        const auto& move = events[1];
        const auto& cue = events[2];
        if (move.kind != inventory_changed || move.pos != use.pos || move.a >= 4 || move.b ||
            cue.kind != campfire_slot || cue.pos != use.pos || cue.a != move.a || cue.b != move.c ||
            (cue.b & 255) != 1 || cue.b >> 48 || cue.key.seq != move.key.seq + 1) fail();
        if (use.survival) {
            const auto& debit = events[3];
            if (debit.kind != player_slot_changed || debit.c >> 48 != use.slot ||
                PlayerKey{debit.a, debit.b} != use.player ||
                ((debit.c & 255) && (debit.c & 0xffffffffff00ULL) != (cue.b & ~255ULL))) fail();
        }
        notice.accepted = notice.inserted = true;
        return;
    }
    if (use.ring_bell_only) {
        if (!(use.reach & 1) || use.slot == offhand_slot || !is_horizontal(use.face) || use.cursor_y > .8124f ||
            events.front().kind != command_applied || (events.size() != 2 && events.size() != 3) ||
            events.back().kind != bell_sound || events.back().a || events.back().pos != use.pos) fail();
        // There is no queue record when this face is already pending.
        if (events.size() == 3) {
            const auto& queue = events[1];
            if (queue.kind != block_event_queued || queue.pos != use.pos ||
                queue.a != std::to_underlying(gameplay::BlockType::other) || queue.b != 3 ||
                queue.c != std::to_underlying(use.face)) fail();
        }
        notice.accepted = true;
        return;
    }
    std::size_t i = 1;
    if (events.front().kind != command_applied || events.size() < (use.survival ? 3u : 2u) ||
        (!use.scaffold_only && !(use.reach & 2)) || use.cooling) fail();
    const auto& placed = events[i + (use.survival ? 1 : 0)];
    const auto previous = gameplay::BlockState::decode(static_cast<std::uint32_t>(placed.a));
    const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(placed.b));
    if (placed.kind != block_changed || !previous || !state || !state->is(gameplay::BlockType::other)) fail();
    if (use.scaffold_only) {
        if (placed.a >> 32 || placed.b >> 32 || !gameplay::block_replaceable(*previous) ||
            !gameplay::scaffold::present(*state)) fail();
        const auto& shape = bundle_.shape(command.dimension);
        if (!gameplay::in_world(shape, placed.pos) || !gameplay::in_world(shape, use.pos)) fail();
        const bool adjacent = (use.reach & 2) && placed.pos == use.pos.relative(use.face);
        if (!adjacent) {
            const auto dir = gameplay::scaffold::extension(use);
            const auto axis = offset(dir);
            const auto steps = (placed.pos.x - use.pos.x) * axis.dx + (placed.pos.y - use.pos.y) * axis.dy +
                               (placed.pos.z - use.pos.z) * axis.dz;
            if (!(use.reach & 1) || steps <= 0 || (is_horizontal(dir) && steps > 7) ||
                use.pos.relative(dir, steps) != placed.pos) fail();
        }
    } else if (placed.pos != use.pos.relative(use.face) ||
               !gameplay::plain_placement_destination(use.place_item, *previous)) fail();
    const auto type = gameplay::registry::block_of(state->registry_state());
    if (!type) fail();
    const auto name = gameplay::registry::game_name(*type);
    std::uint16_t item{};
    if (use.scaffold_only) {
        item = gameplay::items::scaffolding;
        const auto& sound = events.back();
        if (sound.kind != scaffold_place || sound.a != placed.b || sound.pos != placed.pos ||
            PlayerKey{sound.b, sound.c} != use.player) fail();
    } else if (use.place_sign_only) {
        if (!gameplay::is_sign(*state) || events.size() < (use.survival ? 5u : 4u) ||
            events[events.size() - 2].a != placed.b || placed.a >> 32 || placed.b >> 32) fail();
        auto base = std::string(name);
        if (auto at = base.find("wall_"); at != std::string::npos) base.erase(at, 5);
        item = gameplay::items::by_name("minecraft:" + base).value_or(0);
        if (!item || !gameplay::sign_item(item)) fail();
    } else if (use.place_campfire_only) {
        if (!gameplay::is_campfire(*state)) fail();
        item = name == "campfire" ? gameplay::items::campfire : gameplay::items::soul_campfire;
        const auto& sound = events.back();
        if (sound.kind != campfire_sound || sound.a != 1 || sound.pos != placed.pos ||
            PlayerKey{sound.b, sound.c} != use.player) fail();
    } else if (use.place_item) {
        item = use.place_item;
        if (placed.a > UINT32_MAX || placed.b > UINT32_MAX || placed.c || !(use.free & 2) ||
            !gameplay::plain_placement_matches(item, *state)) fail();
        if (item == gameplay::items::dried_ghast) {
            const auto& sound = events.back();
            if (bundle_.protocol != 772 || sound.kind != ghast_hydration || sound.pos != placed.pos ||
                sound.a != (gameplay::waterlogged_block(*state) ? 5u : 4u) ||
                PlayerKey{sound.b, sound.c} != use.player) fail();
        } else if (gameplay::bulb::present(*state)) {
            const auto& sound = events.back();
            if (sound.kind != copper_bulb_sound || sound.a != 2 || sound.pos != placed.pos ||
                PlayerKey{sound.b, sound.c} != use.player) fail();
        } else if (gameplay::conduit::block(*state)) {
            const auto& sound = events.back();
            if (sound.kind != conduit_place || sound.a != placed.b || sound.pos != placed.pos ||
                PlayerKey{sound.b, sound.c} != use.player) fail();
        }
    } else if (use.mount_bell_only) {
        if (name != "bell") fail();
        item = gameplay::items::bell;
        const auto& sound = events.back();
        if (sound.kind != bell_sound || sound.a != 1 || sound.pos != placed.pos ||
            PlayerKey{sound.b, sound.c} != use.player) fail();
    } else if (use.sponge_only) {
        if (name != "sponge" && name != "wet_sponge") fail();
        item = name == "sponge" ? gameplay::items::sponge : gameplay::items::wet_sponge;
        const auto& sound = events.back();
        if (sound.kind != sponge_sound || sound.a < 2 || sound.pos != placed.pos ||
            PlayerKey{sound.b, sound.c} != use.player) fail();
    } else {
        if (!use.tripwire_only || (name != "tripwire" && (name != "tripwire_hook" || !is_horizontal(use.face)))) fail();
        item = name == "tripwire" ? gameplay::items::string : gameplay::items::tripwire_hook;
    }
    if (use.survival) {
        const auto& debit = events[i++];
        const auto id = static_cast<std::uint16_t>(debit.c >> 8);
        if (debit.kind != player_slot_changed || debit.c >> 48 != use.slot || PlayerKey{debit.a, debit.b} != use.player ||
            (id && id != item) ||
            !!id != !!(debit.c & 255)) fail();
    }
    for (++i; i < events.size(); ++i) {
        const auto kind = events[i].kind;
        if (kind == entity_spawned) {
            check_block_drop(command, events.subspan(i), drops, spawned, notice);
            i += 2;
        } else if (kind == player_slot_changed || kind == entity_spawn_position || kind == entity_spawn_velocity)
            fail();
    }
    notice.accepted = notice.inserted = true;
}

void Sessions::check_flower_pot(const Command& command, std::span<const TraceRecord> events,
                                std::span<const gameplay::Entity>& drops,
                                std::map<EntityView::Target, gameplay::Entity>& spawned,
                                BlockUseNotice& notice) const {
    using enum TraceKind;
    const auto fail = [] { throw std::logic_error("inconsistent frozen flower pot interaction"); };
    const auto& use = contracts::get<PlayerUse>(command.body);
    if (events.front().kind == command_rejected) {
        if (events.size() != 1) fail();
        return;
    }
    if (events.front().kind != command_applied || events.size() < 2) fail();
    const auto plant = [&](std::uint64_t raw) {
        const auto s = gameplay::BlockState::decode(static_cast<std::uint32_t>(raw));
        const auto item = s ? gameplay::flower_pot::contents(*s) : std::nullopt;
        if (!item) fail();
        return *item;
    };
    // A removal returns a plain plant before the pot changes. Insertion
    // debits the held stack after the change, except in creative mode.
    bool changed = false, inventory = false;
    std::uint16_t returned{}, planted{};
    for (std::size_t i = 1; i < events.size(); ++i) {
        const auto& e = events[i];
        if (e.kind == entity_spawned) {
            if (!changed) {
                if (inventory || !notice.drops.empty() || drops.empty() ||
                    drops.front().kind != gameplay::EntityKind::item) fail();
                const auto& item = drops.front().item();
                returned = item.stack.item;
                if (!returned || item.stack != ItemStack{returned, 1} || item.pickup_delay != 40 || item.age) fail();
            }
            check_block_drop(command, events.subspan(i), drops, spawned, notice);
            i += 2;
        } else if (e.kind == block_changed && e.pos == use.pos) {
            if (changed) fail();
            const auto before = plant(e.a);
            planted = plant(e.b);
            if (before != returned || !!before == !!planted ||
                (before && use.slot == offhand_slot) || (planted && use.cooling)) fail();
            changed = true;
        } else if (e.kind == player_slot_changed) {
            const auto slot = e.c >> 48;
            const auto id = static_cast<std::uint16_t>(e.c >> 8);
            const auto count = static_cast<std::uint8_t>(e.c);
            if (inventory || PlayerKey{e.a, e.b} != use.player || slot < 9 || slot > offhand_slot) fail();
            if (changed) {
                if (!planted || !use.survival || slot != use.slot || (id && id != planted) || !!id != !!count) fail();
            } else {
                if (!notice.drops.empty() || !id || !count ||
                    e.c != ((slot << 48) | pack_stack({id, count}))) fail();
                returned = id;
            }
            inventory = true;
        } else if (!changed || e.kind == entity_spawn_position || e.kind == entity_spawn_velocity ||
                   e.kind == inventory_changed) fail();
    }
    if (!changed || (planted && inventory != use.survival)) fail();
    notice.accepted = true;
    notice.inserted = planted != 0;
}

void Sessions::frozen_block_use(const BlockUseNotice& notice, const runtime::Engine& engine,
                              net::Outbox& out, std::vector<EntityView::BirthUpdate>& items) {
    if (notice.admission) {
        const auto action = actions_.extract(notice.admission);
        if (!action.empty() && find(action.mapped().id)) {
            const auto owner = action.mapped().id;
            if (notice.accepted && action.mapped().command_edit)
                out.send(owner, wire_.system_chat(command_feedback::translated("advMode.setCommand.success",
                    command_feedback::strings({*action.mapped().command_edit}))));
            if (notice.cue && notice.cue->kind == TraceKind::editor_answer)
                answer_editor(owner, static_cast<editor::Answer>(notice.cue->a), action.mapped().editor_name, out);
            auto& client = clients_.at(owner);
            if (!notice.accepted) client.resync = true;
            if (client.pending_wear.through == notice.admission) client.pending_wear = {};
            if (client.pending_hands && client.pending_hands->through == notice.admission) {
                client.pending_hands.reset();
                client.refresh_hands = true;
            }
            if (client.avatar) {
                auto timer = client.avatar->cooldowns.resolve(notice.admission);
                if (timer && notice.inserted)
                    client.avatar->cooldowns.start(owner, std::move(*timer), wire_, out);
            }
            for (const auto p : action.mapped().correct) correct(engine, out, owner, p);
        }
    }
    if (notice.cue && (notice.cue->kind == TraceKind::sign_action || notice.cue->kind == TraceKind::sign_open))
        play_sign(*notice.cue, out);
    else if (notice.cue && notice.cue->kind == TraceKind::level_event && notice.cue->a == 3007) {
        const auto p = notice.cue->pos;
        const auto viewers = nearby({p.x + .5, p.y + .5, p.z + .5}, 64, notice.cue->dimension);
        if (!viewers.empty()) out.send(viewers, out.share(wire_.level_event(3007, {p.x, p.y, p.z}, 0)));
    } else if (notice.cue && notice.cue->kind == TraceKind::copper_bulb_sound) play_bulb(*notice.cue, out);
    else if (notice.cue && notice.cue->kind == TraceKind::ghast_hydration) play_dried_ghast(*notice.cue, out);
    else if (notice.cue && notice.cue->kind == TraceKind::conduit_place) play_conduit(*notice.cue, out);
    else if (notice.cue && notice.cue->kind == TraceKind::bell_sound) play_bell(*notice.cue, out);
    else if (notice.cue && notice.cue->kind == TraceKind::scaffold_place) play_scaffold(*notice.cue, out);
    else if (notice.cue && notice.cue->kind == TraceKind::catalyst_bloom) play_catalyst(*notice.cue, out);
    else if (notice.cue && notice.cue->kind == TraceKind::campfire_sound) play_campfire(*notice.cue, out);
    else if (notice.cue && notice.cue->kind == TraceKind::brush_stroke)
        play_brush(*notice.cue, out, notice.excavated);
    else if (notice.cue && notice.cue->kind == TraceKind::trial_sound) play_trial(*notice.cue, out);
    else if (notice.cue && notice.cue->kind == TraceKind::sponge_sound) {
        const auto& cue = *notice.cue;
        const auto p = cue.pos;
        if (cue.a == 1) {
            const auto viewers = nearby({p.x + .5, p.y + .5, p.z + .5}, 64, cue.dimension);
            if (!viewers.empty()) out.send(viewers, out.share(wire_.level_event(2009, {p.x, p.y, p.z}, 0)));
        }
        play_sponge(cue, out);
    } else if (notice.cue && notice.cue->kind == TraceKind::tripwire_sound) play_hook(*notice.cue, out);
    else if (notice.cue && notice.cue->kind == TraceKind::decorated_pot_use) play_pot(*notice.cue, out);
    else if (notice.cue && notice.cue->kind != TraceKind::editor_answer) jukebox_play(*notice.cue, out);
    for (const auto& target : notice.drops)
        view_.announce(target.first, prefix_->snapshot.spawned.at(target), out, true, &items);
}
} // namespace circuit::view
