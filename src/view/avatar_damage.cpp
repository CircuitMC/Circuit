// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "throwable.hpp"
#include <circuit/contracts/cauldron_contact.hpp>
#include <circuit/contracts/splash_extinguish.hpp>
#include <circuit/contracts/container_use.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/contracts/tool_use.hpp>
#include "data_command.hpp"
#include "player_label.hpp"
#include "team_text.hpp"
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

Tag Sessions::display_name(const Player& p, bool modern) const {
    return player_label(scores_ ? &scores_->board() : nullptr, p.profile.uuid, p.profile.name, modern);
}

protocol::Bytes Sessions::presence(const Player& p, std::string_view key) const {
    auto with = Tag::list(protocol::nbt::TagType::compound);
    with.push(display_name(p, bundle_.protocol == 772));
    auto line = Tag::compound();
    line.set("with", std::move(with));
    line.set("color", Tag::string("yellow"));
    line.set("translate", Tag::string(std::string(key)));
    return wire_.system_chat(line);
}

namespace {
Sound pain(Harm harm) {
    switch (harm) {
    case Harm::in_fire: case Harm::soul_fire: case Harm::on_fire: case Harm::lava: case Harm::hot_floor: case Harm::campfire:
    case Harm::bare_fireball: case Harm::bare_unattributed_fireball:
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
void Sessions::avatar_events(const runtime::Engine& engine, net::Outbox& out, const FrozenAvatarNotice* frozen) {
    const auto& trace = frozen ? frozen->events : engine.events();
    std::span<const MotionReport> reports{reports_};
    std::optional<net::ConnId> swapped;
    std::optional<net::ConnId> attacker;
    const TraceRecord* source{};
    const TraceRecord* pearl{};
    const bool projectiles = bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current;
    bool melee{}, magic_source{}, rocket{};
    std::size_t next{};
    for (const auto& e : trace) try {
        ++next;
        using enum TraceKind;
        if (!frozen && prefix_ && e.key.phase == Phase::commands && prefix_->avatar_roots.contains(e.key.root))
            continue;
        // A frozen player turn has no client action or motion report to retire.
        if (frozen && (e.kind == command_applied || e.kind == command_rejected)) continue;
        const bool indirect = magic_source;
        // A skull without a living shooter also delivers magic through direct_hit().
        magic_source = e.kind == player_splash_source || e.kind == witch_splash_source ||
                       e.kind == fang_strike || e.kind == fang_hurt || (e.kind == skull_source && !e.a);
        const bool blast = rocket;
        rocket = e.kind == firework_damage_source;
        if (projectiles && e.kind == dispensed_equipment) {
            if (frozen) throw std::logic_error("unexpected frozen dispenser");
            if (e.c >= player_slots) continue; // Entity and non-menu equipment have no slot sound fallback.
            const auto who = online_.find({e.a, e.b});
            if (who != online_.end())
                AvatarView::of(clients_.at(who->second).avatar).events.dispensed.set(e.c);
            continue;
        }
        if (projectiles && e.kind == trident_spin_sound) {
            const auto who = online_.find({e.a, e.b});
            if (who != online_.end() && players_.at(who->second).dimension == e.dimension) {
                auto& tick = AvatarView::of(clients_.at(who->second).avatar).events;
                tick.spin_launch = true;
                tick.spin_announced = prefix_ && next <= prefix_->records;
            }
            continue;
        }
        if (e.kind == player_glide) {
            if (!projectiles || frozen || e.key.phase != Phase::commands || e.c > 1 || (!e.a && !e.b))
                throw std::logic_error("invalid glide transition");
            if (prefix_ && static_cast<std::size_t>(&e - trace.data()) < prefix_->records) continue;
            const auto who = online_.find({e.a, e.b});
            if (who != online_.end() && players_.at(who->second).dimension == e.dimension) {
                auto& view = AvatarView::of(clients_.at(who->second).avatar);
                view.glide_replies.push_back({e.c != 0});
            }
            continue;
        }
        if (projectiles && e.kind == death_protection) {
            if (e.c > 1) throw std::logic_error("invalid protection hand");
            const auto who = online_.find({e.a, e.b});
            if (who == online_.end()) continue;
            auto& tick = AvatarView::of(clients_.at(who->second).avatar).events;
            tick.rescues.push_back({e.key, tick.injuries.size()});
            continue;
        }
        if (projectiles && e.kind == gateway_arrival) {
            const auto who = online_.find({e.a, e.b});
            if (who != online_.end()) AvatarView::of(clients_.at(who->second).avatar).events.gateway_jump = true;
            continue;
        }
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
            if (e.c & spawn_feedback::unsafe) notify("block.minecraft.bed.not_safe");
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
                const std::span records{trace};
                use->second.confirmed = use->second.matches(records.subspan(&e - records.data()), players_.at(info.id).key());
            }
            if (info.teleport) a.events.relocated = true;
            if (info.creative_slot) a.events.placed.set(info.creative_slot->first);
            if (info.click && info.click->mode == 2 && info.click->button == 40) swapped = info.id;
            continue;
        }
        if (projectiles && (e.kind == player_splash_effect || e.kind == player_cloud_effect ||
                            e.kind == undead_affliction ||
                            e.kind == pufferfish_poison || e.kind == spider_poison)) {
            const splash_effect::level effect{e.c};
            const bool sting = e.kind == pufferfish_poison;
            const bool phase = frozen ? sting && e.key.phase == Phase::commands :
                                        e.key.phase == Phase::entities && sting == !e.key.root;
            if (!phase || effect.id() >= gameplay::effects::count ||
                (e.c & (sting ? 0xffc00000u : 0xfff00000u))) throw std::logic_error("invalid delivered effect");
            if (e.kind == undead_affliction) {
                const int duration = effect.duration();
                const bool hunger = effect.id() == 16;
                const bool fresh = hunger ? duration >= 0 && duration <= 840 && duration % 140 == 0 :
                                            effect.id() == 19 && duration == 200;
                if ((!hunger && effect.id() != 19) || duration < -1 || (!duration && !effect.added()) ||
                    effect.ambient() || !effect.particles() || !effect.icon() ||
                    (effect.added() && (!fresh || effect.amplifier())))
                    throw std::logic_error("invalid undead affliction");
            }
            if (e.kind == spider_poison) {
                const bool fresh = !effect.amplifier() && (effect.duration() == 140 || effect.duration() == 300);
                // Refreshing a hidden particle flag can retain a stronger
                // or longer existing level, including an infinite effect.
                if (effect.id() != 18 || !effect.duration() || effect.duration() < -1 ||
                    effect.ambient() || !effect.particles() || !effect.icon() || (effect.added() && !fresh))
                    throw std::logic_error("invalid cave spider poison");
            }
            if (sting) {
                // A refresh reports the current top level, even if an earlier dose is stronger.
                const bool fresh = !(e.c & contracts::pufferfish_poison::unchanged) &&
                                   !effect.amplifier() && !effect.ambient() && effect.particles() &&
                                   effect.icon() && (effect.duration() == 60 || effect.duration() == 120);
                if (effect.id() != 18 || !effect.duration() || effect.duration() < -1 || (effect.added() && !fresh))
                    throw std::logic_error("invalid pufferfish poison");
                if (e.c & contracts::pufferfish_poison::unchanged) continue;
            }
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
        const bool creature = e.kind == crystal_struck || e.kind == animal_strike || e.kind == endermite_hurt ||
                              e.kind == slime_hurt || e.kind == silverfish_hurt || e.kind == iron_golem_hurt ||
                e.kind == blaze_hurt || e.kind == ghast_hurt || e.kind == breeze_hurt || e.kind == witch_hurt || e.kind == cat_hurt ||
                e.kind == villager_hurt || e.kind == zombie_villager_hurt ||
                contracts::equipped_species(contracts::strike::ground_species(e.kind)) ||
                e.kind == enderman_hurt || e.kind == warden_hurt ||
                              e.kind == undead_variant_hurt ||
                              e.kind == hostile_hurt || e.kind == spider_hurt || e.kind == fish_hurt;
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
            const bool direct = projectiles && (harm == Harm::arrow || harm == Harm::trident || harm == Harm::mob_attack ||
                                                harm == Harm::wither_skull || harm == Harm::mob_projectile || harm == Harm::spit || harm == Harm::wind_charge || harm == Harm::fireball || harm == Harm::unattributed_fireball ||
                                                harm == Harm::dragon_breath ||
                                                harm == Harm::sonic_boom || harm == Harm::guardian_ray || harm == Harm::thorns ||
                                                (indirect && harm == Harm::magic) ||
                                                harm == Harm::player_explosion || harm == Harm::explosion || (blast && harm == Harm::fireworks));
            const bool ordered = direct || (projectiles && harm == Harm::ender_pearl);
            if (direct) tick.attacked |= !(e.c & hurt_event::blocked);
            else if (!ordered) tick.injuries.push_back({e.c, e.pos});
            tick.link_rescue(e.key, ordered);
            tick.lethal |= bool(e.c & hurt_event::killed);
        } else if (e.kind == player_slot_changed) {
            const auto slot = e.c >> 48;
            tick.emptied |= slot >= 5 && slot < player_slots && !static_cast<std::uint8_t>(e.c);
            tick.hand_swap |= swapped == who->second && slot == offhand_slot;
            if (melee && source->key.root == e.key.root && source->dimension == e.dimension &&
                source->a == e.a && source->b == e.b && !std::uint8_t(e.c) &&
                slot >= hotbar_first && slot <= offhand_slot)
                tick.ordered_breaks |= 1u << (slot - hotbar_first);
        } else {
            tick.wear = true;
            if (e.kind == player_attack) attacker = who->second;
            if (e.kind == player_strike) {
                tick.link_rescue(e.key, true);
                tick.attacked |= bool(e.c & strike::hit);
                tick.lethal |= bool(e.c & strike::killed);
            }
        }
    } catch (const std::exception& error) {
        if (!recover(error, "the events of players", trace, next - 1)) throw;
        stale(std::span{trace}.subspan(next - 1, 1));
    }
    if (!frozen) reports_.clear();
}

void Sessions::combat_damage(const Player& p, net::Outbox& out, bool living_source) {
    if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) return;
    auto& combat = AvatarView::of(clients_.at(p.id).avatar).combat;
    if (combat.hurt(living_source)) out.send(p.id, wire_.combat_enter());
}

Sessions::CommandWound Sessions::wound_of(const runtime::Engine& engine, const TraceRecord& e) const {
    if ((e.a & 255) >= gameplay::harm_count) throw std::logic_error("invalid command wound");
    CommandWound wound{e.key.phase, e.key.root, static_cast<Harm>(e.a & 255)};
    if (const auto number = e.a >> 48) {
        if (config_.data && config_.data->game)
            for (const auto& [name, type] : config_.data->game->pack_damage)
                if (type.number == number - 1) wound.own = &type;
        if (!wound.own) throw std::logic_error("invalid damage type of a command wound");
    }
    if (wound.type == Harm::bad_respawn_point) wound.origin = Vec3{e.pos.x + .5, e.pos.y + .5, e.pos.z + .5};
    if (const EntityId id{e.a << 16 >> 24}; id.value) {
        for (std::uint8_t i = 0; i < dimension_count && !wound.attacker; ++i)
            if (const auto body = engine.entity(static_cast<DimensionId>(i), id); body && body->uuid == entity::Uuid{e.b, e.c}) {
                wound.attacker = data_entity_name(*body, tables_);
                if (wound.attacker && scores_)
                    wound.attacker = entity_label(&scores_->board(), {e.b, e.c}, std::move(*wound.attacker));
            }
    } else if (const auto who = online_.find({e.b, e.c}); who != online_.end())
        wound.attacker = display_name(players_.at(who->second), bundle_.protocol == 772);
    return wound;
}

// Deaths are announced before the events are read in order.
void Sessions::read_wounds(const runtime::Engine& engine) {
    named_wounds_.clear();
    std::optional<CommandWound> last;
    const auto events = std::span{engine.events()};
    for (std::size_t i = 0; i < events.size(); ++i) try {
        const auto& e = events[i];
        if (last && !last->covers(e)) last.reset();
        if (e.kind == TraceKind::command_wound) last = wound_of(engine, e);
        if (e.kind != TraceKind::player_hurt) continue;
        const auto who = online_.find({e.a, e.b});
        if (who == online_.end()) continue;
        named_wounds_.erase(who->second);
        if (last && static_cast<Harm>(e.c & 255) == last->type) named_wounds_.emplace(who->second, *last);
    } catch (const std::exception& fault) {
        // The death is announced without the name that the command gave.
        last.reset();
        if (!recover(fault, "the wounds of a command", events, i)) throw;
    }
}

void Sessions::avatar_death(const Player& p, Harm harm, bool fell, const Player* attacker, net::Outbox& out,
                            std::optional<protocol::Uuid> source, std::optional<gameplay::EntityKind> source_kind, bool owned_fang) {
    const bool splash = owned_fang || source_kind == gameplay::EntityKind::splash || source_kind == gameplay::EntityKind::witch ||
                        (harm == Harm::magic && source_kind == gameplay::EntityKind::area_effect_cloud);
    constexpr const char* keys[]{
        "fall", "outOfWorld", "starve", "genericKill", "magic", "wither", "inFire", "inFire", "onFire",
        "lava", "hotFloor", "drown", "inWall", "cactus", "freeze", "sweetBerryBush", "player", "thorns",
        "badRespawnPoint.message", "arrow", "fall", "mob", "fireworks", "trident", "lightningBolt", "flyIntoWall",
        "explosion.player", "explosion", "sonic_boom", "fireball", "onFire", "indirectMagic", "mob", "mob", "witherSkull", "mob", "indirectMagic",
        "generic", "cramming", "inFire", "outsideBorder", "dryout", "stalagmite", "anvil", "fallingBlock", "fallingStalactite",
        "sting", "thrown", "mace_smash",
        "arrow", "badRespawnPoint.message", "dragonBreath", "fall", "explosion", "fireball", "fireworks",
        "indirectMagic", "mob", "mob", "mob", "player", "explosion.player", "sonic_boom", "mob", "thorns", "trident",
        "onFire", "mob", "witherSkull"};
    static_assert(std::size(keys) == gameplay::harm_count);
    const bool modern = bundle_.protocol >= 772;
    auto with = Tag::list(protocol::nbt::TagType::compound);
    with.push(display_name(p, modern));
    // A command names any attacker for any type.
    const auto wound = named_wounds_.find(p.id);
    const bool named = wound != named_wounds_.end() && wound->second.type == harm && wound->second.attacker;
    if (named) with.push(*wound->second.attacker);
    else if (attacker) with.push(display_name(*attacker, modern));
    const bool crystal = source_kind == gameplay::EntityKind::end_crystal;
    const bool cart = source_kind == gameplay::EntityKind::minecart;
    const bool ball = harm == Harm::wither_skull || harm == Harm::mob_projectile || harm == Harm::spit || harm == Harm::wind_charge || harm == Harm::fireball || harm == Harm::unattributed_fireball ||
                      harm == Harm::dragon_breath || (harm == Harm::player_explosion && !crystal && !cart &&
                      source_kind && *source_kind != gameplay::EntityKind::creeper);
    const bool creeper = harm == Harm::player_explosion && !crystal && !cart && !ball;
    const bool fireworks = harm == Harm::fireworks;
    const bool trident = harm == Harm::trident;
    using gameplay::EntityKind;
    // Arrow feedback already resolved the archer's UUID and species.
    // A mob arrow with a missing shooter names the projectile itself.
    const bool mob_arrow = harm == Harm::arrow && source_kind && (source || *source_kind == EntityKind::arrow);
    if (!named && (harm == Harm::mob_attack || harm == Harm::sonic_boom || harm == Harm::guardian_ray ||
        (harm == Harm::thorns && !attacker && source_kind) || creeper || ((splash || fireworks || trident || mob_arrow || ball) && !attacker))) {
        const auto name_id = source_kind == gameplay::EntityKind::trident ? "trident" :
            creeper ? "creeper" :
            fireworks ? "firework_rocket" :
            source_kind == EntityKind::breeze ? "breeze" :
            source_kind == EntityKind::breeze_wind_charge ? "breeze_wind_charge" :
            source_kind == EntityKind::wind_charge ? "wind_charge" :
            source_kind == EntityKind::llama ? "llama" :
            source_kind == EntityKind::trader_llama ? "trader_llama" :
            source_kind == EntityKind::happy_ghast ? "happy_ghast" :
            source_kind == EntityKind::bat ? "bat" :
            source_kind == EntityKind::parrot ? "parrot" :
            source_kind == EntityKind::wolf ? "wolf" :
            source_kind == EntityKind::ocelot ? "ocelot" :
            source_kind == EntityKind::turtle ? "turtle" :
            source_kind == EntityKind::squid ? "squid" :
            source_kind == EntityKind::glow_squid ? "glow_squid" :
            source_kind == EntityKind::dolphin ? "dolphin" :
            source_kind == EntityKind::axolotl ? "axolotl" :
            source_kind == EntityKind::frog ? "frog" :
            source_kind == EntityKind::tadpole ? "tadpole" :
            source_kind == EntityKind::bee ? "bee" :
            source_kind == EntityKind::armadillo ? "armadillo" :
            source_kind == EntityKind::goat ? "goat" :
            source_kind == EntityKind::panda ? "panda" :
            source_kind == EntityKind::fox ? "fox" :
            source_kind == EntityKind::rabbit ? "rabbit" :
            source_kind == EntityKind::polar_bear ? "polar_bear" :
            source_kind == EntityKind::mooshroom ? "mooshroom" :
            source_kind == EntityKind::sniffer ? "sniffer" :
            source_kind == EntityKind::wandering_trader ? "wandering_trader" :
            source_kind == EntityKind::wither ? "wither" :
            source_kind == EntityKind::snow_golem ? "snow_golem" :
            source_kind == EntityKind::shulker ? "shulker" :
            source_kind == EntityKind::guardian ? "guardian" :
            source_kind == EntityKind::elder_guardian ? "elder_guardian" :
            source_kind == EntityKind::phantom ? "phantom" :
            source_kind == EntityKind::giant ? "giant" :
            source_kind == EntityKind::creaking ? "creaking" :
            source_kind == EntityKind::pillager ? "pillager" :
            source_kind == EntityKind::vindicator ? "vindicator" :
            source_kind == EntityKind::evoker ? "evoker" :
            source_kind == EntityKind::ravager ? "ravager" :
            source_kind == EntityKind::vex ? "vex" :
            source_kind == EntityKind::illusioner ? "illusioner" :
            source_kind == EntityKind::llama_spit ? "llama_spit" :
            source_kind == EntityKind::wither_skull ? "wither_skull" :
            source_kind == EntityKind::shulker_bullet ? "shulker_bullet" :
            source_kind == EntityKind::witch ? "witch" :
            source_kind == EntityKind::area_effect_cloud ? "area_effect_cloud" :
            splash ? (modern ? "splash_potion" : "potion") :
            source_kind == EntityKind::slime ? "slime" :
            source_kind == EntityKind::magma_cube ? "magma_cube" :
            source_kind == EntityKind::ender_dragon ? "ender_dragon" :
            source_kind == EntityKind::warden ? "warden" :
            source_kind == EntityKind::blaze ? "blaze" :
            source_kind == EntityKind::enderman ? "enderman" :
            source_kind == EntityKind::silverfish ? "silverfish" :
            source_kind == EntityKind::iron_golem ? "iron_golem" :
            source_kind == EntityKind::spider ? "spider" :
            source_kind == EntityKind::cave_spider ? "cave_spider" :
            source_kind == EntityKind::husk ? "husk" :
            source_kind == EntityKind::wither_skeleton ? "wither_skeleton" :
            source_kind == EntityKind::skeleton ? "skeleton" :
            source_kind == EntityKind::stray ? "stray" :
            source_kind == EntityKind::bogged ? "bogged" :
            source_kind == EntityKind::arrow ? "arrow" :
            source_kind == EntityKind::zombified_piglin ? "zombified_piglin" :
            source_kind == gameplay::EntityKind::drowned ? "drowned" :
            source_kind == gameplay::EntityKind::zombie ? "zombie" : "endermite";
        const auto type = (ball || owned_fang || mob_arrow) && source_kind ? std::string(gameplay::entity_kind_name(*source_kind)) :
                                              std::string("minecraft:") + name_id;
        const auto translation = std::string("entity.minecraft.") + type.substr(10);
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
    if (harm == Harm::bad_respawn_point || harm == Harm::bare_bad_respawn_point) {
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
    const auto* own = wound != named_wounds_.end() && wound->second.type == harm ? wound->second.own : nullptr;
    text.set("translate", Tag::string(own ? own->message :
                                      fell ? "death.fell.accident.generic" : std::string("death.attack.") + key));
    // Teams hide the message from the chat only, the rule also from the
    // victim's screen.
    const bool shown = config_.chunk_projection != ChunkProjection::current || rule_set("showDeathMessages");
    out.send(p.id, wire_.combat_kill(p.number, shown ? text : Tag::string("")));
    const auto chat = wire_.system_chat(text);
    for (const auto& [id, _] : clients_) {
        if (!shown) break;
        if (scores_) {
            const auto recipient = players_.find(id);
            if (recipient == players_.end() ||
                !scores_->board().death_visible(p.profile.name, recipient->second.profile.name)) continue;
        }
        out.send(id, chat);
    }
    auto& client = clients_.at(p.id);
    client.digging.reset();
    client.camera.reset();
    auto& a = AvatarView::of(client.avatar);
    a.use.reset();
    out.send(p.id, wire_.entity_event(p.number, 3));
    if (const auto duration = a.combat.finish()) out.send(p.id, wire_.combat_end(*duration));
    // An empty hand can coincide with a fatal projectile impact.
    // Witnesses see the death before the projectile retires.
    if (a.pending_death && harm != Harm::ender_pearl && source_kind != EntityKind::evoker_fangs && !splash && !fireworks && !trident && !mob_arrow && !creeper && !crystal && !cart && !ball) return;
    a.pending_death = false;
    if (const auto seen = followers_.find(p.id); seen != followers_.end())
        for (const auto viewer : seen->second) out.send(viewer, wire_.entity_event(p.number, 3));
}

void Sessions::avatar_damage(Player& p, Vec3 position, std::uint64_t flags, BlockPos cell, net::Outbox& out, bool cauldron) {
    const auto harm = static_cast<Harm>(flags & 255);
    if (static_cast<unsigned>(harm) >= gameplay::harm_count) throw std::logic_error("unknown hurt event");
    auto& a = AvatarView::of(clients_.at(p.id).avatar);
    const bool killed = flags & hurt_event::killed;
    if (flags & hurt_event::blocked) {
        // A shield stopped the wound of a command.
        if (flags & hurt_event::unnoticed) return;
        if (bundle_.protocol < 772) {
            const auto packet = wire_.entity_event(p.number, 29);
            out.send(p.id, packet);
            if (const auto seen = followers_.find(p.id); seen != followers_.end())
                for (const auto viewer : seen->second) out.send(viewer, packet);
        } else {
            const auto seed = static_cast<std::int64_t>(sound_seed_++);
            const auto pitch = .8f + .4f * gameplay::LevelRandom(seed).next_float();
            out.send(nearby(position, 16, p.dimension),
                     out.share(wire_.player_sound(Sound::shield_block, position, 1, pitch, seed)));
        }
        return;
    }
    if (!(flags & hurt_event::sound_only)) combat_damage(p, out, false);
    if (flags & (hurt_event::fresh | hurt_event::sound_only)) {
        const auto sound = [&](Sound kind) {
            auto audience = nearby(position, 16, p.dimension);
            std::erase(audience, p.id);
            if (audience.empty()) return;
            const bool voice = kind != Sound::big_fall && kind != Sound::small_fall;
            out.send(audience, out.share(wire_.player_sound(kind, position, 1, voice ? server::voice_pitch(animal_sound_state_) : 1,
                                                            static_cast<std::int64_t>(sound_seed_++))));
        };
        if (harm == Harm::fall) sound(flags & hurt_event::big_fall ? Sound::big_fall : Sound::small_fall);
        if (flags & hurt_event::sound_only) return;
        const auto name = gameplay::player::damage_type(harm);
        const auto damage_id = [&](const auto& registry) {
            return server::registry_index(registry, "minecraft:damage_type", name).value_or(0);
        };
        const auto* own = command_wound_ && command_wound_->type == harm ? command_wound_->own : nullptr;
        const auto index = own ? own->number : config_.data ? damage_id(config_.data->registries) :
            bundle_.rules->id == portal_rules || harm == Harm::ender_pearl || harm == Harm::lightning_bolt ||
            harm == Harm::fly_into_wall || cauldron ?
            damage_id(*server::synced_registries(bundle_.protocol)) : 0;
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
