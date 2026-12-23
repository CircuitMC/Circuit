// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "throwable.hpp"
#include <circuit/contracts/cauldron_contact.hpp>
#include <circuit/contracts/splash_extinguish.hpp>
#include <circuit/contracts/container_use.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/contracts/tool_use.hpp>
#include "command_feedback.hpp"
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
void Sessions::avatar_events(const runtime::Engine& engine, net::Outbox& out) {
    std::span<const MotionReport> reports{reports_};
    std::optional<net::ConnId> swapped;
    std::optional<net::ConnId> attacker;
    const TraceRecord* source{};
    const TraceRecord* pearl{};
    const bool projectiles = bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current;
    bool melee{}, splash{};
    for (const auto& e : engine.events()) {
        using enum TraceKind;
        const bool indirect = splash;
        splash = e.kind == player_splash_source;
        if (projectiles && e.kind == pearl_hit) pearl = &e;
        if (projectiles && e.kind == pearl_arrival) {
            const auto key = pearl_owner(pearl, e);
            const auto who = online_.find({key.hi, key.lo});
            if (who != online_.end()) AvatarView::of(clients_.at(who->second).avatar).events.pearled = true;
            continue;
        }
        if (e.kind == player_spawn_block) {
            const auto owner = online_.find({e.a, e.b});
            if (owner == online_.end() || players_.at(owner->second).dimension != e.dimension) continue;
            const auto notify = [&](std::string key, bool overlay = true) {
                out.send(owner->second, wire_.system_chat(command_feedback::translated(std::move(key)), overlay));
            };
            if (e.c & spawn_feedback::changed) notify("block.minecraft.set_spawn", false);
            if (e.c & spawn_feedback::daylight) notify("block.minecraft.bed.no_sleep");
            if (e.c & spawn_feedback::occupied) notify("block.minecraft.bed.occupied");
            if (e.c & spawn_feedback::too_far) notify("block.minecraft.bed.too_far_away");
            if (e.c & spawn_feedback::obstructed) notify("block.minecraft.bed.obstructed");
            continue;
        }
        if (e.kind == player_sleep) {
            const auto owner = online_.find({e.a, e.b});
            const bool entering = (e.c & sleep_event::entered) != 0;
            const auto animate = [&](std::uint8_t kind) {
                if (owner == online_.end() || players_.at(owner->second).dimension != e.dimension) return;
                out.send(owner->second, wire_.animate(players_.at(owner->second).number, kind));
                const auto tracked = followers_.find(owner->second);
                if (tracked == followers_.end()) return;
                for (const auto viewer : tracked->second)
                    out.send(viewer, wire_.animate(clients_.at(viewer).others.at(owner->second), kind));
            };
            if (!entering) animate(2);
            const auto asleep = static_cast<std::int32_t>(e.c & sleep_event::count_mask);
            const auto needed = static_cast<std::int32_t>((e.c >> 32) & sleep_event::count_mask);
            if (needed) {
                auto tag = Tag::compound();
                if (asleep < needed) {
                    if (bundle_.protocol < 770) tag.set("with", Tag::int_array({asleep, needed}));
                    else {
                        auto pair = Tag::list(protocol::nbt::TagType::int_);
                        pair.push(Tag::int_(asleep));
                        pair.push(Tag::int_(needed));
                        tag.set("with", std::move(pair));
                    }
                }
                tag.set("translate", Tag::string(asleep >= needed ? "sleep.skipping_night" : "sleep.players_sleeping"));
                const auto packet = wire_.system_chat(tag, true);
                for (const auto& [id, p] : players_)
                    if (p.dimension == e.dimension) out.send(id, packet);
            }
            if (entering) animate(0);
            continue;
        }
        if (e.kind == command_applied || e.kind == command_rejected) {
            swapped.reset();
            melee = false;
            // Both sequences are in admission order. A report that did not
            // apply must not become the next report's departure position.
            while (!reports.empty() && reports.front().admission < e.a) reports = reports.subspan(1);
            if (!reports.empty() && reports.front().admission == e.a) {
                const auto& report = reports.front();
                if (e.kind == command_applied) {
                    if (report.flight) flight_report(engine, report);
                } else if (const auto client = clients_.find(report.id); client != clients_.end()) {
                    // Later reports of the turn may have ended where the client
                    // believes to be. It still learns of the refused one.
                    using enum ErrorCode;
                    const auto error = static_cast<ErrorCode>(e.b);
                    client->second.correction |= error == occupied || error == out_of_reach ||
                                                 error == out_of_bounds || error == unloaded_chunk;
                }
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
            if (auto use = a.equipment_uses.find(e.a); use != a.equipment_uses.end()) {
                const std::span records{engine.events()};
                use->second.confirmed = use->second.matches(records.subspan(&e - records.data()), players_.at(info.id).key());
            }
            if (info.teleport) a.events.relocated = true;
            if (info.creative_slot) a.events.placed.set(info.creative_slot->first);
            if (info.click && info.click->mode == 2 && info.click->button == 40) swapped = info.id;
            continue;
        }
        if (projectiles && e.kind == player_splash_effect) {
            const splash_effect::level effect{e.c};
            if (e.key.phase != Phase::entities || !e.key.root || effect.id() >= gameplay::effects::count ||
                (e.c & 0xfff00000u)) throw std::logic_error("invalid splash effect");
            const auto who = online_.find({e.a, e.b});
            if (who != online_.end() && players_.at(who->second).dimension == e.dimension)
                AvatarView::of(clients_.at(who->second).avatar).events.splash.set(effect.id());
            continue;
        }
        if (projectiles && e.kind == splash_extinguished) {
            if (splash_extinguish::subject(e) == splash_extinguish::Subject::player) {
                const auto who = online_.find({e.a, e.b});
                if (who != online_.end() && players_.at(who->second).dimension == e.dimension)
                    AvatarView::of(clients_.at(who->second).avatar).events.extinguish_feedback = true;
            }
            continue;
        }
        if (projectiles && e.kind == cauldron_contact) {
            using enum cauldron_event::Action;
            const auto action = cauldron_event::action(e);
            if (action != player_lava && action != player_extinguished) continue;
            const auto who = online_.find({e.a, e.b});
            if (who == online_.end() || players_.at(who->second).dimension != e.dimension) continue;
            auto& tick = AvatarView::of(clients_.at(who->second).avatar).events;
            if (action == player_extinguished) tick.extinguish_feedback = true;
            else if (!tick.injuries.empty() && tick.injuries.back().cell == e.pos &&
                     static_cast<Harm>(tick.injuries.back().flags & 255) == Harm::lava)
                tick.injuries.back().cauldron = true;
            continue;
        }
        if (projectiles && e.kind == container_use) {
            const auto use = container_use_data(e);
            const auto who = online_.find({e.a, e.b});
            if (use && use->broken && who != online_.end() && players_.at(who->second).dimension == e.dimension)
                AvatarView::of(clients_.at(who->second).avatar).events.ordered_breaks |= 1u << (use->slot - hotbar_first);
            continue;
        }
        if (projectiles && e.kind == tool_use) {
            const auto tool = tool_use_data(e);
            const auto who = online_.find({e.a, e.b});
            if (tool && tool->broken && who != online_.end() && players_.at(who->second).dimension == e.dimension)
                AvatarView::of(clients_.at(who->second).avatar).events.ordered_breaks |= 1u << (tool->slot - hotbar_first);
            continue;
        }
        const bool creature = e.kind == animal_strike || e.kind == endermite_hurt;
        if (e.kind != player_hurt && e.kind != player_attack && e.kind != player_strike &&
            !creature && e.kind != player_slot_changed) continue;
        // Pair a strike with its source before filtering the target. Either
        // endpoint may have disconnected since the input was admitted.
        if (e.kind == player_attack) {
            attacker.reset();
            source = &e;
            melee = false;
        }
        if (creature && source) melee = true;
        if ((e.kind == player_strike || creature) && attacker) {
            if (e.c & strike::knockback) clients_.at(*attacker).avatar->events.sprint_hit = true;
            attacker.reset();
        }
        if (creature) continue; // The result names an entity, never a player.
        const auto who = online_.find({e.a, e.b});
        if (who == online_.end()) continue;
        auto& tick = AvatarView::of(clients_.at(who->second).avatar).events;
        if (e.kind == player_hurt) {
            const auto harm = static_cast<Harm>(e.c & 255);
            // Ordered impacts deliver the wound after the projectile or
            // the new position. A lethal one still owns the death message.
            if (projectiles && (harm == Harm::arrow || harm == Harm::mob_attack || (indirect && harm == Harm::magic)))
                tick.attacked |= !(e.c & hurt_event::blocked);
            else if (!projectiles || harm != Harm::ender_pearl) tick.injuries.push_back({e.c, e.pos});
            tick.lethal |= bool(e.c & hurt_event::killed);
        } else if (e.kind == player_slot_changed) {
            const auto slot = e.c >> 48;
            tick.emptied |= slot >= 5 && slot < player_slots && !static_cast<std::uint8_t>(e.c);
            tick.hand_swap |= swapped == who->second && slot == offhand_slot;
            if (melee && source->key.root == e.key.root && source->dimension == e.dimension &&
                source->a == e.a && source->b == e.b && !std::uint8_t(e.c) &&
                slot >= hotbar_first && slot < offhand_slot)
                tick.ordered_breaks |= 1u << (slot - hotbar_first);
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

void Sessions::combat_damage(const Player& p, net::Outbox& out, bool living_source) {
    if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) return;
    auto& combat = AvatarView::of(clients_.at(p.id).avatar).combat;
    if (combat.hurt(living_source)) out.send(p.id, wire_.combat_enter());
}

void Sessions::avatar_death(const Player& p, Harm harm, bool fell, const Player* attacker, net::Outbox& out,
                            std::optional<protocol::Uuid> source, bool splash) {
    constexpr const char* keys[]{
        "fall", "outOfWorld", "starve", "genericKill", "magic", "wither", "inFire", "inFire", "onFire",
        "lava", "hotFloor", "drown", "inWall", "cactus", "freeze", "sweetBerryBush", "player", "thorns",
        "badRespawnPoint.message", "arrow", "fall", "mob"};
    static_assert(std::size(keys) == gameplay::harm_count);
    const bool modern = bundle_.protocol >= 772;
    auto with = Tag::list(protocol::nbt::TagType::compound);
    with.push(display_name(p, modern));
    if (attacker) with.push(display_name(*attacker, modern));
    if (harm == Harm::mob_attack || (splash && !attacker)) {
        const auto type = !splash ? "minecraft:endermite" :
            modern ? "minecraft:splash_potion" : "minecraft:potion";
        const auto translation = !splash ? "entity.minecraft.endermite" :
            modern ? "entity.minecraft.splash_potion" : "entity.minecraft.potion";
        auto mob = Tag::compound();
        if (source) {
            const auto& id = *source;
            auto uuid = Tag::int_array({static_cast<std::int32_t>(id.high >> 32), static_cast<std::int32_t>(id.high),
                                        static_cast<std::int32_t>(id.low >> 32), static_cast<std::int32_t>(id.low)});
            auto name = command_feedback::translated(translation);
            auto hover = Tag::compound();
            if (modern) {
                hover.set("name", std::move(name));
                hover.set("action", Tag::string("show_entity"));
                hover.set("id", Tag::string(type));
                hover.set("uuid", std::move(uuid));
            } else {
                auto contents = Tag::compound();
                contents.set("name", std::move(name));
                contents.set("id", std::move(uuid));
                contents.set("type", Tag::string(type));
                hover.set("contents", std::move(contents));
                hover.set("action", Tag::string("show_entity"));
                mob.set("hoverEvent", std::move(hover));
            }
            mob.set("insertion", Tag::string(id.text()));
            if (modern) mob.set("hover_event", std::move(hover));
        }
        mob.set("translate", Tag::string(translation));
        with.push(std::move(mob));
    }
    if (harm == Harm::bad_respawn_point) {
        auto hover = Tag::compound();
        hover.set("action", Tag::string("show_text"));
        hover.set(modern ? "value" : "contents", Tag::string("MCPE-28723"));
        auto click = Tag::compound();
        click.set("action", Tag::string("open_url"));
        click.set(modern ? "url" : "value", Tag::string("https://bugs.mojang.com/browse/MCPE-28723"));
        auto title = Tag::compound();
        title.set("translate", Tag::string("death.attack.badRespawnPoint.link"));
        auto args = Tag::list(protocol::nbt::TagType::compound);
        args.push(std::move(title));
        auto link = Tag::compound();
        link.set("translate", Tag::string("chat.square_brackets"));
        link.set("with", std::move(args));
        link.set(modern ? "click_event" : "clickEvent", std::move(click));
        link.set(modern ? "hover_event" : "hoverEvent", std::move(hover));
        with.push(std::move(link));
    }
    auto text = Tag::compound();
    text.set("with", std::move(with));
    const auto key = splash ? "indirectMagic" : keys[static_cast<unsigned>(harm)];
    text.set("translate", Tag::string(fell ? "death.fell.accident.generic" : std::string("death.attack.") + key));
    out.send(p.id, wire_.combat_kill(p.number, text));
    const auto chat = wire_.system_chat(text);
    for (const auto& [id, _] : clients_) out.send(id, chat);
    auto& client = clients_.at(p.id);
    client.digging.reset();
    client.camera.reset();
    auto& a = AvatarView::of(client.avatar);
    a.use.reset();
    out.send(p.id, wire_.entity_event(p.number, 3));
    if (const auto duration = a.combat.finish()) out.send(p.id, wire_.combat_end(*duration));
    // An empty hand can coincide with a fatal pearl or potion impact.
    // Witnesses see the death before the projectile retires.
    if (a.pending_death && harm != Harm::ender_pearl && !splash) return;
    a.pending_death = false;
    if (const auto seen = followers_.find(p.id); seen != followers_.end())
        for (const auto viewer : seen->second) out.send(viewer, wire_.entity_event(p.number, 3));
}

void Sessions::avatar_damage(Player& p, Vec3 position, std::uint64_t flags, BlockPos cell, net::Outbox& out, bool cauldron) {
    const auto harm = static_cast<Harm>(flags & 255);
    if (static_cast<unsigned>(harm) >= gameplay::harm_count) throw std::logic_error("unknown hurt event");
    auto& a = AvatarView::of(clients_.at(p.id).avatar);
    const bool killed = flags & hurt_event::killed;
    if (!(flags & (hurt_event::sound_only | hurt_event::blocked))) combat_damage(p, out, false);
    if (flags & (hurt_event::fresh | hurt_event::sound_only)) {
        const auto sound = [&](Sound kind) {
            auto audience = nearby(position, 16, p.dimension);
            std::erase(audience, p.id);
            if (!audience.empty()) out.send(audience, out.share(wire_.player_sound(kind, position, 1, 1, static_cast<std::int64_t>(sound_seed_++))));
        };
        if (harm == Harm::fall) sound(flags & hurt_event::big_fall ? Sound::big_fall : Sound::small_fall);
        if (flags & hurt_event::sound_only) return;
        const auto name = gameplay::player::damage_type(harm);
        const auto damage_id = [&](const auto& registry) {
            return server::registry_index(registry, "minecraft:damage_type", name).value_or(0);
        };
        const auto index = config_.data ? damage_id(config_.data->registries) :
            harm == Harm::ender_pearl || cauldron ? damage_id(*server::synced_registries(bundle_.protocol)) : 0;
        std::optional<Vec3> source;
        if (harm == Harm::bad_respawn_point) source = Vec3{cell.x + 0.5, cell.y + 0.5, cell.z + 0.5};
        const auto packet = wire_.damage_event(p.number, index, -1, -1, source);
        out.send(p.id, packet);
        if (const auto seen = followers_.find(p.id); seen != followers_.end())
            for (const auto viewer : seen->second) out.send(viewer, packet);
        sound(killed ? Sound::death : pain(harm));
        if (harm == Harm::fall) {
            a.hurt_velocity = true;
            a.hold_health = true;
            a.impact_y = -0.0784;
        } else if (harm == Harm::ender_pearl) {
            a.pearl_velocity = true;
        } else if (harm != Harm::drown && !source) {
            const bool contact = harm == Harm::in_fire || harm == Harm::soul_fire || harm == Harm::hot_floor || harm == Harm::lava;
            if (contact) a.hurt_velocity = true;
            else a.next_velocity = true;
            const bool stopped = harm == Harm::sweet_berry_bush;
            a.impact_y = stopped ? 0.0 : harm == Harm::lava && !cauldron ? -0.02 : -0.0784;
        }
    }
    if (killed) avatar_death(p, harm, flags & hurt_event::long_fall, nullptr, out);
    if (harm == Harm::lava) {
        const auto ids = nearby(position, 16, p.dimension);
        const auto seed = static_cast<std::int64_t>(sound_seed_++);
        const auto pitch = cauldron ? 2.f + .4f * gameplay::LevelRandom(seed).next_float() : 2.2f;
        out.send(ids, out.share(wire_.player_sound(Sound::generic_burn, position, 0.4f, pitch, seed)));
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
