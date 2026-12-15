// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/food.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/physics.hpp>
#include "../server/consumption.hpp"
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

// Keep the last visible state until there is an actual command or
// completed use. The final state is reconciled after the tick countdown.
struct EffectUpdates {
    const Sessions::Player& p;
    const Wire& wire;
    net::Outbox& out;
    const LivingState& previous;
    std::optional<LivingState> shown;
    Changed changed;

    void apply(std::uint8_t id, effects::Level level, const auto& sound) {
        if (id >= effects::count || previous.dead) return;
        if (!shown) shown = previous;
        if (!level.duration) {
            if (living::clear(*shown, id)) {
                changed.insert(id);
                out.send(p.id, wire.remove_mob_effect(p.number, id));
            }
            return;
        }
        const auto added = !living::amplifier(*shown, id);
        if (!living::give(*shown, id, level)) return;
        changed.insert(id);
        const auto& active = std::ranges::find(shown->effects, id, &effects::Effect::id)->levels.front();
        out.send(p.id, wire.update_mob_effect(p.number, id, active.amplifier, active.duration, flags(active, added)));
        if (!added) return;
        static const auto bad = effects::id("bad_omen"), trial = effects::id("trial_omen"), raid = effects::id("raid_omen");
        if (id == bad) sound(Sound::bad_omen);
        else if (id == trial) sound(Sound::trial_omen);
        else if (id == raid) sound(Sound::raid_omen);
    }
};

void effects_changed(const Sessions::Player& p, const Wire& wire, net::Outbox& out,
                     const std::vector<effects::Effect>& before, const std::vector<effects::Effect>& now,
                     Changed& changed, bool returning, bool& periodic) {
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
        else periodic = true;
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
    const auto data = difference(initial(), view.data);
    if (data) out.send(viewer, wire_.player_data(number, *data));
    equip slots;
    for (std::uint8_t i = 0; i < view.equipment.size(); ++i)
        if (!view.equipment[i].empty()) slots.emplace_back(i, stack(view.equipment[i]));
    std::vector<attributes::Instance> current;
    for (const auto type : view.known) current.push_back(view.attributes[static_cast<unsigned>(type)]);
    if (!current.empty()) out.send(viewer, wire_.update_attributes(number, current));
    if (!slots.empty()) out.send(viewer, wire_.set_equipment(number, slots));
    // The first update is also broadcast to players already tracking
    // the newcomer. Later observers get only the initial snapshot.
    if (view.fresh && data) out.send(viewer, wire_.player_data(number, *data));
}

void Sessions::avatar_finish(Player& p, net::Outbox& out) {
    auto& a = AvatarView::of(clients_.at(p.id).avatar);
    if (!a.changed_equipment.empty() || a.swapped) {
        if (const auto seen = followers_.find(p.id); seen != followers_.end()) {
            for (const auto viewer : seen->second) {
                if (a.observed.contains(viewer)) continue;
                if (a.swapped) out.send(viewer, wire_.entity_event(p.number, 55));
                if (!a.changed_equipment.empty()) out.send(viewer, wire_.set_equipment(p.number, a.changed_equipment));
            }
        }
        a.swapped = false;
        a.changed_equipment.clear();
    }
    if (!a.changed.empty()) {
        const bool returning = std::exchange(a.returning, false);
        if (!returning) out.send(p.id, wire_.update_attributes(p.number, a.changed));
        const auto seen = followers_.find(p.id);
        if (seen != followers_.end())
            for (const auto viewer : seen->second)
                if (returning || !a.observed.contains(viewer))
                    out.send(viewer, wire_.update_attributes(clients_.at(viewer).others.at(p.id), a.changed));
        if (returning && p.profile.game_mode == 1) {
            auto& block = a.attributes[static_cast<unsigned>(Attribute::block_interaction_range)];
            auto& entity = a.attributes[static_cast<unsigned>(Attribute::entity_interaction_range)];
            block.modifiers.push_back(attributes::creative_block_range);
            entity.modifiers.push_back(attributes::creative_entity_range);
            const std::array mode{block, entity};
            out.send(p.id, wire_.update_attributes(p.number, mode));
            if (seen != followers_.end())
                for (const auto viewer : seen->second)
                    out.send(viewer, wire_.update_attributes(clients_.at(viewer).others.at(p.id), mode));
        }
        a.changed.clear();
    }
    a.observed.clear();
    a.fresh = a.new_body = false;
    if (std::exchange(a.pending_death, false)) {
        if (const auto seen = followers_.find(p.id); seen != followers_.end())
            for (const auto viewer : seen->second) out.send(viewer, wire_.entity_event(p.number, 3));
    }
    if (!a.impulse && a.hurt_velocity) avatar_velocity(p, out);
}

void Sessions::avatar_velocity(Player& p, net::Outbox& out) {
    auto& a = AvatarView::of(clients_.at(p.id).avatar);
    if (a.impulse || a.hurt_velocity) {
        const auto v = a.impulse.value_or(Vec3{0, -0.0784, 0});
        const auto dx = v.x - a.told_velocity.x, dy = v.y - a.told_velocity.y, dz = v.z - a.told_velocity.z;
        const auto change = dx * dx + dy * dy + dz * dz;
        const auto seen = followers_.find(p.id);
        const auto motion = wire_.entity_motion(p.number, v);
        const auto nearby = [&] {
            if (seen != followers_.end())
                for (const auto viewer : seen->second) out.send(viewer, motion);
        };
        if (a.impulse && (change > 1e-7 || (change && v == Vec3{}))) {
            nearby();
            a.told_velocity = v;
        }
        if (a.hurt_velocity) {
            out.send(p.id, motion);
            nearby();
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
        auto known = std::move(a.known);
        a = AvatarView{};
        a.spawn = spawn;
        a.known = std::move(known);
        a.returning = true;
        avatar_hide(p, false, out);
        moved_.insert(p.id);
        client.sprinting = p.sneaking = false;
        client.health.reset();
        client.resync = client.experience = true;
        client.correction = client.awaiting_resume = true;
        client.motion.reset();
        p.yaw = p.pitch = 0;
        out.send(p.id, wire_.player_abilities(avatar.game_mode == 1 ? 0x0d : avatar.game_mode == 3 ? 7 : 0, 0.05f, 0.1f));
        out.send(p.id, wire_.respawn({p.number, config_.max_players, p.view_distance, config_.simulation_distance,
                                      dimension_type_, avatar.game_mode}));
    }
    a.fresh = fresh;
    a.new_body = respawn;
    a.hurt_velocity |= std::exchange(a.next_velocity, false);
    a.respawning = false;
    if (life.dead) a.use.reset();
    if (a.shield_wait && !--a.shield_wait) out.send(p.id, wire_.cooldown("minecraft:shield", 0));
    if (a.fruit_wait && !--a.fruit_wait) out.send(p.id, wire_.cooldown("minecraft:chorus_fruit", 0));
    if (const auto fruit = std::exchange(a.fruit, std::nullopt); fruit && !life.dead) {
        if (fruit->second == avatar.position) {
            client.awaiting_resume = true;
            a.fruit_origin = fruit->first;
        } else out.send(p.id, wire_.cooldown("minecraft:chorus_fruit", a.fruit_wait));
    }
    const LivingState empty;
    const auto& previous = fresh ? empty : a.previous->living;
    EffectUpdates updates{p, wire_, out, previous, {}, {}};
    for (const auto& effect : a.effect_commands) {
        if (effect.player != p.key()) continue;
        updates.apply(effect.id, {effect.amplifier, effect.duration, effect.ambient, !effect.hidden, !effect.hidden}, sound);
    }
    a.effect_commands.clear();
    for (const auto& packet : a.effect_feedback) out.send(p.id, packet);
    a.effect_feedback.clear();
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
                // The settled command, never a client prediction, drives
                // presentation. Data-less hosts retain tag 42 and its
                // individual follow-up inputs.
                using enum food::Special;
                if (c->special == potion || c->special == stew || c->special == ominous) {
                    const auto levels = use.with_components ? config_.data->game->item_effects_of(use.stack)
                                                            : server::consumed_effects(wire_.components(), use.stack);
                    for (const auto& [id, level] : levels) {
                        if (!use.with_components)
                            admit(PlayerEffect{p.key(), id, level.amplifier, level.duration, !level.particles, level.ambient}, {p.id});
                        else if (c->special != potion || !effects::instant(id))
                            updates.apply(id, level, sound);
                    }
                    if (c->special == ominous) sound(Sound::ominous_bottle);
                }
                if (c->food()) {
                    sound(eating(*c), true, 1, Wire::SoundCategory::neutral);
                    sound(Sound::burp, true, 0.5f);
                    // Guaranteed effects use the item's order. Conditional
                    // ones come solely from the observed tick below.
                    for (const auto& e : c->effects)
                        if (e.probability == 1)
                            if (const auto id = effects::id(e.effect)) updates.apply(*id, {e.amplifier, e.duration}, sound);
                }
                if (c->special == food::Special::teleport) {
                    const auto destination = chorus_destination(bundle_, engine, avatar.position,
                                                               *use.admission ^ engine.time() ^ p.key().lo);
                    if (destination) {
                        admit(PlayerPresence{p.key(), *destination, false, true, p.held}, {p.id});
                        a.fruit = {avatar.position, *destination};
                    }
                    a.fruit_wait = destination ? 21 : 20;
                    if (!destination) out.send(p.id, wire_.cooldown("minecraft:chorus_fruit", 20));
                }
            }
            a.use.reset();
        }
    }

    auto& changes = updates.changed;
    const auto* before = updates.shown ? &*updates.shown : &previous;
    const auto tick = std::exchange(a.events, {});
    a.hold_health = tick.attacked;
    const auto key = p.key();
    const bool died = life.dead && !previous.dead;
    if (died) {
        a.pending_death = tick.emptied;
    } else if (life.dead && a.dead_ticks < 20 && ++a.dead_ticks == 20) {
        avatar_hide(p, true, out);
        auto eye = p.position;
        eye.y += 1.62;
        admit(CloseContainer{key, eye, {}, true, client.window ? std::optional{client.window->pos} : std::nullopt}, {p.id});
        client.window.reset();
    }
    for (const auto flags : tick.injuries) avatar_damage(p, avatar.position, flags, out);
    if (died && !tick.lethal) avatar_death(p, Harm::kill, false, nullptr, out);
    if (life.health < previous.health)
        a.hold_health |= living::attribute(previous, Attribute::max_health) > living::attribute(life, Attribute::max_health);
    if (life.dead) a.hold_health = false;
    for (const auto& packet : a.kill_feedback) out.send(p.id, packet);
    a.kill_feedback.clear();
    bool periodic{};
    if (!life.dead || before->effects != life.effects)
        effects_changed(p, wire_, out, before->effects, life.effects, changes, fresh && a.returning, periodic);
    for (const auto& packet : a.beacon_sounds) out.send(p.id, packet);
    a.beacon_sounds.clear();
    // The preceding tick's effect, air and health metadata follows the
    // direct effect packets. A refresh can resend identical particles.
    auto data = describe(p, fresh ? avatar : *a.previous, a, client.sprinting);
    if (fresh && a.returning) {
        data.particles.emplace();
        data.ambient = false;
    }
    const bool repeat = std::exchange(a.repeat_particles, !fresh && (periodic || !changes.empty()));
    // Releasing use comes after vitals and before inventory slots.
    if (!fresh && data.living != a.data.living && !(data.living.value_or(0) & 1))
        a.released = a.data.living = data.living;
    if (auto d = difference(fresh ? initial() : a.data, data, repeat)) {
        if (respawn) a.respawn_data.push_back(wire_.player_data(p.number, *d));
        else out.send(p.id, wire_.player_data(p.number, *d));
        viewers([&](auto id, int n) { out.send(id, wire_.player_data(n, *d)); });
    }
    a.data = std::move(data);

    equip slots;
    const ItemStack hidden{};
    static const auto shield = items::by_name("minecraft:shield").value();
    const bool swapped = a.equipment[0] != a.equipment[1] && avatar.game_mode != 3 &&
                         inventory.slots[offhand_slot] == a.equipment[0] &&
                         inventory.slots[hotbar_first + avatar.held] == a.equipment[1];
    std::vector<std::string_view> replaced, enchanted_slots;
    const auto worn = std::exchange(a.worn_slots, 0);
    for (std::uint8_t i = 0; i < a.equipment.size(); ++i) {
        auto& last = a.equipment[i];
        const auto slot = static_cast<equipment::Slot>(i);
        const auto& item = avatar.game_mode == 3 ? hidden : inventory.slots[equipment::inventory_slot(slot, avatar.held)];
        const bool changed = last != item;
        if (!changed && !(worn & (1u << i))) continue;
        if (changed && tick.wear && !last.empty() && (item.empty() || item.item == last.item)) {
            // Show wear after the strike. Re-evaluate unchanged item
            // modifiers on the following tick, after sprint ends.
            a.worn_slots |= 1u << i;
            if (item.empty() && !life.dead) {
                const auto event = static_cast<std::int8_t>(47 + (i < 2 ? i : 7 - i));
                out.send(p.id, wire_.entity_event(p.number, event));
                viewers([&](auto id, int n) { out.send(id, wire_.entity_event(n, event)); });
            }
            slots.emplace_back(i, stack(item));
            last = item;
            continue;
        }
        enchanted_slots.push_back(equipment::slot_name(slot));
        if (slot == equipment::Slot::mainhand) {
            if (last.item != item.item) a.charge = 0;
            replaced.push_back("base_attack_speed");
        }
        if (slot >= equipment::Slot::feet)
            replaced.push_back(equipment::armor_modifier(slot));
        if (!changed) continue;
        if (!fresh && a.previous->game_mode != 3 && !item.empty()) {
            const auto index = equipment::inventory_slot(slot, avatar.held);
            if (slot == equipment::Slot::offhand && item.item == shield && !tick.hand_swap &&
                (item.item != last.item || tick.placed[index])) sound(Sound::equip_generic);
            const auto* piece = equipment::wearable(item.item);
            if (piece && slot == piece->slot && (last.item != item.item || last.components != item.components || tick.placed[index])) {
                const auto effect = static_cast<Sound>(static_cast<unsigned>(Sound::equip_generic) + static_cast<unsigned>(piece->sound));
                sound(effect);
            }
        }
        if (!swapped || i > 1) slots.emplace_back(i, stack(item));
        last = item;
    }
    a.swapped = swapped;
    a.changed_equipment = std::move(slots);

    // On re-entry the server first sends learned attributes with active
    // effects. Reach and equipment are applied after the player appears.
    const auto attributes_now = [&] {
        if (!fresh || !a.returning)
            return player::attributes(inventory, config_.data ? config_.data->game.get() : nullptr);
        PlayerInventory base{};
        base.avatar = avatar;
        base.avatar->game_mode = 0;
        return player::attributes(base);
    };
    auto attrs = attributes_now();
    if (client.sprinting != avatar.sprinting) {
        auto& speed = attrs[static_cast<unsigned>(Attribute::movement_speed)].modifiers;
        if (client.sprinting) speed.push_back(attributes::sprinting);
        else std::erase(speed, attributes::sprinting);
    }
    a.changed = std::exchange(a.next_attributes, {});
    // A reduced health cap must reach the player before the vitals it
    // clamped. Other delayed changes keep their end-of-tick ordering.
    if (!fresh && client.health && std::get<0>(*client.health) > life.health &&
        std::ranges::find(a.changed, Attribute::max_health, &attributes::Instance::attribute) != a.changed.end()) {
        out.send(p.id, wire_.update_attributes(p.number, a.changed));
        viewers([&](auto id, int n) { out.send(id, wire_.update_attributes(n, a.changed)); });
        a.changed.clear();
    }
    for (std::size_t i = 0; i < attrs.size(); ++i) {
        auto& prop = attrs[i];
        const auto type = prop.attribute;
        if (!attributes::synced(type)) continue;
        const bool reach = type == Attribute::block_interaction_range || type == Attribute::entity_interaction_range;
        auto& old = a.attributes[i].modifiers;
        // Unchanged modifiers keep their insertion order. Renewed effects
        // are removed and appended even for the same amplifier.
        bool refreshed = std::erase_if(old, [&](const auto& mod) {
            if (std::ranges::find(replaced, mod.id) != replaced.end()) return true;
            const auto suffix = mod.id.rfind('/');
            return suffix != std::string_view::npos &&
                   std::ranges::find(enchanted_slots, mod.id.substr(suffix + 1)) != enchanted_slots.end();
        }) != 0;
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
        const bool known = reach || type == Attribute::movement_speed || a.known.contains(type);
        if (fresh ? (known || !prop.modifiers.empty()) :
                    refreshed || prop.modifiers != old) {
            a.known.insert(type);
            (fresh ? a.changed : a.next_attributes).push_back(prop);
        }
    }
    if (fresh && a.returning && !a.changed.empty()) {
        if (respawn) a.respawn_data.push_back(wire_.update_attributes(p.number, a.changed));
        else out.send(p.id, wire_.update_attributes(p.number, a.changed));
    }
    a.attributes = std::move(attrs);
    a.previous = avatar;
}
} // namespace circuit::view
