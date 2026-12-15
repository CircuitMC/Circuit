// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/food.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/potions.hpp>
#include <algorithm>
#include <cmath>
#include <utility>

namespace circuit::view {
namespace {
using namespace contracts;
using namespace gameplay;
using Wire = server::Wire;
using Data = Wire::PlayerData;
using attributes::Attribute;
using Sound = Wire::PlayerSound;
using equip = std::vector<std::pair<std::uint8_t, server::WireStack>>;

Data describe(const Sessions::Player& p, const PlayerAvatar& avatar, const AvatarView& view, bool sprinting) {
    const auto& life = avatar.living;
    auto flags = static_cast<std::uint8_t>((avatar.game_mode == 3 ? 0x20 : 0) | (sprinting ? 8 : 0) |
                                          (p.sneaking ? 2 : 0) | (life.fire_ticks > 0 ? 1 : 0));
    Data data;
    auto& particles = data.particles.emplace();
    bool ambient = !life.effects.empty() || view.data.ambient.value_or(false);
    for (const auto& e : life.effects) {
        flags |= effects::shared_flag(e.id);
        if (!e.levels.front().particles) continue;
        particles.push_back(effects::particle(e.id));
        ambient &= e.levels.front().ambient;
    }
    data.flags = flags;
    data.ambient = ambient;
    data.air = life.air;
    data.frozen = life.frozen_ticks;
    data.health = life.health;
    data.absorption = life.absorption;
    data.pose = p.sneaking && avatar.game_mode != 3 && !view.flying ? 5 : 0;
    data.skin_parts = p.skin_parts;
    data.main_hand = p.main_hand;
    // Releasing clears the use bit, preserving which hand was active.
    data.living = view.use ? (view.use->slot == offhand_slot ? 3 : 1) : view.data.living.value_or(0) & 2;
    return data;
}

Data initial() {
    Data data{};
    data.flags = data.skin_parts = data.living = 0;
    data.pose = data.frozen = 0;
    data.main_hand = 1;
    data.air = damage::max_air;
    data.particles.emplace();
    data.ambient = false;
    data.absorption = 0;
    return data;
}

std::optional<Data> difference(const Data& before, Data now, bool repeat_particles = false) {
    bool changed = false;
    const auto visit = [&](auto member) {
        if (before.*member == now.*member) (now.*member).reset();
        else changed = true;
    };
    visit(&Data::flags);
    visit(&Data::skin_parts);
    visit(&Data::main_hand);
    visit(&Data::living);
    visit(&Data::pose);
    visit(&Data::frozen);
    visit(&Data::air);
    if (repeat_particles && now.particles && !now.particles->empty()) changed = true;
    else visit(&Data::particles);
    visit(&Data::ambient);
    visit(&Data::absorption);
    visit(&Data::health);
    if (changed) return now;
    return std::nullopt;
}

// A one-tick level may already be gone in the end-of-tick snapshot.
// Replay the validated requests against the last presented levels, then
// reconcile the result with the authoritative tick below.
using Changed = std::set<std::uint8_t>;
std::uint8_t flags(const effects::Level& level, bool added) {
    return static_cast<std::uint8_t>((level.ambient ? 1 : 0) | (level.particles ? 2 : 0) |
                                     (level.icon ? 4 : 0) | (added ? 8 : 0));
}

void commanded_effects(const Sessions::Player& p, AvatarView& view, const Wire& wire, net::Outbox& out,
                       LivingState& visible, Changed& changed) {
    for (const auto& effect : view.effect_commands) {
        if (effect.player != p.key() || effect.id >= effects::count || visible.dead) continue;
        if (!effect.duration) {
            if (living::clear(visible, effect.id)) {
                changed.insert(effect.id);
                out.send(p.id, wire.remove_mob_effect(p.number, effect.id));
            }
            continue;
        }
        const auto added = !living::amplifier(visible, effect.id);
        if (!living::give(visible, effect.id, {effect.amplifier, effect.duration, effect.ambient,
                                              !effect.hidden, !effect.hidden})) continue;
        changed.insert(effect.id);
        const auto& level = std::ranges::find(visible.effects, effect.id, &effects::Effect::id)->levels.front();
        out.send(p.id, wire.update_mob_effect(p.number, effect.id, level.amplifier, level.duration, flags(level, added)));
    }
    view.effect_commands.clear();
}

void effects_changed(const Sessions::Player& p, const Wire& wire, net::Outbox& out,
                     const std::vector<effects::Effect>& before, const std::vector<effects::Effect>& now,
                     Changed& changed, bool returning) {
    for (const auto& old : before) {
        if (std::ranges::find(now, old.id, &effects::Effect::id) == now.end()) {
            auto prior = old;
            const auto expired = effects::tick(prior);
            if (expired.ended && expired.next) {
                const auto& level = prior.levels.front();
                out.send(p.id, wire.update_mob_effect(p.number, old.id, level.amplifier, 0, flags(level, false)));
            }
            changed.insert(old.id);
            out.send(p.id, wire.remove_mob_effect(p.number, old.id));
        }
    }
    for (const auto& e : now) {
        const auto it = std::ranges::find(before, e.id, &effects::Effect::id);
        const auto& level = e.levels.front();
        const bool added = it == before.end();
        auto duration = level.duration;
        bool stepped = false, refresh = true;
        if (!added) {
            auto expected = *it;
            const auto step = effects::tick(expected);
            if (!step.ended && !step.next && !step.again && expected.levels.front() == level) continue;
            stepped = !step.ended && expected.levels.front() == level;
            refresh = !(stepped && step.again && !step.next);
        }
        // Presentation precedes countdown for an addition or refresh.
        if (!stepped && duration >= 0 && duration < INT32_MAX) ++duration;
        if (refresh) changed.insert(e.id);
        out.send(p.id, wire.update_mob_effect(p.number, e.id, level.amplifier, duration, flags(level, added && !returning)));
    }
}

// Choose only a loaded, supported, dry destination. The command carries
// the selected position, so replay never repeats a presentation-side draw.
std::optional<Vec3> chorus_destination(const VersionBundle& bundle, const runtime::Engine& engine, Vec3 from,
                                       std::uint64_t draw) {
    LevelRandom random(static_cast<std::int64_t>(draw));
    const int bottom = bundle.world.min_y;
    const auto lookup = [&](BlockPos pos) { return engine.block(DimensionId::overworld, pos); };
    for (int i = 0; i < 16; ++i) {
        const double x = from.x + (random.next_float() - 0.5) * 16.0;
        const double z = from.z + (random.next_float() - 0.5) * 16.0;
        const auto y = std::clamp(static_cast<int>(std::floor(from.y)) + random.next_int(16) - 8,
                                  bottom, bottom + bundle.world.height - 2);
        BlockPos cell = block_of({x, static_cast<double>(y), z});
        while (cell.y > bottom) {
            const auto below = lookup(cell.relative(Direction::down));
            if (!below || !physics::collision_boxes(*below, bundle.schema.content_release).empty()) break;
            --cell.y;
        }
        if (cell.y <= bottom || !lookup(cell.relative(Direction::down))) continue;
        const Vec3 feet{cell.x + 0.5, static_cast<double>(cell.y), cell.z + 0.5};
        const auto low = lookup(cell), high = lookup(cell.relative(Direction::up));
        if (within_border(feet) && low && high && low->is_air() && high->is_air()) return feet;
    }
    return std::nullopt;
}

Sound eating(const food::Consumable& c) {
    if (c.sound == food::Sound::eat) return Sound::eat;
    return c.sound == food::Sound::honey_drink ? Sound::honey_drink : Sound::drink;
}
} // namespace

void Sessions::avatar_observe(Player& subject, net::ConnId viewer, std::int32_t number, net::Outbox& out) {
    auto& view = AvatarView::of(clients_.at(subject.id).avatar);
    if (!view.previous) return;
    view.observed.insert(viewer);
    if (const auto d = difference(initial(), view.data)) out.send(viewer, wire_.player_data(number, *d));
    equip slots;
    for (std::uint8_t i = 0; i < view.equipment.size(); ++i)
        if (!view.equipment[i].empty()) slots.emplace_back(i, stack(view.equipment[i]));
    if (!slots.empty()) out.send(viewer, wire_.set_equipment(number, slots));
    std::vector<attributes::Instance> current;
    for (const auto type : view.known) current.push_back(view.attributes[static_cast<unsigned>(type)]);
    if (!current.empty()) out.send(viewer, wire_.update_attributes(number, current));
}

void Sessions::avatar_finish(Player& p, net::Outbox& out) {
    auto& a = AvatarView::of(clients_.at(p.id).avatar);
    if (!a.changed.empty()) {
        const bool returning = std::exchange(a.returning, false);
        if (!returning) out.send(p.id, wire_.update_attributes(p.number, a.changed));
        const auto seen = followers_.find(p.id);
        if (seen != followers_.end())
            for (const auto viewer : seen->second)
                if (returning || !a.observed.contains(viewer))
                    out.send(viewer, wire_.update_attributes(clients_.at(viewer).others.at(p.id), a.changed));
        a.changed.clear();
    }
    a.observed.clear();
    if (a.impulse || a.hurt_velocity) {
        const auto v = a.impulse.value_or(Vec3{0, -0.0784, 0});
        const auto dx = v.x - a.told_velocity.x, dy = v.y - a.told_velocity.y, dz = v.z - a.told_velocity.z;
        const auto change = dx * dx + dy * dy + dz * dz;
        const auto seen = followers_.find(p.id);
        if (a.hurt_velocity) out.send(p.id, wire_.entity_motion(p.number, v));
        if (a.hurt_velocity || change > 1e-7 || (change && v == Vec3{})) {
            if (seen != followers_.end())
                for (const auto viewer : seen->second)
                    out.send(viewer, wire_.entity_motion(clients_.at(viewer).others.at(p.id), v));
            if (a.impulse) a.told_velocity = v;
        }
        a.hurt_velocity = false;
        a.impulse.reset();
    }
}

void Sessions::avatar_publish(Player& p, const PlayerInventory& inventory, const runtime::Engine& engine, net::Outbox& out) {
    auto& client = clients_.at(p.id);
    auto& a = AvatarView::of(client.avatar);
    const auto& avatar = *inventory.avatar;
    const auto& life = avatar.living;
    const bool respawn = a.previous && a.previous->living.dead && !life.dead;
    const bool fresh = !a.previous || respawn;
    const auto viewers = [&](auto send) {
        if (const auto it = followers_.find(p.id); it != followers_.end())
            for (const auto id : it->second) send(id, clients_.at(id).others.at(p.id));
    };
    const auto sound = [&](Sound s, bool own = true, float volume = 1, Wire::SoundCategory group = Wire::SoundCategory::player) {
        auto audience = nearby(p.position, 16);
        if (!own) std::erase(audience, p.id);
        if (!audience.empty()) out.send(audience, out.share(wire_.player_sound(s, p.position, volume, 1, static_cast<std::int64_t>(sound_seed_++), group)));
    };
    if (respawn) {
        const auto spawn = a.spawn;
        a = AvatarView{};
        a.spawn = spawn;
        client.sprinting = p.sneaking = false;
        client.health.reset();
        client.resync = client.experience = true;
        client.correction = client.awaiting_resume = true;
        client.motion.reset();
        p.yaw = p.pitch = 0;
        out.send(p.id, wire_.respawn({p.number, config_.max_players, p.view_distance, config_.simulation_distance,
                                      dimension_type_, avatar.game_mode}));
        out.send(p.id, wire_.player_abilities(avatar.game_mode == 1 ? 0x0d : avatar.game_mode == 3 ? 7 : 0, 0.05f, 0.1f));
        out.send(p.id, wire_.set_held_slot(avatar.held));
    }
    a.respawning = false;
    if (life.dead) a.use.reset();
    if (const auto fruit = std::exchange(a.fruit, std::nullopt); fruit && fruit->second == avatar.position && !life.dead) {
        client.awaiting_resume = true;
        out.send(p.id, wire_.entity_event(p.number, 46));
        viewers([&](auto id, int n) { out.send(id, wire_.entity_event(n, 46)); });
        out.send(nearby(fruit->first, 16), out.share(wire_.player_sound(Sound::chorus_teleport, fruit->first, 1, 1,
                                                                      static_cast<std::int64_t>(sound_seed_++))));
    }
    if (a.use && !a.use->shield) {
        auto& use = *a.use;
        const auto* c = food::of(use.stack.item);
        if (std::exchange(a.played_use, false)) sound(eating(*c), false, 0.5f);
        if (use.admission) {
            const bool applied = std::ranges::any_of(engine.events(), [&](const TraceRecord& e) {
                return e.kind == TraceKind::command_applied && e.a == *use.admission;
            });
            if (applied) {
                out.send(p.id, wire_.entity_event(p.number, 9));
                if (c->food()) {
                    sound(eating(*c), true, 1, Wire::SoundCategory::neutral);
                    sound(Sound::burp, true, 0.5f);
                }
                // Only use the stack's version-specific components after the
                // matching consumption succeeded. Effects are ordinary inputs.
                const auto& codec = wire_.components();
                const auto& patch = use.stack.components;
                const auto give = [&](const protocol::ComponentCodec::ItemEffect& e) {
                    if (e.effect < 0 || e.effect >= static_cast<int>(effects::count) || e.amplifier < 0 ||
                        e.amplifier > 255 || !e.duration || e.duration < effects::infinite) return;
                    const auto effect = static_cast<std::uint8_t>(e.effect);
                    admit(PlayerEffect{p.key(), effect, e.amplifier, effects::instant(effect) ? 1 : e.duration,
                                       !e.particles, e.ambient}, {p.id});
                };
                if (c->special == food::Special::stew)
                    for (const auto& e : codec.stew_effects_of(patch)) give(e);
                if (c->special == food::Special::potion) {
                    if (const auto potion = codec.potion_of(patch))
                        for (const auto& e : potions::effects(*potion))
                            if (const auto id = effects::id(e.effect)) give({*id, e.amplifier, e.duration});
                    for (const auto& e : codec.potion_effects_of(patch)) give(e);
                }
                if (c->special == food::Special::ominous) {
                    const auto amplifier = std::clamp(codec.varint_of(patch, "ominous_bottle_amplifier").value_or(0), 0, 4);
                    give({effects::id("bad_omen").value(), amplifier, 120000, false, false, true});
                    sound(Sound::ominous_bottle);
                }
                if (c->special == food::Special::teleport) {
                    const auto destination = chorus_destination(bundle_, engine, avatar.position,
                                                               *use.admission ^ engine.time() ^ p.key().lo);
                    if (destination) {
                        admit(PlayerPresence{p.key(), *destination, false, true, p.held}, {p.id});
                        a.fruit = {avatar.position, *destination};
                    }
                    a.fruit_wait = 20;
                    out.send(p.id, wire_.cooldown("minecraft:chorus_fruit", 20));
                }
            }
            a.use.reset();
        }
    }

    Changed changes;
    const LivingState empty;
    const auto& previous = fresh ? empty : a.previous->living;
    LivingState presented;
    const auto* before = &previous;
    if (!a.effect_commands.empty()) {
        presented = previous;
        commanded_effects(p, a, wire_, out, presented, changes);
        before = &presented;
    }
    for (const auto& packet : a.effect_feedback) out.send(p.id, packet);
    a.effect_feedback.clear();
    if (life.dead && (fresh || !a.previous->living.dead)) {
        out.send(p.id, wire_.combat_kill(p.number, protocol::nbt::Tag::string(p.profile.name + " died")));
        out.send(p.id, wire_.entity_event(p.number, 3));
        viewers([&](auto id, int n) { out.send(id, wire_.entity_event(n, 3)); });
    }
    a.hold_health = false;
    if (!fresh && (life.health < previous.health || life.absorption < previous.absorption)) {
        const auto key = p.key();
        const bool struck = std::ranges::any_of(engine.events(), [&](const TraceRecord& e) {
            return e.kind == TraceKind::player_strike && e.a == key.hi && e.b == key.lo;
        });
        a.hold_health = struck || living::attribute(previous, Attribute::max_health) > living::attribute(life, Attribute::max_health);
        if (!struck && previous.hurt_cooldown <= 10 && life.hurt_cooldown > 10) {
            const bool fall = avatar.on_ground && a.previous->fall_distance > 0;
            const auto active = [&](std::string_view name) {
                return living::amplifier(*before, effects::id(name).value()).has_value();
            };
            const bool drowning = life.air == 0 && a.previous->living.air < 0;
            const auto type = fall ? "minecraft:fall" : drowning ? "minecraft:drown" :
                              active("instant_damage") || active("poison") ? "minecraft:magic" :
                              active("wither") ? "minecraft:wither" :
                              life.fire_ticks > 0 ? "minecraft:on_fire" : "minecraft:generic";
            a.hurt_velocity = !drowning;
            const auto index = config_.data ? server::registry_index(config_.data->registries, "minecraft:damage_type", type).value_or(0) : 0;
            out.send(p.id, wire_.damage_event(p.number, index));
            viewers([&](auto id, int n) { out.send(id, wire_.damage_event(n, index)); });
            if (fall) sound(life.last_hurt > 4 ? Sound::big_fall : Sound::small_fall);
            sound(life.dead ? Sound::death : Sound::hurt, false);
        }
    }
    for (const auto& packet : a.kill_feedback) out.send(p.id, packet);
    a.kill_feedback.clear();
    effects_changed(p, wire_, out, before->effects, life.effects, changes, fresh && a.returning);
    // The preceding tick's effect, air and health metadata follows the
    // direct effect packets. A refresh can resend identical particles.
    auto data = describe(p, fresh ? avatar : *a.previous, a, client.sprinting);
    const bool repeat = std::exchange(a.repeat_particles, !fresh && !changes.empty());
    if (const auto d = difference(fresh ? initial() : a.data, data, repeat)) {
        out.send(p.id, wire_.player_data(p.number, *d));
        viewers([&](auto id, int n) { out.send(id, wire_.player_data(n, *d)); });
    }
    a.data = std::move(data);

    equip slots;
    const ItemStack hidden{};
    static const auto shield = items::by_name("minecraft:shield").value();
    const auto equipped_by = [&](int index, bool fallback) {
        // Only accepted placements and offhand swaps can change the
        // sound of an otherwise identical piece of equipment.
        for (const auto& e : engine.events()) {
            if (e.kind != TraceKind::command_applied) continue;
            const auto it = actions_.find(e.a);
            if (it == actions_.end() || it->second.id != p.id) continue;
            const auto& action = it->second;
            if (action.creative_slot && action.creative_slot->first == index) return true;
            if (index == offhand_slot && action.click && action.click->mode == 2 && action.click->button == 40) return false;
        }
        return fallback;
    };
    for (std::uint8_t i = 0; i < a.equipment.size(); ++i) {
        auto& last = a.equipment[i];
        const auto slot = static_cast<equipment::Slot>(i);
        const auto& item = avatar.game_mode == 3 ? hidden : inventory.slots[equipment::inventory_slot(slot, avatar.held)];
        if (last == item) continue;
        if (slot == equipment::Slot::mainhand && last.item != item.item) a.charge = 0;
        if (!fresh && a.previous->game_mode != 3 && !item.empty()) {
            const auto index = equipment::inventory_slot(slot, avatar.held);
            if (slot == equipment::Slot::offhand && item.item == shield && equipped_by(index, item.item != last.item)) sound(Sound::equip_generic);
            const auto* piece = equipment::wearable(item.item);
            if (piece && slot == piece->slot && (last.item != item.item || last.components != item.components || equipped_by(index, false))) {
                const auto effect = static_cast<Sound>(static_cast<unsigned>(Sound::equip_generic) + static_cast<unsigned>(piece->sound));
                sound(effect);
            }
        }
        slots.emplace_back(i, stack(item));
        last = item;
    }
    if (!slots.empty()) viewers([&](auto id, int n) { out.send(id, wire_.set_equipment(n, slots)); });

    auto attrs = player::attributes(inventory, config_.data ? config_.data->game.get() : nullptr);
    if (client.sprinting != avatar.sprinting) {
        auto& speed = attrs[static_cast<unsigned>(Attribute::movement_speed)].modifiers;
        if (client.sprinting) speed.push_back(attributes::sprinting);
        else std::erase(speed, attributes::sprinting);
    }
    a.changed = std::exchange(a.next_attributes, {});
    for (std::size_t i = 0; i < attrs.size(); ++i) {
        auto& prop = attrs[i];
        const auto type = prop.attribute;
        if (!attributes::synced(type)) continue;
        const bool reach = type == Attribute::block_interaction_range || type == Attribute::entity_interaction_range;
        auto& old = a.attributes[i].modifiers;
        // Unchanged modifiers keep their insertion order. Renewed effects
        // are removed and appended even for the same amplifier.
        bool refreshed = false;
        for (auto id : changes) {
            const auto effect = attributes::effect_modifier(id, 0);
            if (!effect || effect->attribute != type) continue;
            refreshed = true;
            std::erase_if(old, [&](const auto& m) { return m.id == effect->modifier.id; });
        }
        if (!fresh && old.size() && prop.modifiers.size() > 1) {
            const auto rank = [&](const auto& mod) { return std::ranges::find(old, mod) - old.begin(); };
            std::stable_sort(prop.modifiers.begin(), prop.modifiers.end(), [&](const auto& x, const auto& y) { return rank(x) < rank(y); });
        }
        const bool known = reach || type == Attribute::movement_speed;
        if (fresh ? (known || !prop.modifiers.empty()) :
                    refreshed || prop.modifiers != old) {
            a.known.insert(type);
            (fresh ? a.changed : a.next_attributes).push_back(prop);
        }
    }
    if (fresh && a.returning && !a.changed.empty()) out.send(p.id, wire_.update_attributes(p.number, a.changed));
    a.attributes = std::move(attrs);
    a.previous = avatar;
}
} // namespace circuit::view
