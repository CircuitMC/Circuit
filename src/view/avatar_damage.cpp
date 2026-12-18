// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <algorithm>

namespace circuit::view {
namespace {
using namespace contracts;
using gameplay::Harm;
using Tag = protocol::nbt::Tag;
using Sound = server::Wire::PlayerSound;

} // namespace

Tag Sessions::display_name(const Player& p, bool modern) {
    const auto& id = p.profile.uuid;
    const auto& name = p.profile.name;
    auto uuid = Tag::int_array({static_cast<std::int32_t>(id.high >> 32), static_cast<std::int32_t>(id.high),
                               static_cast<std::int32_t>(id.low >> 32), static_cast<std::int32_t>(id.low)});
    auto result = Tag::compound(), click = Tag::compound(), hover = Tag::compound();
    click.set("action", Tag::string("suggest_command"));
    click.set(modern ? "command" : "value", Tag::string("/tell " + name + " "));
    if (modern) {
        hover.set("name", Tag::string(name));
        hover.set("action", Tag::string("show_entity"));
        hover.set("id", Tag::string("minecraft:player"));
        hover.set("uuid", std::move(uuid));
        result.set("click_event", std::move(click));
    } else {
        auto contents = Tag::compound();
        contents.set("name", Tag::string(name));
        contents.set("id", std::move(uuid));
        contents.set("type", Tag::string("minecraft:player"));
        hover.set("contents", std::move(contents));
        hover.set("action", Tag::string("show_entity"));
        result.set("hoverEvent", std::move(hover));
        result.set("clickEvent", std::move(click));
    }
    result.set("insertion", Tag::string(name));
    result.set("text", Tag::string(name));
    if (modern) result.set("hover_event", std::move(hover));
    return result;
}

namespace {
Sound pain(Harm harm) {
    switch (harm) {
    case Harm::in_fire: case Harm::soul_fire: case Harm::on_fire: case Harm::lava: case Harm::hot_floor:
        return Sound::hurt_on_fire;
    case Harm::drown: return Sound::hurt_drown;
    case Harm::freeze: return Sound::hurt_freeze;
    case Harm::sweet_berry_bush: return Sound::hurt_sweet_berry_bush;
    default: return Sound::hurt;
    }
}
} // namespace

// Capture per-player facts before ordered() consumes action admissions.
// Resolve each event once, even on a busy tick with many idle observers.
void Sessions::avatar_events(const runtime::Engine& engine) {
    std::span<const MotionReport> reports{reports_};
    std::optional<net::ConnId> swapped;
    std::optional<net::ConnId> attacker;
    for (const auto& e : engine.events()) {
        using enum TraceKind;
        if (e.kind == command_applied || e.kind == command_rejected) {
            swapped.reset();
            // Both sequences are in admission order. A report that did not
            // apply must not become the next report's departure position.
            while (!reports.empty() && reports.front().admission < e.a) reports = reports.subspan(1);
            if (!reports.empty() && reports.front().admission == e.a) {
                if (e.kind == command_applied) flight_report(engine, reports.front());
                reports = reports.subspan(1);
                continue;
            }
            if (e.kind == command_rejected) continue;
            const auto action = actions_.find(e.a);
            if (action == actions_.end()) continue;
            const auto& info = action->second;
            auto client = clients_.find(info.id);
            if (client == clients_.end()) continue;
            auto& a = AvatarView::of(client->second.avatar);
            if (info.teleport) a.events.relocated = true;
            if (info.creative_slot) a.events.placed.set(info.creative_slot->first);
            if (info.click && info.click->mode == 2 && info.click->button == 40) swapped = info.id;
            continue;
        }
        if (e.kind != player_hurt && e.kind != player_attack && e.kind != player_strike && e.kind != player_slot_changed) continue;
        // Pair a strike with its source before filtering the target. Either
        // endpoint may have disconnected since the input was admitted.
        if (e.kind == player_attack) attacker.reset();
        if (e.kind == player_strike && attacker) {
            if (e.c & strike::knockback) clients_.at(*attacker).avatar->events.sprint_hit = true;
            attacker.reset();
        }
        const auto who = online_.find({e.a, e.b});
        if (who == online_.end()) continue;
        auto& tick = AvatarView::of(clients_.at(who->second).avatar).events;
        if (e.kind == player_hurt) {
            tick.injuries.push_back(e.c);
            tick.lethal |= bool(e.c & hurt_event::killed);
        } else if (e.kind == player_slot_changed) {
            const auto slot = e.c >> 48;
            tick.emptied |= slot >= 5 && slot < player_slots && !static_cast<std::uint8_t>(e.c);
            tick.hand_swap |= swapped == who->second && slot == offhand_slot;
        } else {
            tick.wear = true;
            if (e.kind == player_attack) attacker = who->second;
            if (e.kind == player_strike) {
                tick.attacked |= bool(e.c & strike::hit);
                tick.lethal |= bool(e.c & strike::killed);
            }
        }
    }
    reports_.clear();
}

void Sessions::avatar_death(const Player& p, Harm harm, bool fell, const Player* attacker, net::Outbox& out) {
    constexpr const char* keys[]{
        "fall", "outOfWorld", "starve", "genericKill", "magic", "wither", "inFire", "inFire", "onFire",
        "lava", "hotFloor", "drown", "inWall", "cactus", "freeze", "sweetBerryBush", "player", "thorns",
        "badRespawnPoint.message", "arrow", "fall"};
    static_assert(std::size(keys) == gameplay::harm_count);
    const bool modern = bundle_.protocol >= 772;
    auto with = Tag::list(protocol::nbt::TagType::compound);
    with.push(display_name(p, modern));
    if (attacker) with.push(display_name(*attacker, modern));
    auto text = Tag::compound();
    text.set("with", std::move(with));
    text.set("translate", Tag::string(fell ? "death.fell.accident.generic" : std::string("death.attack.") + keys[static_cast<unsigned>(harm)]));
    out.send(p.id, wire_.combat_kill(p.number, text));
    const auto chat = wire_.system_chat(text);
    for (const auto& [id, _] : clients_) out.send(id, chat);
    auto& client = clients_.at(p.id);
    client.digging.reset();
    client.camera.reset();
    auto& a = AvatarView::of(client.avatar);
    a.use.reset();
    out.send(p.id, wire_.entity_event(p.number, 3));
    if (a.pending_death) return;
    if (const auto seen = followers_.find(p.id); seen != followers_.end())
        for (const auto viewer : seen->second) out.send(viewer, wire_.entity_event(p.number, 3));
}

void Sessions::avatar_damage(Player& p, Vec3 position, std::uint64_t flags, net::Outbox& out) {
    const auto harm = static_cast<Harm>(flags & 255);
    if (static_cast<unsigned>(harm) >= gameplay::harm_count) throw std::logic_error("unknown hurt event");
    auto& a = AvatarView::of(clients_.at(p.id).avatar);
    const bool killed = flags & hurt_event::killed;
    if (flags & (hurt_event::fresh | hurt_event::sound_only)) {
        const auto sound = [&](Sound kind) {
            auto audience = nearby(position, 16, p.dimension);
            std::erase(audience, p.id);
            if (!audience.empty()) out.send(audience, out.share(wire_.player_sound(kind, position, 1, 1, static_cast<std::int64_t>(sound_seed_++))));
        };
        if (harm == Harm::fall) sound(flags & hurt_event::big_fall ? Sound::big_fall : Sound::small_fall);
        if (flags & hurt_event::sound_only) return;
        const auto name = gameplay::player::damage_type(harm);
        const auto index = config_.data ? server::registry_index(config_.data->registries, "minecraft:damage_type", name).value_or(0) : 0;
        const auto packet = wire_.damage_event(p.number, index);
        out.send(p.id, packet);
        if (const auto seen = followers_.find(p.id); seen != followers_.end())
            for (const auto viewer : seen->second) out.send(viewer, packet);
        sound(killed ? Sound::death : pain(harm));
        if (harm == Harm::fall) {
            a.hurt_velocity = true;
            a.hold_health = true;
            a.impact_y = -0.0784;
        } else if (harm != Harm::drown) {
            const bool contact = harm == Harm::in_fire || harm == Harm::soul_fire || harm == Harm::hot_floor || harm == Harm::lava;
            if (contact) a.hurt_velocity = true;
            else a.next_velocity = true;
            const bool stopped = harm == Harm::sweet_berry_bush;
            a.impact_y = stopped ? 0.0 : harm == Harm::lava ? -0.02 : -0.0784;
        }
    }
    if (killed) avatar_death(p, harm, flags & hurt_event::long_fall, nullptr, out);
    if (harm == Harm::lava) {
        const auto ids = nearby(position, 16, p.dimension);
        out.send(ids, out.share(wire_.player_sound(Sound::generic_burn, position, 0.4f, 2.2f, static_cast<std::int64_t>(sound_seed_++))));
        if (killed && bundle_.protocol >= 772)
            out.send(ids, out.share(wire_.player_sound(Sound::extinguish_fire, position, 0.7f, 1.6f, static_cast<std::int64_t>(sound_seed_++))));
    }
}

// Remove both directions of the tracking relationship. A respawn before
// the end of the animation removes the old body without event 60.
void Sessions::avatar_hide(Player& p, bool expired, net::Outbox& out) {
    auto& client = clients_.at(p.id);
    if (expired) out.send(p.id, wire_.entity_event(p.number, 60));
    if (auto seen = followers_.extract(p.id)) {
        for (const auto viewer : seen.mapped()) {
            if (expired) out.send(viewer, wire_.entity_event(p.number, 60));
            out.send(viewer, wire_.remove_entities({p.number}));
            clients_.at(viewer).others.erase(p.id);
        }
    }
    std::vector<std::int32_t> gone;
    for (const auto& [other, number] : client.others) {
        if (const auto it = followers_.find(other); it != followers_.end()) it->second.erase(p.id);
        gone.push_back(number);
    }
    if (!gone.empty()) out.send(p.id, wire_.remove_entities(gone));
    client.others.clear();
    retire_waypoints(p, true, out);
}
} // namespace circuit::view
