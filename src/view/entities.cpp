// SPDX-License-Identifier: AGPL-3.0-only
#include "entities.hpp"
#include "command_feedback.hpp"
#include "../gameplay/witch.hpp"
#include "../gameplay/arrow_target.hpp"
#include "../gameplay/cow_breeding.hpp"
#include "../gameplay/internal.hpp"
#include "../gameplay/mount.hpp"
#include "limits.hpp"
#include "throwable.hpp"
#include "give_feedback.hpp"
#include "avatar.hpp"
#include "../server/arrow_effects.hpp"
#include "../server/potion_color.hpp"
#include "../server/item_text.hpp"
#include <bit>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <utility>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <type_traits>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using net::ConnId;

namespace {
ChunkKey center(EntityView::Camera camera) {
    if (!within_border(camera.position)) throw std::invalid_argument("camera outside the world");
    return {camera.dimension, chunk_of(block_of({camera.position.x, 0, camera.position.z}))};
}

protocol::Uuid display_uuid(const Entity& e) {
    if (e.uuid != entity::Uuid{}) return {e.uuid.high, e.uuid.low};
    // Unmigrated worlds have no persistent UUID. Keep the first server's
    // wire-only fallback and never write it back into the simulation.
    return {0x43697263756974ULL, e.id.value};
}

struct LivingView {
    float yaw, head, pitch, health;
    double speed;
    std::uint16_t fire;
    bool no_gravity, no_ai, left_handed, aggressive{}, baby{}, converting{};
};

LivingView living_view(const Entity& e) {
    if (e.has_ground_body()) {
        const auto& c = e.hostile_mob();
        double speed = e.kind == EntityKind::strider ? gameplay::ground_mob_profile(e.kind)->speed : ground_body(e).speed;
        if (e.kind == EntityKind::happy_ghast) speed = .05;
        if (e.kind == EntityKind::ravager) speed = .3;
        if (e.kind == EntityKind::bat || e.kind == EntityKind::squid || e.kind == EntityKind::glow_squid ||
            e.kind == EntityKind::wandering_trader) speed = .7;
        if (e.kind == EntityKind::armadillo) speed = .14;
        if (e.kind == EntityKind::vex || e.kind == EntityKind::shulker || e.kind == EntityKind::phantom) speed = .7;
        if (gameplay::equipped_kind(e.kind)) {
            const auto& p = e.mob().equipped().profile;
            if (const auto* s = std::get_if<StandData>(&p.data)) speed = s->legacy_speed ? double(.7f) : .7;
            if (const auto* m = std::get_if<MountData>(&p.data)) speed = m->speed;
        }
        const bool pursuing = gameplay::equipped_kind(e.kind) && !gameplay::peaceful_equipped(e.kind) &&
                               (c.activity.target != PlayerKey{} || e.mob().victim != entity::Uuid{});
        return {c.yaw, c.head_yaw, c.pitch, c.health, speed, c.activity.arrow_fire,
                c.no_gravity, c.no_ai, c.left_handed, pursuing};
    }
    if (e.fish_family()) {
        const auto& f = e.fish();
        return {f.yaw, f.head_yaw, f.pitch, f.health, .7, static_cast<std::uint16_t>(std::max<int>(f.fire, 0)),
                f.no_gravity, f.no_ai, f.left_handed};
    }
    if (e.skeleton_family()) {
        const auto& s = e.skeleton();
        return {s.yaw, s.head_yaw, s.pitch, s.health, .25f, s.activity.arrow_fire, s.no_gravity,
                s.no_ai, s.left_handed, s.aggressive, false, s.conversion_time >= 0};
    }
    if (e.zombie_family()) {
        const auto& z = e.zombie();
        return {z.yaw, z.head_yaw, z.pitch, z.health, .23f, z.activity.arrow_fire, z.no_gravity,
                z.no_ai, z.left_handed, z.aggressive, z.baby, z.conversion_time >= 0};
    }
    const auto& m = e.endermite();
    return {m.yaw, m.head_yaw, m.pitch, m.health, .25f, m.activity.arrow_fire, m.traits.no_gravity,
            m.traits.no_ai, m.traits.left_handed};
}

struct AnimalDefaults {
    float health, speed;
};

// Stationary animals have no custom health or equipment.
// Both servers widen the single-precision base speed for the attribute.
AnimalDefaults animal_defaults(AnimalSpecies species) {
    switch (species) {
    case AnimalSpecies::chicken: return {4, 0.25F};
    case AnimalSpecies::cow: return {10, 0.2F};
    case AnimalSpecies::sheep: return {8, 0.23F};
    case AnimalSpecies::pig: return {10, 0.25F};
    }
    throw std::logic_error("unknown animal species");
}

protocol::Writer packet(const server::Wire& wire, std::string_view name) {
    protocol::Writer writer;
    writer.varint(wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name));
    return writer;
}

struct NameUpdate {
    const contracts::ComponentPatch* text{};
    std::optional<bool> visible{};
};

// Keep the last displayed fields per observer. The persistence bit is
// simulation state only. Multiple same-turn uses send the final text once.
NameUpdate update_name(std::unique_ptr<gameplay::AnimalName>& previous, const gameplay::AnimalName& now, bool initial) {
    if (!previous && !now.visible && now.text.empty()) return {};
    const auto* old = !initial && previous ? previous.get() : nullptr;
    NameUpdate update;
    if (old ? old->text != now.text : !now.text.empty()) update.text = &now.text;
    if (old ? old->visible != now.visible : now.visible) update.visible = now.visible;
    if (!now.visible && now.text.empty()) previous.reset();
    else if (!previous) previous = std::make_unique<gameplay::AnimalName>(now);
    else if (update.text || update.visible || initial) *previous = now;
    return update;
}

protocol::Bytes animal_metadata(const server::Wire& wire, std::int32_t id, const gameplay::AnimalPayload& state,
                                float health, bool initial, bool age_changed, bool hurt, std::optional<std::uint8_t> coat,
                                const server::Wire::PlayerData* changes = nullptr, std::optional<AnimalSpecies> species = {},
                                bool left_handed = false, NameUpdate name = {}, bool saddle = false, bool boost = false) {
    auto w = packet(wire, "set_entity_data");
    w.varint(id);
    const bool baby = state.timers.age < 0;
    if (changes && changes->flags) w.u8(0).varint(0).u8(*changes->flags);
    if (changes && changes->air) w.u8(1).varint(1).varint(*changes->air);
    wire.write_name(w, name.text, name.visible);
    if (initial && species == AnimalSpecies::pig && state.pig.read().silent) w.u8(4).varint(8).boolean(true);
    if (initial && state.no_gravity) w.u8(5).varint(8).boolean(true);
    if ((initial || hurt) && health == 0) w.u8(6).varint(21).varint(7); // dying
    if (changes && changes->frozen) w.u8(7).varint(1).varint(*changes->frozen);
    if (initial || hurt) w.u8(9).varint(3).f32(health);
    if (changes) {
        if (changes->particles) wire.write_particles(w, *changes->particles);
        if (changes->ambient) w.u8(11).varint(8).boolean(*changes->ambient);
        if (changes->arrows) w.u8(12).varint(1).varint(*changes->arrows);
    }
    if (initial && (state.timers.no_ai || left_handed))
        w.u8(15).varint(0).u8((state.timers.no_ai ? 1 : 0) | (left_handed ? 2 : 0));
    // Damage alone does not change the age flag.
    if (initial ? baby : age_changed) w.u8(16).varint(8).boolean(baby);
    // White is the default color. Both releases use bit four for a shorn sheep.
    if (coat) w.u8(17).varint(0).u8(*coat);
    if (species == AnimalSpecies::pig) {
        if (saddle && wire.protocol() == 769) w.u8(17).varint(8).boolean(!state.pig.read().saddle.empty());
        if (boost) w.u8(wire.protocol() == 769 ? 18 : 17).varint(1).varint(state.pig.read().boost);
    }
    if (initial && species && wire.protocol() == 772 && state.variant != AnimalVariant::temperate) {
        // All three registries order cold, temperate, warm. Their tracked
        // data serializers and the pig's field index are distinct.
        const int variant = state.variant == AnimalVariant::cold ? 0 : 2;
        switch (*species) {
        case AnimalSpecies::cow: w.u8(17).varint(23).varint(variant); break;
        case AnimalSpecies::chicken: w.u8(17).varint(28).varint(variant); break;
        case AnimalSpecies::pig: w.u8(18).varint(27).varint(variant); break;
        case AnimalSpecies::sheep: throw std::logic_error("unexpected sheep variant");
        }
    }
    return w.u8(0xff).take();
}

using Motion = gameplay::AnimalMotionEffects;
bool speed_changed(Motion a, Motion b) {
    return a.speed != b.speed || a.slowness != b.slowness || a.frost != b.frost;
}

struct MobSpeed {
    bool baby{}, angry{}, modifier_changed{};
    std::uint8_t size{};
    bool magma{}, repeat{}, enderman{}, drinking{}, piglet{}, mount{}, shivering{};
    const MountData* horse{};
    // Told whole by the creature's own list instead.
    bool own_speed{}, own_safe{}, own_maximum{}, own_armor{};
};
MobSpeed listed(const Entity& e, MobSpeed mob = {}) {
    using contracts::AttributeKey;
    const auto& list = e.saved_attributes();
    if (list.empty()) return mob;
    const auto told = [&](AttributeKey key) {
        const auto* entry = list.find(key);
        return entry && (entry->base || key == AttributeKey::max_health);
    };
    mob.own_speed = told(AttributeKey::movement_speed);
    mob.own_safe = told(AttributeKey::safe_fall_distance);
    mob.own_maximum = told(AttributeKey::max_health);
    mob.own_armor = told(AttributeKey::armor);
    return mob;
}
void send_any(net::Outbox& out, ConnId to, const protocol::Bytes& bytes) {
    if (!bytes.empty()) out.send(to, bytes);
}

protocol::Bytes animal_speed(const server::Wire& wire, std::int32_t id, double base, Motion now = {},
                             std::optional<Motion> previous = {}, MobSpeed mob = {}) {
    // The same registry IDs as the player attributes, but a species or
    // command-specific base. Reset an expired attribute with zero modifiers.
    const bool speed = !mob.own_speed && (!previous || now.frost || mob.modifier_changed || speed_changed(now, *previous));
    const bool safe = !mob.own_safe && (previous ? now.jump_boost != previous->jump_boost : now.jump_boost != 0);
    const bool later = wire.ids().protocol() >= 772;
    auto w = packet(wire, "update_attributes");
    mob.magma = mob.magma && !mob.own_armor;
    const bool size = mob.size && !previous;
    const bool horse = mob.horse && !previous;
    const bool full = !mob.own_maximum;
    const int count = speed + safe + (size && full) + (size && mob.magma) + horse * (1 + full);
    if (!count && (mob.own_speed || mob.own_safe || mob.own_maximum || mob.own_armor)) return {};
    w.varint(id).varint(count);
    const auto maximum = [&] {
        if (!full) return;
        w.varint(later ? 19 : 18).f64(std::min(1024, mob.size * mob.size)).varint(0);
    };
    const auto armor = [&] {
        if (mob.magma) w.varint(0).f64(3. * mob.size).varint(0);
    };
    if (size && (!later || mob.repeat)) maximum();
    if (size && mob.repeat) armor();
    const auto write = [&](std::optional<gameplay::attributes::Modifier> m) {
        if (m) w.string(std::string("minecraft:").append(m->id)).f64(m->amount).u8(static_cast<std::uint8_t>(m->operation));
    };
    if (speed) {
        const auto count = (now.speed != 0) + (now.slowness != 0) + (now.frost != 0) + mob.baby + mob.angry + mob.drinking + mob.shivering;
        w.varint(later ? 22 : 21).f64(base).varint(count);
        if (mob.baby) w.string("minecraft:baby").f64(mob.piglet ? double(.2f) : .5).u8(1);
        if (mob.shivering) w.string("minecraft:suffocating").f64(-.34f).u8(1);
        if (mob.drinking) w.string("minecraft:drinking").f64(-.25).u8(0);
        if (mob.angry) w.string("minecraft:attacking").f64(mob.enderman ? .15f : .05).u8(0);
        write(now.speed_modifier());
        write(now.slowness_modifier());
        write(now.frost_modifier());
    }
    if (horse) {
        if (full) w.varint(later ? 19 : 18).f64(mob.horse->maximum).varint(0);
        w.varint(later ? 15 : 14).f64(mob.horse->jump).varint(0);
    }
    if (size && !mob.repeat) {
        if (later) maximum();
        armor();
    }
    if (safe) {
        w.varint(later ? 24 : 23).f64(mob.mount ? 6. : 3.).varint(now.jump_boost != 0);
        write(now.jump_modifier());
    }
    return w.take();
}

protocol::Bytes vertical_move(const server::Wire& wire, std::int32_t id, std::int16_t dy, bool grounded) {
    return packet(wire, "move_entity_pos").varint(id).i16(0).i16(dy).i16(0).boolean(grounded).take();
}

// Body and head carry independent packed angles. A watched mate can
// guide the head before the first path step. Rebuild from elapsed time
// on a new subscription without asking the engine about hidden peers.
float look_at_mate(const gameplay::animal::CowActivity& activity, Vec3 feet,
                   const Vec3* mate, std::optional<float> previous) {
    if (!mate) return previous.value_or(activity.yaw);
    const auto dx = mate->x - feet.x, dz = mate->z - feet.z;
    if (dx == 0 && dz == 0) return previous.value_or(activity.yaw);
    const auto turn = [](float from, float to, float limit) {
        auto delta = std::fmod(to - from, 360.f);
        if (delta < -180) delta += 360;
        if (delta >= 180) delta -= 360;
        return from + std::clamp(delta, -limit, limit);
    };
    const auto desired = static_cast<float>(std::atan2(dz, dx) * (180.f / std::numbers::pi_v<float>)) - 90.f;
    auto head = turn(previous.value_or(0.f), desired, previous ? 10.f : 10.f * (activity.elapsed + 1));
    if (activity.waypoint_code) head = turn(activity.yaw, head, 75.f);
    return head;
}

std::uint8_t packed_angle(float yaw) {
    return static_cast<std::uint8_t>(static_cast<int>(std::floor(static_cast<double>(yaw) * 256. / 360.)));
}

bool changed_speed(Vec3 current, Vec3 last) {
    const auto x = current.x - last.x, y = current.y - last.y, z = current.z - last.z;
    // The largest observed silent delta was 0.00031594 blocks/tick,
    // and the smallest observed update was 0.00031728.
    return x * x + y * y + z * z > 1.e-7 || (current == Vec3{} && last != Vec3{});
}

// How often a creature is told of, as recorded (seen/walkers).
constexpr unsigned creature_interval(EntityKind kind) { return kind == EntityKind::allay ? 2 : 3; }
// A shot that bounces off a body is told at once (seen/shots). Nothing else turns it back or lifts it.
bool rebounds(Vec3 known, Vec3 speed) {
    return known.x * speed.x + known.z * speed.z < 0 || (known.y < 0 && speed.y > 0);
}
// A jump is told at once, a fall and a landing wait for the turn.
bool leaps(Vec3 known, bool grounded, const Entity& e) {
    return grounded && !e.on_ground && e.position.y > known.y;
}
} // namespace

EntityView::EntityView(const VersionBundle& bundle, std::int32_t first_entity, std::size_t soft_limit,
                       const std::vector<server::RegistryEntries>* standard, ChunkProjection projection,
                       std::string_view flat_biome, bool void_preset, gameplay::BiomeField::Handle biomes, bool stored_biomes,
                       const gameplay::GameData* data)
    : chunks_(bundle, soft_limit, standard, projection, flat_biome, void_preset, std::move(biomes), stored_biomes), wire_(bundle.protocol),
      tables_(*protocol::ContentTables::for_protocol(bundle.protocol)),
      mapping_(*evidence::ContentMapping::for_game_version(bundle.schema.content_release)),
      first_(static_cast<std::uint32_t>(first_entity)),
      item_tracking_limits_(bundle.rules && has_player_rules(bundle.rules->id) && projection == ChunkProjection::current),
      portal_view_(item_tracking_limits_ && bundle.rules->id == portal_rules), data_(data) {
    if (first_entity < 2) throw std::invalid_argument("reserve a network ID for the player");
}

bool EntityView::in_range(const Camera& camera, const Entity& e) const {
    const auto dx = e.position.x - camera.position.x, dz = e.position.z - camera.position.z;
    double limit = camera.tracking_distance;
    // The server's percentage scales the range of the kind, never the view.
    const double seen = camera.view_distance >= 2 && (range_percent_ != 100) ? 16. * camera.view_distance : HUGE_VAL;
    const auto within = [&](double view) {
        const auto reach = std::min({limit * range_percent_ / 100., seen, view});
        return dx * dx + dz * dz <= reach * reach;
    };
    double view = HUGE_VAL;
    if (e.exhibition()) {
        if (!portal_view_ || e.kind == EntityKind::marker) return false;
        if (camera.view_distance >= 2) view = 16. * camera.view_distance;
        if (e.kind == EntityKind::interaction) limit = std::min(limit,64.);
        else limit = std::min(limit,160.);
        return within(view);
    }
    const bool rocket = e.kind == EntityKind::firework_rocket;
    const bool hook = e.kind == EntityKind::fishing_bobber;
    if (hook && !portal_view_) return false;
    const bool short_range = portal_view_ &&
        (e.kind == EntityKind::experience_bottle || e.kind == EntityKind::splash || rocket || hook);
    if ((e.kind == EntityKind::splash || rocket || e.kind == EntityKind::trident) && !portal_view_) return false;
    const bool hostile = e.kind == EntityKind::endermite || e.has_ground_body() || e.undead_family();
    const bool bolt = e.kind == EntityKind::lightning_bolt || e.kind == EntityKind::end_crystal ||
                      e.kind == EntityKind::ender_dragon;
    const bool fish = e.fish_family();
    const bool cloud = e.kind == EntityKind::area_effect_cloud || e.kind == EntityKind::ominous_item_spawner ||
                       e.kind == EntityKind::evoker_fangs || e.kind == EntityKind::eye_of_ender || e.hanging();
    if ((hostile || bolt || fish || cloud || e.directional_projectile()) && !portal_view_) return false;
    if ((bolt || cloud || e.directional_projectile()) && camera.view_distance >= 2) view = 16. * camera.view_distance;
    if (short_range || hostile || fish || (item_tracking_limits_ && e.kind == EntityKind::item)) {
        // Tracking uses the horizontal distance, including the boundary.
        // A sent column can extend beyond the effective view distance.
        const auto radius = e.kind == EntityKind::iron_golem ? 160. : hostile ? 128. : 96.;
        limit = std::min(limit, short_range || fish ? 64.0 : radius);
        if (camera.view_distance >= 2) view = 16. * camera.view_distance;
    }
    return within(view);
}

std::int32_t EntityView::allocate_shared() {
    if (!shared_last_ && !observers_.empty()) throw std::logic_error("cannot change an active network ID sequence");
    if (shared_last_ >= INT32_MAX) throw std::overflow_error("shared network IDs exhausted");
    return static_cast<std::int32_t>(++shared_last_);
}

bool EntityView::join(std::shared_ptr<net::Peer> peer, Camera camera, net::Outbox* initial, net::RegistryLayout layout) {
    if (!chunks_.join(peer, center(camera), camera.view_distance, initial, layout)) return false;
    const auto id = peer->id();
    const auto it = observers_.find(slot(id));
    if (it != observers_.end()) clear(it->second);
    observers_.insert_or_assign(slot(id), Observer{id, camera, first_});
    return true;
}

void EntityView::unsubscribe(ConnId id, Target target) {
    const auto it = subscribers_.find(target);
    it->second.erase(id);
    if (it->second.empty()) {
        forget_projectile(target);
        tracks_.erase(target);
        gaits_.erase(target);
        if (const auto beat = beats_.find(target); beat != beats_.end()) {
            rests_[(beat->second.start + 1) % rests_.size()].erase(target);
            beats_.erase(beat);
        }
        frames_.erase(target);
        heads_.erase(target);
        subscribers_.erase(it);
    }
}

void EntityView::clear(Observer& observer) {
    for (const auto& [id, _] : observer.candidates) unsubscribe(observer.id, {observer.camera.dimension, id});
    observer.candidates.clear();
    observer.visible.clear();
    observer.mounts.clear();
    observer.seated.clear();
    observer.links.clear();
    observer.attributes.clear();
    observer.knots.clear();
    observer.quad.clear();
    observer.refused.clear();
    observer.waiting.clear();
}

bool EntityView::may_show(Observer& observer, const Candidate& c, const Entity& e) const {
    std::size_t bytes = 0;
    const auto add = [&](const ItemStack& stack) {
        const auto size = stack.components.value_bytes();
        if (size <= observed_components) bytes += size; // larger ones are left out
    };
    // What a visible entity shows again: a stack that changed.
    const auto held = [&](const ItemStack& stack) {
        if (!c.visible || c.stack != stack) add(stack);
    };
    const auto gear = [&](const auto& slots, const auto* previous) {
        // The first turn repeats equipped pieces. Protocol 769 shows a saddle as a flag.
        const bool repeat = c.walk && e.tick_count && !c.walk->gear_active;
        const auto limit = std::min<std::size_t>(slots.size(), wire_.protocol() == 769 ? 7 : 8);
        for (std::size_t i = 0; i < limit; ++i)
            if (!slots[i].components.empty() && (!previous || repeat || slots[i] != (*previous)[i])) add(slots[i]);
    };
    if (e.kind == EntityKind::item) held(e.item().stack);
    else if (e.hanging()) held(e.wall().object.item);
    else if (e.exhibition()) held(e.exhibit().object.item);
    else if (e.kind == EntityKind::pig && wire_.protocol() == 772) held(e.animal().pig.read().saddle);
    else if (e.undead_family()) {
        const auto& loadout = e.undead().loadout;
        if (loadout.present()) gear(loadout.get().equipment, c.walk ? &c.walk->gear.get().equipment : nullptr);
    } else if (gameplay::equipped_kind(e.kind)) {
        gear(e.mob().equipped().profile.gear, c.walk && c.walk->equipped ? &c.walk->equipped->slots : nullptr);
    } else if (!c.visible) {
        if (e.kind == EntityKind::ominous_item_spawner) add(e.ominous_item().item);
        else if (e.kind == EntityKind::firework_rocket) add(e.rocket().projectile);
        else if (const auto* shot = player_throw(e)) add(shot->projectile);
    }
    const auto& name = e.animal_name();
    if (!c.visible || !c.name ? !name.empty() : c.name->text != name) bytes += name.value_bytes();
    if (bytes <= small_entity) return true;
    // The first one after a pause always fits, so each one is shown.
    if (observer.shown && bytes > entity_components - std::min(observer.shown, entity_components)) return false;
    observer.shown += bytes;
    return true;
}

void EntityView::hide(Observer& observer, Candidate& c, net::Outbox& out) {
    if (!c.number) return;
    out.send(observer.id, wire_.remove_entities({c.number}));
    if (const auto shown = observer.visible.find(c.number); shown != observer.visible.end()) {
        observer.attributes.erase(shown->second);
        observer.visible.erase(shown);
    }
    c.visible = false;
    c.walk.reset();
    c.wound.reset();
    c.flight.reset();
}

void EntityView::refresh(ConnId id, net::Outbox& out) {
    const auto it = observers_.find(slot(id));
    if (it == observers_.end() || it->second.id != id) return;
    auto& observer = it->second;
    for (auto& [_, candidate] : observer.candidates)
        if (candidate.visible) hide(observer, candidate, out);
    for (const auto& [_, number] : observer.knots) out.send(id, wire_.remove_entities({number}));
    observer.mounts.clear();
    observer.seated.clear();
    observer.links.clear();
    observer.attributes.clear();
    observer.knots.clear();
    observer.quad.clear();
    observer.moved = true;
}

void EntityView::leave(ConnId id) {
    const auto it = observers_.find(slot(id));
    if (it == observers_.end() || it->second.id != id) return;
    chunks_.leave(id);
    clear(it->second);
    observers_.erase(it);
}

void EntityView::move(ConnId id, Camera camera) {
    const auto it = observers_.find(slot(id));
    if (it == observers_.end() || it->second.id != id) return;
    auto& observer = it->second;
    if (camera == observer.camera && !observer.held_item_distance) return;
    chunks_.move(id, center(camera), camera.view_distance);
    // Respawn discards the client-side world but keeps the connection.
    if (camera.dimension != observer.camera.dimension) clear(observer);
    // A preference change alone keeps existing items in their current
    // tracking state. Never mask a movement already queued for this tick.
    const auto& old = observer.camera;
    const bool preference = item_tracking_limits_ && (!observer.moved || observer.held_item_distance) &&
        old.position == camera.position && old.dimension == camera.dimension &&
        old.tracking_distance == camera.tracking_distance && old.view_distance != camera.view_distance &&
        old.view_distance >= 2 && camera.view_distance >= 2;
    if (!preference) observer.held_item_distance = 0;
    else if (!observer.held_item_distance) observer.held_item_distance = old.view_distance;
    observer.camera = camera;
    observer.moved = true;
}

void EntityView::map_frames(const FrameVisitor& visit) const {
    for (const auto& [target, site] : frames_) {
        const auto watching = subscribers_.find(target);
        if (watching == subscribers_.end()) continue;
        for (const auto id : watching->second) {
            const auto it = observers_.find(slot(id));
            if (it == observers_.end() || it->second.id != id || it->second.camera.dimension != target.first) continue;
            const auto& cells = it->second.candidates;
            const auto c = cells.find(target.second);
            if (c != cells.end() && c->second.visible && c->second.stack.item == gameplay::items::filled_map)
                visit(id, target, site.first, site.second, c->second.stack);
        }
    }
}

std::optional<EntityView::Target> EntityView::resolve(ConnId id, std::int32_t number) const {
    const auto it = observers_.find(slot(id));
    if (it == observers_.end() || it->second.id != id) return std::nullopt;
    const auto& observer = it->second;
    const auto visible = observer.visible.find(number);
    if (visible == observer.visible.end()) return std::nullopt;
    return Target{observer.camera.dimension, visible->second};
}

std::optional<std::int32_t> EntityView::network_id(ConnId id, Target target) const {
    const auto it = observers_.find(slot(id));
    if (it == observers_.end() || it->second.id != id || it->second.camera.dimension != target.first) return std::nullopt;
    const auto& candidates = it->second.candidates;
    const auto entry = candidates.find(target.second);
    if (entry == candidates.end() || !entry->second.visible) return std::nullopt;
    return entry->second.number;
}

std::int32_t EntityView::number_for(Observer& observer, Target target, unsigned parts) {
    if (shared_last_) {
        if (auto known = shared_numbers_.find(target); known != shared_numbers_.end()) return known->second;
        if (shared_last_ >= INT32_MAX - parts) throw std::overflow_error("shared network IDs exhausted");
        const auto root = allocate_shared();
        shared_last_ += parts;
        shared_numbers_.emplace(target, root);
        return root;
    }
    if (observer.next > INT32_MAX - parts) throw std::overflow_error("entity network IDs exhausted");
    const auto root = static_cast<std::int32_t>(observer.next);
    observer.next += parts + 1;
    return root;
}

void EntityView::finish_births(std::vector<BirthUpdate>& updates, net::Outbox& out) {
    for (auto& entry : updates) {
        if (network_id(entry.viewer, entry.target) != entry.number) continue;
        if (entry.hatch) {
            auto& chick = observers_.at(slot(entry.viewer)).candidates.at(entry.target.second);
            if (chick.wound && chick.wound->thrown) {
                chick.wound->hatch_repeat = std::make_unique<protocol::Bytes>(std::move(entry.metadata));
                continue;
            }
        }
        if (!entry.metadata_only) {
            const auto& [dx, dy, dz] = entry.offset;
            out.send(entry.viewer, packet(wire_, "move_entity_pos").varint(entry.number)
                .i16(dx).i16(dy).i16(dz).boolean(entry.grounded).take());
        }
        if (!entry.metadata.empty()) out.send(entry.viewer, entry.metadata);
        if (!entry.attributes.empty()) out.send(entry.viewer, entry.attributes);
    }
}

void EntityView::forget_projectile(Target target) {
    if (!throws_.empty()) throws_.erase(target);
    const auto it = arrow_starts_.find(target);
    if (it == arrow_starts_.end()) return;
    arrow_updates_[it->second % arrow_interval].erase(target);
    arrow_starts_.erase(it);
}

const FarmHead& EntityView::farm_head(Target target, const Entity& e) {
    const auto [it, fresh] = heads_.try_emplace(target);
    auto& head = it->second;
    if (fresh) head.yaw = head.body = head.rested = e.animal().activity.yaw;
    else if (head.tick == e.last_tick) return head;
    constexpr double eye_height = 1.62;
    double nearest = 36.;
    std::optional<Vec3> eyes;
    for (const auto& [_, observer] : observers_) {
        if (observer.camera.dimension != target.first) continue;
        const auto& at = observer.camera.position;
        const double x = at.x - e.position.x, y = at.y - e.position.y, z = at.z - e.position.z, d = x * x + y * y + z * z;
        if (d <= nearest) nearest = d, eyes = Vec3{at.x, at.y + eye_height, at.z};
    }
    const auto& a = e.animal();
    const bool moving = a.leisure.way != gameplay::AnimalLeisure::Way::none || a.food_follow.active || a.activity.waypoint_code;
    head.turn(e, gameplay::entity_eye_height(e).value_or(1.f), eyes ? &*eyes : nullptr, moving);
    return head;
}

EntityView::Track* EntityView::follow(Target target, const Entity& e, bool born) {
    // The turns of each kind, as recorded (seen/cadence). Lit TNT changes
    // its data in every tick and is told with it.
    const unsigned interval = !portal_view_ || !shared_last_ ? 0
        : e.kind == EntityKind::item || e.kind == EntityKind::experience_orb || e.kind == EntityKind::falling_block ? 20
        : e.kind == EntityKind::primed_tnt || e.kind == EntityKind::item_display || e.kind == EntityKind::block_display ||
          e.kind == EntityKind::text_display ? 1
        : e.kind == EntityKind::interaction ? 3 : 0;
    if (!interval) return nullptr;
    Trail::Pose pose{e.position, 0, 0, 0, e.on_ground, e.velocity};
    if (e.kind == EntityKind::item) pose.yaw = std::fmod(e.item().rotation.yaw, 360.f);
    else if (e.exhibition()) {
        pose.yaw = e.exhibit().object.yaw;
        pose.pitch = e.exhibit().object.pitch;
    }
    auto it = tracks_.find(target);
    if (it != tracks_.end() && it->second.identity != e.uuid) it = tracks_.erase(it), it = tracks_.end();
    if (it == tracks_.end())
        it = tracks_.emplace(target, Track{Trail(pose), pose, e.uuid, e.velocity, publication_ - born, publication_, interval}).first;
    auto& track = it->second;
    // Viewers hear of it in the tick in which an item meets the ground, as
    // one at rest does in every fourth (seen/walkers). It had then fallen
    // with 0.12. One that commands move in every tick only reaches 0.04
    // and waits for its turn (seen/cadence).
    constexpr double knock = -0.1;
    if (e.kind == EntityKind::item && pose.grounded && (!track.pose.grounded || (track.pose.speed.y < knock && pose.speed.y == 0)))
        track.urgent = true;
    track.pose = pose;
    if (!track.stirred) stirred_.push_back(target);
    track.stirred = true;
    return &track;
}

// Everyone who sits on a body, in the order that clients are told.
static std::vector<gameplay::BoatSeat> seats_of(const Entity& e) {
    std::vector<gameplay::BoatSeat> out;
    const auto take = [&](const gameplay::BoatSeat& seat) { if (seat.occupied()) out.push_back(seat); };
    if (e.is_vehicle()) std::ranges::for_each(e.vehicle_ride().read().seats, take);
    else if (const auto rider = e.jockey(); rider.value) take({.creature = rider});
    else if (gameplay::detail::mounts::rideable(e.kind))
        for (const auto key : gameplay::detail::mounts::passengers(e)) take({.player = key});
    std::ranges::for_each(e.aboard.read().seats, take);
    return out;
}

EntityView::Turn EntityView::take_turn(const Observer& observer, const Entity& e, unsigned interval, bool urgent, bool born) {
    if (!portal_view_ || !shared_last_) return {};
    const Target target{observer.camera.dimension, e.id};
    auto [it, fresh] = beats_.try_emplace(target);
    auto& beat = it->second;
    if (!fresh && beat.identity != e.uuid) {
        rests_[(beat.start + 1) % rests_.size()].erase(target);
        fresh = true;
    }
    if (fresh) {
        const auto start = publication_ - (born ? first_step : 0);
        beat = {e.uuid, e.position, start, publication_, start, interval};
        rests_[(start + 1) % rests_.size()].insert(target);
    }
    // The number of turns up to an age. They come at 1, 1 + interval, ...
    const auto turns = [&](std::uint64_t age) { return (age + interval - 1) / interval; };
    constexpr std::uint64_t full_after = 400;
    const auto age = publication_ - beat.start;
    Turn turn{.beat = &beat};
    turn.regular = !again_ && age && age % interval == 1 % interval;
    turn.told = turn.regular || urgent;
    turn.rest = turn.regular && age > 1 && age % rests_.size() == 1;
    const auto updates = turns(age) - turns(beat.full - beat.start) + beat.extra;
    if (std::exchange(beat.checked, publication_) != publication_) {
        beat.whole = updates + !turn.regular > full_after;
        if (turn.told && !turn.regular) ++beat.extra;
    }
    turn.full = turn.told && beat.whole;
    const auto wait = [&](std::uint64_t publication) {
        if (beat.waits == publication) return;
        beat.waits = publication;
        waiting_[publication].push_back(target);
    };
    if (!turn.regular) wait(beat.start + turns(age) * interval + 1);
    // A body at rest is looked at every 60 turns only.
    else if (turn.rest && !turn.full) {
        const auto left = (full_after + 1 - updates) * interval;
        if (left < rests_.size()) wait(publication_ + left);
    }
    return turn;
}

void EntityView::told(const Turn& turn, Vec3 at, bool full) {
    if (!turn.beat) return;
    turn.beat->at = at;
    turn.beat->told = publication_;
    if (!full) return;
    turn.beat->full = publication_;
    turn.beat->extra = 0;
}

Vec3 EntityView::known_place(const Turn& turn, Vec3 present) {
    if (!turn.beat) return present;
    if (publication_ - turn.beat->told > turn.beat->interval) told(turn, present, false);
    return turn.beat->at;
}

// Riders are told of their angles only, the client moves them along.
void EntityView::seat(Observer& observer, const Entity& carrier) {
    auto seats = seats_of(carrier);
    const auto known = observer.mounts.find(carrier.id);
    if (seats.empty() && known == observer.mounts.end()) return;
    auto& mount = known == observer.mounts.end() ? observer.mounts[carrier.id] : known->second;
    if (mount.seats == seats) return;
    for (const auto& seat : mount.seats) observer.seated.erase(seat.creature);
    for (const auto& seat : seats)
        if (seat.creature.value) observer.seated.insert(seat.creature);
    mount.seats = std::move(seats);
}

// Moves the body of a viewer who knows it with these angles. A way too short to be told stays open.
protocol::Bytes EntityView::travel(const Turn& turn, Candidate& c, float yaw, float pitch, const Place& now,
                                   Vec3 velocity, bool seated) {
    const auto unit = [](double x) { return std::floor(x * 4096 + 0.5); };
    const auto dx = unit(now.at.x) - unit(c.position.x), dy = unit(now.at.y) - unit(c.position.y);
    const auto dz = unit(now.at.z) - unit(c.position.z);
    const auto fits = [](double d) { return d >= INT16_MIN && d <= INT16_MAX; };
    const bool full = !seated && (turn.full || now.grounded != c.grounded || !fits(dx) || !fits(dy) || !fits(dz));
    const bool moved = !seated && (turn.rest || (turn.beat ? tellable(c.position, now.at) : dx != 0 || dy != 0 || dz != 0));
    c.grounded = now.grounded;
    if (full || moved || seated || !turn.beat) {
        c.position = now.at;
        told(turn, now.at, full);
    }
    if (full) {
        return packet(wire_, "entity_position_sync").varint(c.number)
            .f64(now.at.x).f64(now.at.y).f64(now.at.z).f64(velocity.x).f64(velocity.y).f64(velocity.z)
            .f32(now.yaw).f32(now.pitch).boolean(now.grounded).take();
    }
    const bool turned = packed_angle(now.yaw) != packed_angle(yaw) || packed_angle(now.pitch) != packed_angle(pitch);
    if (!moved && !turned) return {};
    auto w = packet(wire_, !moved ? "move_entity_rot" : turned ? "move_entity_pos_rot" : "move_entity_pos");
    w.varint(c.number);
    if (moved) w.i16(static_cast<std::int16_t>(dx)).i16(static_cast<std::int16_t>(dy)).i16(static_cast<std::int16_t>(dz));
    if (turned) w.angle(now.yaw).angle(now.pitch);
    return w.boolean(now.grounded).take();
}

void EntityView::tell_tracks(net::Outbox& out) {
    std::vector<ConnId> audience;
    std::erase_if(stirred_, [&](Target target) {
        const auto it = tracks_.find(target);
        if (it == tracks_.end()) return true;
        auto& track = it->second;
        // The bundle of the first tick holds the start.
        if (publication_ == track.shown || ((again_ || (publication_ - track.start) % track.interval) && !track.urgent)) return false;
        track.stirred = track.urgent = false;
        const auto viewers = subscribers_.find(target);
        if (viewers == subscribers_.end()) return true;
        audience.clear();
        std::int32_t number{};
        for (const auto peer : viewers->second)
            if (const auto shown = network_id(peer, target)) {
                audience.push_back(peer);
                number = *shown;
            }
        if (audience.empty()) {
            track.trail.restart(track.pose);
            return true;
        }
        if (changed_speed(track.pose.speed, track.told)) {
            out.send(audience, out.share(wire_.entity_motion(number, track.pose.speed)));
            track.told = track.pose.speed;
        }
        track.trail.grow(static_cast<std::uint32_t>(publication_ - track.start));
        const auto update = track.trail.advance(wire_, number, track.pose, 1);
        if (!update.move.empty()) out.send(audience, out.share(update.move));
        return true;
    });
}

template<class Projectile>
void EntityView::display_throw(Observer& observer, Candidate& c, const Entity& e, const Projectile& shot,
                               net::Outbox& out, bool born, std::vector<BirthUpdate>* pending, const Shooter& shooter) {
    const Target target{observer.camera.dimension, e.id};
    throws_.insert(target);
    constexpr bool rocket = std::is_same_v<Projectile, gameplay::FireworkRocketPayload>;
    const auto turn = take_turn(observer, e, 10, false, born);
    if (c.visible) {
        // Nobody is told of the motion of a rocket after its start (seen/throws).
        if (rocket && turn.beat) c.flight->velocity = e.velocity;
        return move_throw(observer.id, c, {e.position, shot.yaw, shot.pitch, e.on_ground}, e.velocity, turn, out);
    }
    const auto viewer = observer.id;
    if (!c.number) c.number = number_for(observer, target);
    auto owner = shooter && shot.owner != PlayerKey{} ? shooter(viewer, shot.owner) : std::nullopt;
    if (e.throwable_caster() != entity::Uuid{})
        owner = projectile_owner(observer, e.throwable_caster(), {}, shooter);
    const auto plain = gameplay::entity_kind_name(e.kind);
    // The original potion projectile was split into two types in 1.21.8.
    const auto type = tables_.entity_type(e.kind == EntityKind::splash && wire_.protocol() == 769 ?
                                          "minecraft:potion" :
                                          e.kind == EntityKind::splash && e.splash().lingering ?
                                          "minecraft:lingering_potion" : plain).value();
    const auto item = tables_.item_id(shot.projectile.empty() ? plain : mapping_.item_name(shot.projectile.item)).value();
    protocol::Bytes data;
    if constexpr (rocket) {
        const auto& stack = shot.projectile;
        data = wire_.firework_metadata(c.number, {item, stack.count, stack.damage, stack.components},
                                       shot.angled, shot.attached ? owner : std::nullopt);
    } else data = wire_.item_metadata(c.number, {item, 1, shot.projectile.damage, shot.projectile.components});
    const auto delimiter = packet(wire_, "bundle_delimiter").take();
    out.send(viewer, delimiter);
    out.send(viewer, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, shot.pitch, shot.yaw,
                                          0, owner.value_or(0), e.velocity));
    out.send(viewer, data);
    if (wire_.protocol() == 769) out.send(viewer, wire_.entity_motion(c.number, e.velocity));
    out.send(viewer, delimiter);
    c.flight = std::make_unique<Flight>(e.velocity, shot.yaw, shot.pitch);
    c.position = e.position;
    c.grounded = e.on_ground;
    observer.visible.emplace(c.number, e.id);
    c.visible = true;
    if (!born) return;
    if (pending) pending->push_back({target, viewer, c.number, c.grounded, std::move(data)});
    else {
        out.send(viewer, vertical_move(wire_, c.number, 0, c.grounded));
        out.send(viewer, data);
    }
}

void EntityView::move_throw(ConnId peer, Candidate& c, const Place& now, Vec3 velocity, const Turn& turn, net::Outbox& out) {
    if (turn.beat && !turn.told) return;
    auto& sent = *c.flight;
    if (changed_speed(velocity, sent.velocity)) {
        out.send(peer, wire_.entity_motion(c.number, velocity));
        sent.velocity = velocity;
    }
    if (auto move = travel(turn, c, sent.yaw, sent.pitch, now, velocity); !move.empty())
        out.send(peer, std::move(move));
    sent.yaw = now.yaw;
    sent.pitch = now.pitch;
}

void EntityView::burst_throw(Target target, net::Outbox& out, std::size_t& staged, std::int8_t status) const {
    if (!throws_.contains(target)) return;
    for (auto peer : subscribers_.at(target)) {
        const auto id = network_id(peer, target);
        if (!id) continue;
        out.send(peer, wire_.entity_event(*id, status));
        if (++staged == 4096) {
            out.flush();
            staged = 0;
        }
    }
}

void EntityView::shot_motion(ConnId viewer, Candidate& c, const Entity& e, float yaw, float pitch,
                             net::Outbox& out) const {
    auto& sent = *c.flight;
    if (changed_speed(e.velocity, sent.velocity)) {
        out.send(viewer, wire_.entity_motion(c.number, e.velocity));
        sent.velocity = e.velocity;
    }
    const auto unit = [](double n) { return std::floor(n * 4096 + .5); };
    const auto dx = unit(e.position.x) - unit(c.position.x);
    const auto dy = unit(e.position.y) - unit(c.position.y);
    const auto dz = unit(e.position.z) - unit(c.position.z);
    const auto fits = [](double n) { return n >= INT16_MIN && n <= INT16_MAX; };
    if (fits(dx) && fits(dy) && fits(dz) && c.grounded == e.on_ground) {
        out.send(viewer, packet(wire_, "move_entity_pos_rot").varint(c.number)
            .i16(static_cast<std::int16_t>(dx)).i16(static_cast<std::int16_t>(dy)).i16(static_cast<std::int16_t>(dz))
            .angle(yaw).angle(pitch).boolean(e.on_ground).take());
    } else {
        out.send(viewer, packet(wire_, "entity_position_sync").varint(c.number)
            .f64(e.position.x).f64(e.position.y).f64(e.position.z)
            .f64(e.velocity.x).f64(e.velocity.y).f64(e.velocity.z)
            .f32(yaw).f32(pitch).boolean(e.on_ground).take());
    }
    c.position = e.position;
    c.grounded = e.on_ground;
}

std::int32_t EntityView::projectile_owner(const Observer& observer, entity::Uuid mob, PlayerKey player,
                                          const Shooter& shooter) {
    if (mob == entity::Uuid{}) return shooter && player != PlayerKey{} ? shooter(observer.id, player).value_or(0) : 0;
    // A retired runtime ID may already be in use. Only resolve a saved
    // launcher UUID among the creatures still visible to this observer.
    for (const auto& [number, id] : observer.visible) {
        const auto& actor = observer.candidates.at(id);
        if (actor.walk && !actor.walk->creeper && actor.walk->identity == mob) return number;
        if (actor.dragon && actor.dragon->identity == mob) return number;
    }
    return 0;
}

void EntityView::display_line(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out,
                              bool born, const Shooter& shooter) {
    const auto viewer = observer.id;
    const Target target{observer.camera.dimension, e.id};
    const auto& line = e.fishing();
    if (!line.valid()) throw std::logic_error("invalid fishing line");
    throws_.insert(target);
    // The spawn carries the caster's network ID. Key 8 carries the
    // hooked target offset by one, independently for every viewer.
    std::optional<std::int32_t> caught;
    if (line.target.value)
        caught = network_id(viewer, {target.first, line.target});
    else if (line.target_player != PlayerKey{} && shooter)
        caught = shooter(viewer, line.target_player);
    const auto id = caught && *caught > 0 && *caught != INT32_MAX ? *caught + 1 : 0;
    const bool biting = line.nibble != 0;
    const bool news = c.visible && (id != c.value || biting != c.flight->biting);
    const auto turn = take_turn(observer, e, bobber_interval, news, born);
    if (!c.visible) {
        if (!c.number) c.number = number_for(observer, target);
        const auto owner = projectile_owner(observer, {}, line.owner, shooter);
        const auto type = tables_.entity_type("minecraft:fishing_bobber").value();
        const auto delimiter = packet(wire_, "bundle_delimiter").take();
        out.send(viewer, delimiter);
        out.send(viewer, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, line.pitch, line.yaw,
                                            0, owner, e.velocity));
        if (id || biting) out.send(viewer, wire_.fishing_metadata(c.number,
            id ? std::optional{id} : std::nullopt, biting ? std::optional{true} : std::nullopt));
        if (wire_.protocol() == 769) out.send(viewer, wire_.entity_motion(c.number, e.velocity));
        out.send(viewer, delimiter);
        if (born) out.send(viewer, vertical_move(wire_, c.number, 0, e.on_ground));
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
        c.flight = std::make_unique<Flight>(e.velocity, line.yaw, line.pitch);
        c.position = e.position;
        c.grounded = e.on_ground;
    } else {
        // A hook attachment or bite follows the movement that caused it.
        move_throw(viewer, c, {e.position, line.yaw, line.pitch, e.on_ground}, e.velocity, turn, out);
        if (news) out.send(viewer, wire_.fishing_metadata(c.number, id != c.value ? std::optional{id} : std::nullopt,
                                                 biting != c.flight->biting ? std::optional{biting} : std::nullopt));
    }
    c.flight->biting = biting;
    c.value = id;
}

void EntityView::display_trident(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out,
                                 bool born, const Shooter& shooter) {
    const auto viewer = observer.id;
    const Target target{observer.camera.dimension, e.id};
    const auto& shot = e.trident();
    const bool burning = !born && shot.fire > 0;
    server::Wire::TridentData data;
    if (!c.visible) {
        if (!c.number) c.number = number_for(observer, target);
        const auto owner = projectile_owner(observer, shot.mob_owner, shot.owner, shooter);
        const auto attributes = gameplay::trident_attributes(shot.projectile, data_);
        if (burning) data.flags = 1;
        if (shot.returning) data.returning = true;
        if (shot.in_ground) data.in_ground = true;
        if (attributes.loyalty) data.loyalty = attributes.loyalty;
        if (attributes.glint) data.glint = true;
        const auto type = tables_.entity_type("minecraft:trident").value();
        out.send(viewer, packet(wire_, "bundle_delimiter").bytes());
        out.send(viewer, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, shot.pitch, shot.yaw,
                                             0, owner, e.velocity));
        if (data.flags || data.returning || data.in_ground || data.loyalty || data.glint)
            out.send(viewer, wire_.trident_metadata(c.number, data));
        if (wire_.protocol() == 769) out.send(viewer, wire_.entity_motion(c.number, e.velocity));
        out.send(viewer, packet(wire_, "bundle_delimiter").bytes());
        c.flight = std::make_unique<Flight>(e.velocity, shot.yaw, shot.pitch);
        auto& sent = *c.flight;
        sent.burning = burning;
        sent.stuck = shot.in_ground;
        sent.returning = shot.returning;
        sent.loyalty = attributes.loyalty;
        sent.glint = attributes.glint;
        c.position = e.position;
        c.grounded = e.on_ground;
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
        if (born && shot.owner == PlayerKey{} && shot.mob_owner == entity::Uuid{}) releases_.push_back({viewer, target, c.number});
        // A newborn has told its first tick already (seen/throws).
        if (const auto start = publication_ - born; arrow_starts_.try_emplace(target, start).second)
            arrow_updates_[start % arrow_interval].insert(target);
        if (born) waiting_[c.flight->born = publication_ + 1].push_back(target);
        return;
    }

    auto& sent = *c.flight;
    if (publication_ < sent.born) return; // what it caught in its first tick is told in the second
    if (sent.burning != burning) data.flags = (burning ? 1 : 0) | (e.extra(gameplay::EntityExtras::glowing) ? 64 : 0);
    if (sent.stuck != shot.in_ground) data.in_ground = shot.in_ground;
    if (sent.returning != shot.returning) data.returning = shot.returning;
    const bool changed = data.flags || data.in_ground || data.returning;
    const auto elapsed = publication_ - arrow_starts_.at(target);
    if (!changed && !rebounds(sent.velocity, e.velocity) && (again_ || !elapsed || elapsed % arrow_interval)) return;
    shot_motion(viewer, c, e, shot.yaw, shot.pitch, out);
    if (changed) out.send(viewer, wire_.trident_metadata(c.number, data));
    sent.burning = burning;
    sent.stuck = shot.in_ground;
    sent.returning = shot.returning;
}

void EntityView::display_arrow(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out, bool born,
                               const Shooter& shooter) {
    const auto viewer = observer.id;
    const auto& arrow = e.arrow();
    const auto& shot = *arrow.shot;
    const Target target{observer.camera.dimension, e.id};
    const bool burning = arrow.fire > 0 && !born;
    if (!c.visible) {
        if (!c.number) c.number = number_for(observer, target);
        const auto owner = projectile_owner(observer, shot.mob_owner(), shot.player_owner(), shooter);
        const auto& round = shot.projectile;
        // Non-arrow stacks loaded by a command keep their pickup item,
        // but the launched entity still uses the ordinary arrow type.
        const bool ordinary = (shot.ownerless || shot.weapon.item == gameplay::items::crossbow) &&
                              round.item != gameplay::items::spectral_arrow;
        const auto type = wire_.arrow_type(ordinary ? 0 : round.item);
        out.send(viewer, packet(wire_, "bundle_delimiter").bytes());
        out.send(viewer, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, shot.pitch, shot.yaw,
                                              0, owner, e.velocity));
        server::Wire::ArrowData data;
        if (burning) data.flags = 1;
        if (shot.critical) data.critical = true;
        if (shot.pierce) data.pierce = shot.pierce;
        if (arrow.in_ground) data.in_ground = true;
        if (!round.empty()) {
            if (const auto effects = server::arrow_effects(wire_.components(), shot.effect_item())) data.color = effects->color;
        }
        if (data.flags || data.critical || data.pierce || data.in_ground || data.color)
            out.send(viewer, wire_.arrow_metadata(c.number, data));
        if (wire_.protocol() == 769) out.send(viewer, wire_.entity_motion(c.number, e.velocity));
        out.send(viewer, packet(wire_, "bundle_delimiter").bytes());
        c.flight = std::make_unique<Flight>(e.velocity, shot.yaw, shot.pitch, burning, shot.critical, arrow.in_ground,
                                            data.color, shot.pierce);
        c.position = e.position;
        c.grounded = e.on_ground;
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
        if (born && (shot.mob || shot.ownerless)) releases_.push_back({viewer, target, c.number});
        // A newborn has told its first tick already (seen/throws).
        if (const auto start = publication_ - born; arrow_starts_.try_emplace(target, start).second)
            arrow_updates_[start % arrow_interval].insert(target);
        if (born) waiting_[c.flight->born = publication_ + 1].push_back(target);
        return;
    }

    auto& sent = *c.flight;
    if (publication_ < sent.born) return; // what it caught in its first tick is told in the second
    server::Wire::ArrowData data;
    if (sent.burning != burning) data.flags = (burning ? 1 : 0) | (e.extra(gameplay::EntityExtras::glowing) ? 64 : 0);
    if (sent.critical != shot.critical) data.critical = shot.critical;
    if (sent.pierce != shot.pierce) data.pierce = shot.pierce;
    if (sent.stuck != arrow.in_ground) data.in_ground = arrow.in_ground;
    const bool changed = data.flags || data.critical || data.pierce || data.in_ground;
    const auto elapsed = publication_ - arrow_starts_.at(target);
    if (!changed && !rebounds(sent.velocity, e.velocity) && (again_ || !elapsed || elapsed % arrow_interval)) return;

    shot_motion(viewer, c, e, shot.yaw, shot.pitch, out);
    if (changed) out.send(viewer, wire_.arrow_metadata(c.number, data));
    if (data.flags && burning) out.send(viewer, wire_.entity_motion(c.number, e.velocity));
    sent.burning = burning;
    sent.critical = shot.critical;
    sent.pierce = shot.pierce;
    sent.stuck = arrow.in_ground;
}

void EntityView::fade_shot(Target target, net::Outbox& out, std::size_t& staged) {
    const auto watchers = subscribers_.find(target);
    if (watchers == subscribers_.end()) return;
    server::Wire::ArrowData clear;
    clear.color = -1;
    for (auto id : watchers->second) {
        const auto number = network_id(id, target);
        if (!number) continue;
        auto& flight = observers_.at(slot(id)).candidates.at(target.second).flight;
        if (!flight || !flight->color) continue;
        // Only send the effect to viewers who saw the original tint.
        out.send(id, wire_.entity_event(*number, 0));
        out.send(id, wire_.arrow_metadata(*number, clear));
        flight->color.reset();
        staged += 2;
        if (staged >= 4096) {
            out.flush();
            staged = 0;
        }
    }
}

void EntityView::finish_shot(Target target, net::Outbox& out) const {
    const auto watchers = subscribers_.find(target);
    if (watchers == subscribers_.end()) return;
    for (const auto id : watchers->second) {
        const auto& c = observers_.at(slot(id)).candidates.at(target.second);
        finish_shot(id, c, out);
    }
}

void EntityView::finish_shot(net::ConnId id, const Candidate& c, net::Outbox& out) const {
    if (!c.visible || !c.flight || std::exchange(c.flight->begun, true)) return;
    // Bow breakage and the shooting sound separate the spawn bundle
    // from this first relative update. Late viewers only get a bundle.
    out.send(id, packet(wire_, "move_entity_pos_rot").varint(c.number).i16(0).i16(0).i16(0)
        .angle(c.flight->yaw).angle(c.flight->pitch).boolean(c.grounded).take());
    if (c.flight->loyalty || c.flight->glint) {
        server::Wire::TridentData data;
        if (c.flight->loyalty) data.loyalty = c.flight->loyalty;
        if (c.flight->glint) data.glint = true;
        out.send(id, wire_.trident_metadata(c.number, data));
    } else if (c.flight->critical || c.flight->pierce || c.flight->color) {
        server::Wire::ArrowData data;
        if (c.flight->critical) data.critical = true;
        if (c.flight->pierce) data.pierce = c.flight->pierce;
        data.color = c.flight->color;
        out.send(id, wire_.arrow_metadata(c.number, data));
    }
}

void EntityView::defer_fire_flag(Target target, contracts::Tick tick, bool previously_burning) {
    // The tracked fire bit belongs to the start of this body turn.
    // Multiple contacts in one turn must retain the original state.
    if (subscribers_.contains(target)) {
        auto [it, fresh] = fire_updates_.try_emplace(target, tick, previously_burning);
        if (!fresh && it->second.tick != tick) it->second = {tick, previously_burning};
    }
}

void EntityView::splash_effect(Target target, contracts::Tick due) {
    // Established viewers see particles on the animal's own turn. A new
    // subscription always receives the complete current state.
    if (subscribers_.contains(target)) splash_updates_[target] = due;
}

void EntityView::Wound::track_effects(const std::vector<gameplay::effects::Effect>& effects, bool fire,
                                     server::Wire::PlayerData& changes, bool glowing) {
    std::uint8_t next_flags = (fire ? 1 : 0) | (glowing ? 64 : 0);
    bool next_ambient = !effects.empty();
    std::vector<gameplay::effects::Particle> visible;
    for (const auto& effect : effects) {
        next_flags |= gameplay::effects::shared_flag(effect.id);
        if (!effect.levels.front().particles) continue;
        visible.push_back(gameplay::effects::particle(effect.id));
        next_ambient &= effect.levels.front().ambient;
    }
    if (flags != next_flags) changes.flags = flags = next_flags;
    if (ambient != next_ambient) changes.ambient = ambient = next_ambient;
    const auto refreshed = std::exchange(refresh_effects, false);
    if (particles != visible || (refreshed && !visible.empty())) {
        particles = visible;
        changes.particles = std::move(visible);
    }
}

namespace {
server::Wire::EquippedData tracked_equipment(const Entity& e, int protocol) {
    const auto& state = e.mob().equipped();
    const auto& p = state.profile;
    server::Wire::EquippedData d;
    d.species = ground_species(e.kind);
    d.young = p.young();
    if (const auto* wild = std::get_if<contracts::wildlife::Data>(&p.data)) {
        // Only the armadillo's state is visible. Its scute and behavior
        // timers can change every tick without changing field 17.
        if (const auto* shell = std::get_if<wildlife::Armadillo>(wild))
            d.wildlife = wildlife::Armadillo{shell->state};
        else d.wildlife = *wild;
    }
    if (const auto* w = std::get_if<contracts::WitherData>(&p.data)) d.invulnerable_ticks = w->invulnerable;
    if (const auto* g = std::get_if<contracts::SnowGolemData>(&p.data)) d.pumpkin = g->pumpkin;
    if (const auto* s = std::get_if<contracts::ShulkerData>(&p.data)) {
        d.face = s->face;
        d.peek = s->peek;
        d.covered = s->covered;
        d.armor_present = std::ranges::find(p.attributes, GearAttribute::armor) != p.attributes.end();
        d.color = s->color;
    }
    if (const auto* f = std::get_if<contracts::PhantomData>(&p.data)) d.phantom_size = f->size;
    if (const auto* c = std::get_if<contracts::CreakingData>(&p.data)) {
        d.heart = c->home;
        d.frozen = c->frozen;
        d.awake = c->active;
        d.crumbling = c->crumbling != 0;
    }
    if (gameplay::raid_actor(e.kind)) {
        d.celebrating = state.celebration != 0;
        d.casting = state.casting;
        d.charging = state.charging;
    }
    if (e.kind == EntityKind::happy_ghast) {
        d.standing_player = state.standing_player;
    }
    if (e.kind == EntityKind::strider) {
        d.saddled = protocol == 769 && !p.at(GearSlot::saddle).empty();
        d.boost = state.boost;
        d.shivering = state.shivering;
    }
    if (const auto* m = std::get_if<MountData>(&p.data)) {
        const bool legacy = protocol == 769 && !p.at(GearSlot::saddle).empty();
        d.flags = (m->tame ? 2 : 0) | (legacy ? 4 : 0) | (m->bred ? 8 : 0) |
                  (m->eating ? 16 : 0) | (state.rear ? 32 : 0) | (state.mouth ? 64 : 0);
        d.variant = m->variant;
        d.chested = gameplay::pack_kind(e.kind) && !p.inventory.empty();
        d.strength = m->strength;
        d.last_pose = m->last_pose;
        d.dashing = state.dash > 0 && state.saddled_jump;
    } else if (const auto* s = std::get_if<StandData>(&p.data)) {
        d.flags = (s->small ? 1 : 0) | (s->arms ? 4 : 0) | (s->no_base ? 8 : 0) | (s->marker ? 16 : 0);
        d.pose = s->pose;
        d.invisible = s->invisible;
    } else if (const auto* y = std::get_if<AllayData>(&p.data)) {
        d.dancing = state.dancing;
        d.can_duplicate = protocol == 769 ? y->can_duplicate : !y->duplication;
    } else if (const auto* n = std::get_if<NetherData>(&p.data)) {
        d.immune = n->immune;
        d.charging = state.charging;
        d.dancing = state.celebration != 0;
    }
    return d;
}
} // namespace

namespace {
using contracts::AttributeKey;
using contracts::AttributeOperation;
bool lists(const Entity& e, AttributeKey key) { return e.saved_attributes().find(key) != nullptr; }

// What the pieces a creature wears add to its armor or its toughness.
void add_worn(const Entity& e, bool toughness, std::vector<contracts::AttributeModifier>& out) {
    if (!e.tick_count) return;
    const auto add = [&](std::string_view id, double amount) {
        out.push_back({std::string("minecraft:").append(id), amount, AttributeOperation::add_value});
    };
    const auto pieces = [&](const auto& gear) {
        for (unsigned i = 2; i < 6; ++i) {
            const auto* part = gameplay::equipment::wearable(gear[i].item);
            if (part && part->wears && part->slot == static_cast<gameplay::equipment::Slot>(i))
                add(gameplay::equipment::armor_modifier(part->slot), toughness ? part->toughness : part->armor);
        }
    };
    if (e.undead_family()) return pieces(e.undead().loadout.get().equipment);
    if (!gameplay::equipped_kind(e.kind)) return;
    const auto& profile = e.mob().equipped().profile;
    if (const auto* shell = std::get_if<contracts::ShulkerData>(&profile.data); shell && shell->covered && !toughness)
        add("covered", 20.);
    pieces(profile.gear);
    if (const float body = gameplay::horse_armor(profile.gear[6].item)) add("armor.body", toughness ? 0. : body);
}

// What its state does to the speed of a creature, apart from effects.
void add_gait(const Entity& e, std::vector<contracts::AttributeModifier>& out) {
    const auto add = [&](std::string_view id, double amount, AttributeOperation operation) {
        out.push_back({std::string("minecraft:").append(id), amount, operation});
    };
    const auto* gear = gameplay::equipped_kind(e.kind) ? &e.mob().equipped() : nullptr;
    if (e.kind == EntityKind::piglin) {
        if (gear->profile.young()) add("baby", double(.2f), AttributeOperation::add_multiplied_base);
    } else if (!gameplay::animal_species(e.kind) && living_view(e).baby) {
        add("baby", .5, AttributeOperation::add_multiplied_base);
    }
    if (e.kind == EntityKind::strider && gear->shivering)
        add("suffocating", -.34f, AttributeOperation::add_multiplied_base);
    if (e.kind == EntityKind::witch && e.mob().witch().drinking()) add("drinking", -.25, AttributeOperation::add_value);
    if (e.kind == EntityKind::enderman && e.mob().enderman.aggressive) add("attacking", .15f, AttributeOperation::add_value);
    if (e.kind == EntityKind::zombified_piglin && e.piglin().angry_speed)
        add("attacking", .05, AttributeOperation::add_value);
}
} // namespace

// The attributes of a creature that has a list of its own: all of them when
// it appears, then each that changed, always whole.
void EntityView::own_attributes(Observer& o, std::int32_t number, const Entity& e, net::Outbox& out, bool appeared) {
    const auto known = o.attributes.find(e.id);
    if (e.saved_attributes().empty() && known == o.attributes.end()) return;
    std::vector<contracts::SavedAttribute> now;
    for (const auto& entry : e.saved_attributes().entries()) {
        if (!contracts::attribute_synced(entry.key) || !contracts::attribute_exists(entry.key, wire_.protocol())) continue;
        auto& told = now.emplace_back(entry);
        if (!told.base) {
            if (entry.key != AttributeKey::max_health) { now.pop_back(); continue; }
            told.base = e.own_health();
        }
        std::erase_if(told.modifiers, [](const auto& m) { return m.derived; });
        if (entry.key == AttributeKey::movement_speed) add_gait(e, told.modifiers);
        for (const auto& effect : e.animal_effects()) {
            if (effect.levels.empty()) continue;
            const auto made = gameplay::attributes::effect_modifier(effect.id, effect.levels.front().amplifier);
            if (made && gameplay::attributes::name(made->attribute) == contracts::attribute_name(entry.key))
                told.modifiers.push_back({std::string("minecraft:").append(made->modifier.id), made->modifier.amount,
                                          made->modifier.operation});
        }
        if (entry.key == AttributeKey::movement_speed && e.contact.frost_modifier) {
            Motion frost;
            frost.frost = static_cast<std::uint8_t>(std::clamp(e.frozen_ticks, 0, gameplay::damage::frozen_max));
            if (const auto m = frost.frost_modifier())
                told.modifiers.push_back({std::string("minecraft:").append(m->id), m->amount, m->operation});
        }
        if (entry.key == AttributeKey::armor || entry.key == AttributeKey::armor_toughness)
            add_worn(e, entry.key == AttributeKey::armor_toughness, told.modifiers);
    }
    static const std::vector<contracts::SavedAttribute> none;
    const auto& before = appeared || known == o.attributes.end() ? none : known->second;
    std::vector<const contracts::SavedAttribute*> changed;
    for (const auto& entry : now) if (std::ranges::find(before, entry) == before.end()) changed.push_back(&entry);
    if (!changed.empty()) {
        auto w = packet(wire_, "update_attributes");
        w.varint(number).varint(static_cast<std::int32_t>(changed.size()));
        for (const auto* entry : changed) {
            // 1.21.4 has no camera distance, so what follows it is one lower.
            const auto key = static_cast<std::int32_t>(entry->key);
            w.varint(wire_.protocol() == 769 && entry->key > AttributeKey::camera_distance ? key - 1 : key)
                .f64(*entry->base).varint(static_cast<std::int32_t>(entry->modifiers.size()));
            for (const auto& m : entry->modifiers) w.string(m.id).f64(m.amount).u8(static_cast<std::uint8_t>(m.operation));
        }
        out.send(o.id, w.take());
    }
    if (now.empty()) o.attributes.erase(e.id);
    else o.attributes[e.id] = std::move(now);
}

void EntityView::equipped_gear(net::ConnId to, int number, Walk& walk, const Entity& e, net::Outbox& out,
                               const server::Wire::EquippedData& data) {
    const bool initial = !walk.equipped;
    if (initial) walk.equipped = std::make_unique<GearDisplay>();
    auto& seen = *walk.equipped;
    const bool shell = e.kind == EntityKind::shulker;
    const bool armor_update = shell && (seen.metadata.covered != data.covered ||
        (!initial && seen.metadata.peek != data.peek) || seen.metadata.armor_present != data.armor_present);
    seen.metadata = data;
    const auto& gear = e.mob().equipped().profile.gear;
    if (!initial && e.kind == EntityKind::wolf && e.mob().hurt_time &&
        seen.slots[6].item == gameplay::items::wolf_armor) {
        const auto& old = seen.slots[6];
        const auto& now = gear[6];
        const bool broken = now.empty() && wildlife::as<wildlife::Wolf>(e.mob().equipped().profile).shell_broken;
        if (broken || (now.item == old.item && now.damage > old.damage)) {
            if (broken) out.send(to, wire_.entity_event(number, 65));
            const auto sound = [&](int id) {
                if (e.mob().silent) return;
                protocol::Writer holder;
                holder.varint(id);
                out.send(to, wire_.consume_sound(holder.bytes(), e.position, 1.f, 1.f,
                    static_cast<std::int64_t>(e.id.value ^ e.tick_count), server::Wire::SoundCategory::neutral));
            };
            const auto crack = [](const ItemStack& stack) {
                if (stack.empty()) return 3;
                const auto hp = gameplay::items::max_damage(stack);
                const auto remaining = std::int64_t{hp - stack.damage} * 16;
                return remaining <= 5LL * hp ? 3 : remaining <= 11LL * hp ? 2 : remaining <= 15LL * hp ? 1 : 0;
            };
            if (crack(old) < crack(now)) sound((wire_.protocol() == 769 ? 1590 : 1631));
            if (!broken) sound((wire_.protocol() == 769 ? 1591 : 1632));
        }
    }
    const bool ready = e.tick_count != 0;
    const bool applied = ready && !walk.gear_active;
    if (!armor_update && !applied && seen.slots == gear) return;
    const unsigned limit = wire_.protocol() == 769 ? 7 : 8;
    std::vector<std::pair<std::uint8_t, server::WireStack>> changes;
    bool armor_changed{};
    for (unsigned i = 0; i < limit; ++i) {
        const auto& piece = gear[i];
        if (piece == seen.slots[i] && (!applied || piece.empty())) continue;
        server::WireStack item;
        if (!piece.empty())
            item = {tables_.item_id(mapping_.item_name(piece.item)).value(), piece.count, piece.damage, piece.components};
        changes.emplace_back(static_cast<std::uint8_t>(i), std::move(item));
        if (i >= 2 && i <= 6) armor_changed = true;
    }
    if (!changes.empty()) out.send(to, wire_.set_equipment(number, changes));
    if (armor_update || (ready && armor_changed)) {
        std::array<const gameplay::equipment::Wearable*, 6> worn{};
        const float body = gameplay::horse_armor(gear[6].item);
        int count = body != 0.f;
        for (unsigned i = 2; i < worn.size(); ++i) {
            const auto* piece = gameplay::equipment::wearable(gear[i].item);
            if (piece && piece->wears && piece->slot == static_cast<gameplay::equipment::Slot>(i)) {
                worn[i] = piece;
                ++count;
            }
        }
        auto w = packet(wire_, "update_attributes");
        const bool only_armor = armor_update && !armor_changed;
        // A list of its own tells the whole attribute.
        const bool own[]{lists(e, AttributeKey::armor), only_armor || lists(e, AttributeKey::armor_toughness)};
        w.varint(number).varint(!own[0] + !own[1]);
        for (int key = 0; key < 2; ++key) {
            if (own[key]) continue;
            const bool covered = !key && data.covered;
            w.varint(key).f64(!key && e.kind == EntityKind::wither ? 4. : 0.).varint(count + covered);
            if (covered) w.string("minecraft:covered").f64(20.).u8(0);
            for (unsigned i = 2; i < worn.size(); ++i) if (const auto* part = worn[i]) {
                const auto name = gameplay::equipment::armor_modifier(part->slot);
                w.string(std::string("minecraft:").append(name)).f64(key == 0 ? part->armor : part->toughness).u8(0);
            }
            if (body) w.string("minecraft:armor.body").f64(key == 0 ? body : 0.).u8(0);
        }
        if (!own[0] || !own[1]) out.send(to, w.take());
    }
    seen.slots = gear;
    walk.gear_active = ready;
}
void EntityView::undead_gear(net::ConnId to, int number, Walk& walk, const Entity& e, net::Outbox& out, bool initial) {
    const auto& current = e.undead().loadout;
    const bool ready = e.tick_count != 0;
    const bool first_turn = ready && !walk.gear_active;
    // The gear is present at birth. The attributes (and a second
    // equipment packet) follow when the first turn applies the pieces.
    if (walk.gear_active == ready && current == walk.gear) return;
    const auto& old = walk.gear.get().equipment;
    const auto& now = current.get().equipment;
    std::vector<std::pair<std::uint8_t, server::WireStack>> changed;
    std::array<const gameplay::equipment::Wearable*, 6> armor{};
    unsigned count{};
    bool refresh{};
    const auto worn = [](const ItemStack& stack, std::size_t i) {
        const auto* part = gameplay::equipment::wearable(stack.item);
        return part && part->wears && part->slot == static_cast<gameplay::equipment::Slot>(i) ? part : nullptr;
    };
    for (unsigned i = 0; i < now.size(); ++i) {
        const auto& piece = now[i];
        if (piece != old[i] || (first_turn && !piece.empty())) {
            server::WireStack item;
            if (!piece.empty())
                item = {tables_.item_id(mapping_.item_name(piece.item)).value(), piece.count, piece.damage, piece.components};
            changed.emplace_back(static_cast<std::uint8_t>(i), std::move(item));
        }
        if (i < 2 || !ready) continue;
        armor[i] = worn(piece, i);
        if (armor[i]) ++count;
        if (armor[i] != (first_turn ? nullptr : worn(old[i], i))) refresh = true;
    }
    if (!changed.empty()) out.send(to, wire_.set_equipment(number, changed));
    if (ready && (refresh || (initial && count))) {
        auto w = packet(wire_, "update_attributes");
        const bool own[]{lists(e, AttributeKey::armor), lists(e, AttributeKey::armor_toughness)};
        w.varint(number).varint(!own[0] + !own[1]);
        for (const auto key : {0, 1}) {
            if (own[key]) continue;
            w.varint(key).f64(key == 0 && e.zombie_family() ? 2. : 0.).varint(count);
            for (unsigned i = 2; i < armor.size(); ++i) if (const auto* part = armor[i]) {
                const auto name = gameplay::equipment::armor_modifier(part->slot);
                w.string(std::string("minecraft:").append(name)).f64(key == 0 ? part->armor : part->toughness).u8(0);
            }
        }
        if (!own[0] || !own[1]) out.send(to, w.take());
    }
    walk.gear = current;
    walk.gear_active = ready;
}

entity::Uuid EntityView::creeper_identity(net::ConnId viewer, Target target) const {
    // The world has retired the source. Its tracker stays live until
    // the explosion and the death notice have both reached the client.
    if (!network_id(viewer, target)) return {};
    const auto& c = observers_.at(slot(viewer)).candidates.at(target.second);
    return c.walk && c.walk->creeper ? c.walk->identity : entity::Uuid{};
}

// Each viewer tracks every visible boss separately. The bar id is
// presentation state, independent of the simulation's UUID allocator.
void EntityView::wither_bar(Observer& observer, const Entity& e, net::Outbox& out) {
    using Wire = server::Wire;
    const auto actor = display_uuid(e);
    const protocol::Uuid key{actor.high ^ 0x7769746865720000ULL, actor.low};
    const auto target = Target{observer.camera.dimension, e.id};
    const auto& m = e.mob();
    const auto timer = std::get<contracts::WitherData>(m.equipped().profile.data).invulnerable;
    const auto progress = std::clamp(timer > 0 ? 1.f - timer / 220.f : m.health / 300.f, 0.f, 1.f);
    auto [it, inserted] = observer.withers.try_emplace(target);
    auto& seen = it->second;
    if (!inserted && seen.key != key) {
        out.send(observer.id, wire_.boss_remove(seen.key));
        inserted = true;
    }
    if (inserted || seen.title != e.animal_name()) {
        const bool modern = wire_.protocol() == 772;
        const auto title = [&] {
            if (e.animal_name().empty()) return command_feedback::entity_name(actor, "wither", modern);
            protocol::Reader r(e.animal_name().added().front().value);
            auto label = protocol::nbt::read_network(r, {.reject_duplicate_keys = true});
            if (!label || r.remaining()) throw std::logic_error("invalid wither name");
            return command_feedback::entity_label(actor, "wither", modern, *label);
        }();
        if (inserted) out.send(observer.id, wire_.boss_add(key, title, progress, Wire::BossColor::purple,
                                                          Wire::BossOverlay::progress, {true, false, false}));
        else out.send(observer.id, wire_.boss_name(key, title));
        seen.key = key;
        seen.title = e.animal_name();
    }
    if (!inserted && seen.progress != progress) out.send(observer.id, wire_.boss_progress(key, progress));
    seen.progress = progress;
}

void EntityView::display_living(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out,
                                    bool born, std::vector<BirthUpdate>* pending,
                                    std::optional<Conversion> conversion, const Shooter& shooter) {
    const auto to = observer.id;
    const auto mob = living_view(e);
    const auto* fish = e.fish_family() ? &e.fish() : nullptr;
    const auto* creeper = e.kind == EntityKind::creeper ? &e.creeper() : nullptr;
    const auto* spider = e.spider_family() ? &e.spider() : nullptr;
    const bool zombie = e.zombie_family();
    // The anger timer and the movement bonus can change on different ticks.
    const auto* ender = e.kind == EntityKind::enderman ? &e.mob().enderman : nullptr;
    const auto* warden = e.kind == EntityKind::warden ? &e.mob().warden.read() : nullptr;
    const auto* breeze = e.kind == EntityKind::breeze ? &e.mob().breeze() : nullptr;
    const std::uint8_t pose = breeze ?
        (breeze->sliding ? 15 : breeze->inhaling ? 17 : (breeze->charging || breeze->recovering) ? 16 :
         (breeze->landing && !breeze->jump_cooldown) ? 6 : 0) : !warden ? 0 :
        warden->action == gameplay::WardenAction::emerge ? 13 :
        warden->action == gameplay::WardenAction::dig ? 14 :
        warden->action == gameplay::WardenAction::roar ? 11 :
        warden->action == gameplay::WardenAction::sniff ? 12 : 0;
    const bool angry = ender ? ender->aggressive : e.kind == EntityKind::zombified_piglin && e.piglin().angry_speed;
    MobSpeed modifiers{mob.baby, angry, c.visible && c.walk->angry_speed != angry};
    modifiers.enderman = ender != nullptr;
    const auto* equipped = gameplay::equipped_kind(e.kind) ? &e.mob().equipped() : nullptr;
    const auto* old_gear = equipped && c.visible && c.walk->equipped ? &c.walk->equipped->metadata : nullptr;
    std::optional<server::Wire::EquippedData> gear;
    bool saved_speed{};
    if (equipped) {
        gear = tracked_equipment(e, wire_.protocol());
        if (e.kind == EntityKind::frog || e.kind == EntityKind::wither || e.kind == EntityKind::guardian || e.kind == EntityKind::elder_guardian) {
            const auto& aim = equipped->aim.read();
            const auto number = [&](const gameplay::AimTarget& target) -> std::int32_t {
                if (!target) return 0;
                if (target.player) return shooter ? shooter(to, target.identity).value_or(0) : 0;
                for (const auto& [n, id] : observer.visible)
                    if (observer.candidates.at(id).identity == target.mob()) return n;
                return 0;
            };
            if (e.kind == EntityKind::frog) {
                const auto& frog = std::get<contracts::wildlife::Frog>(gear->wildlife);
                const auto prey = e.mob().victim;
                if (frog.tongue) gear->tongue_target = number({{prey.high, prey.low}, false});
            } else if (e.kind == EntityKind::wither) {
                for (std::size_t i = 0; i < aim.target.size(); ++i) gear->heads[i] = number(aim.target[i]);
            } else {
                gear->swimming = aim.swimming;
                if (aim.delay[0] && aim.delay[0] <= (e.kind == EntityKind::guardian ? 80 : 60))
                    gear->beam_target = number(aim.target[0]);
            }
        }
        if (old_gear) gear->quad_leash = old_gear->quad_leash;
        const auto& p = equipped->profile;
        modifiers.mount = std::holds_alternative<MountData>(p.data);
        if (e.kind == EntityKind::strider) {
            modifiers.shivering = gear->shivering;
            modifiers.modifier_changed = old_gear && old_gear->shivering != gear->shivering;
        }
        if (gameplay::equine(e.kind)) modifiers.horse = &std::get<MountData>(p.data);
        if (e.kind == EntityKind::piglin) {
            modifiers.piglet = true;
            modifiers.baby = p.young();
            modifiers.modifier_changed = old_gear && old_gear->young != gear->young;
        }
        saved_speed = std::ranges::find(p.attributes, GearAttribute::speed) != p.attributes.end();
    }
    const auto* witch = e.kind == EntityKind::witch ? &e.mob().witch() : nullptr;
    const auto* cat = e.kind == EntityKind::cat ? &e.mob().cat() : nullptr;
    modifiers.drinking = witch && witch->drinking();
    if (witch && c.visible) modifiers.modifier_changed = modifiers.drinking != c.walk->charging;
    if (e.slime_family()) {
        modifiers.size = e.mob().slime.size;
        modifiers.magma = e.kind == EntityKind::magma_cube;
    }
    modifiers = listed(e, modifiers);
    const bool skeleton = e.skeleton_family();
    const bool undead = zombie || skeleton;
    // An imported creature is visible before its first turn. The
    // tracked fire and particles appear only when that turn runs.
    const bool cold = !born && !e.tick_count;
    const Target target{observer.camera.dimension, e.id};
    const auto embedded = embedded_.find(target);
    const auto count = embedded == embedded_.end() ? 0 : embedded->second.count;
    const auto fire = mob.fire;
    const bool inherited = conversion && conversion->burning;
    const bool flash = c.visible && c.walk->flash_on_first_turn && e.tick_count == 1;
    const auto& effects = e.animal_effects();
    const bool glowing = (fish && fish->glowing) || (e.has_ground_body() && e.hostile_mob().glowing) ||
                         (undead && e.undead().glowing);
    if (!c.wound && (count || fire || glowing || inherited || flash || e.frozen_ticks || !effects.empty()))
        c.wound = std::make_unique<Wound>();
    const auto attributes = Motion::read(effects, 0, e.contact.frost_modifier ? e.frozen_ticks : 0);
    const bool renewed = c.wound && std::exchange(c.wound->motion_tick, e.tick_count) != e.tick_count &&
                         attributes.frost;
    const auto previous = c.wound ? std::exchange(c.wound->motion, attributes) : Motion{};
    server::Wire::PlayerData living{};
    if (e.air != (c.visible ? c.air : gameplay::damage::max_air)) living.air = e.air;
    c.air = e.air;
    const std::uint8_t flags = (mob.no_ai ? 1 : 0) | (mob.left_handed ? 2 : 0) | (mob.aggressive ? 4 : 0);
    if (!c.visible && mob.no_gravity) living.no_gravity = true;
    if (e.kind != EntityKind::armor_stand && flags != (c.visible ? c.walk->mob_flags : 0))
        living.mob_flags = flags;
    const std::uint8_t previous_use = c.visible ? c.walk->using_item : 0;
    std::uint8_t using_item{};
    if (e.kind == EntityKind::drowned) {
        using_item = mob.aggressive && e.drowned().loadout.get().equipment[0].item == gameplay::items::trident;
    } else if (skeleton) {
        // Releasing a bow clears the active bit and keeps the hand bit.
        using_item = previous_use & 2;
        if (e.skeleton().draw) {
            const auto& slots = e.skeleton().loadout.get().equipment;
            using_item = slots[0].item == gameplay::items::bow ? 1 : 3;
        }
    }
    if (gear && (e.kind == EntityKind::pillager || e.kind == EntityKind::illusioner)) {
        const auto weapon = e.kind == EntityKind::pillager ? gameplay::items::crossbow : gameplay::items::bow;
        using_item = gear->charging ? (equipped->profile.gear[0].item == weapon ? 1 : 3) : previous_use & 2;
    } else if (gear && gear->charging && e.kind != EntityKind::vex) using_item = 1;
    if (e.kind == EntityKind::wandering_trader && e.mob().equipped().drink) using_item = 1;
    if (using_item != previous_use) living.living = using_item;
    if (fish) {
        if (!c.visible) {
            if (fish->silent) living.silent = true;
            if (fish->from_bucket) living.from_bucket = true;
            if (fish->variant != (e.kind == EntityKind::salmon ? 1 : 0)) living.fish_variant = fish->variant;
        }
        if (e.kind == EntityKind::pufferfish && fish->puff != (c.visible ? c.walk->fish_size : 0))
            living.fish_variant = fish->puff;
    }
    const bool charged = e.fire_mob() && e.mob().airborne().charging();
    if (e.fire_mob() && charged != (c.visible && c.walk->charging)) {
        if (e.kind == EntityKind::blaze) living.blaze_charge = charged;
        else living.ghast_charge = charged;
    }
    if ((breeze || warden) && pose != (c.visible ? c.walk->mob_pose : 0)) living.pose = pose;
    if (warden) {
        if (warden->visible_anger != (c.visible ? c.walk->warden_anger : 0))
            living.warden_anger = warden->visible_anger;
    }
    if (ender) {
        if (ender->carried.raw() != (c.visible ? c.walk->carried : 0U)) {
            if (!falling_blocks_) falling_blocks_.emplace(tables_, mapping_);
            living.carried_block = ender->carried.is_air() ? 0 : falling_blocks_->wire(ender->carried);
        }
        if (ender->stared != (c.visible && c.walk->stared)) living.stared = ender->stared;
        if (angry != (c.visible && c.walk->angry_speed)) living.aggressive = angry;
    }
    if (!c.visible && e.uses_mob_payload()) {
        if (e.mob().silent) living.silent = true;
        if (e.mob().player_created) living.player_created = true;
        if (modifiers.size > 1) living.slime_size = modifiers.size;
    }
    if (spider) {
        if (!c.visible && spider->silent) living.silent = true;
        if (spider->climbing != (c.visible && c.walk->climbing)) living.climbing = spider->climbing;
    }
    if (!c.visible && undead && e.undead().silent) living.silent = true;
    if (creeper) {
        if (!c.visible && creeper->silent) living.silent = true;
        const auto* previous_body = c.visible ? c.walk.get() : nullptr;
        // A manual ignition sets direction to +1 before the AI runs.
        // With no target it returns to -1 and still dirties this index.
        const bool reset = previous_body && e.last_tick != previous_body->tick &&
                           creeper->ignited && !creeper->no_ai && creeper->swell_dir == -1 && mob.health > 0;
        if (reset || creeper->swell_dir != (previous_body ? previous_body->swell_direction : -1))
            living.swell_direction = creeper->swell_dir;
        if (creeper->powered != (previous_body && previous_body->powered)) living.powered = creeper->powered;
        if (creeper->ignited != (previous_body && previous_body->ignited)) living.ignited = creeper->ignited;
    }
    if (!c.visible && mob.baby) living.zombie_baby = true;
    if (mob.converting != (c.visible && c.walk->converting)) {
        if (skeleton) living.skeleton_converting = mob.converting;
        else living.converting = mob.converting;
    }
    const bool sheared = e.kind == EntityKind::bogged && e.skeleton().sheared;
    if (sheared != (c.visible && c.walk->sheared)) living.bogged_sheared = sheared;
    if (!c.visible || c.animal_health != mob.health) {
        if (mob.health == 0) living.pose = 7;
        living.health = mob.health;
    }
    if (c.wound) {
        auto& seen = *c.wound;
        if (seen.frozen != e.frozen_ticks) living.frozen = seen.frozen = e.frozen_ticks;
        if (seen.count != count) living.arrows = seen.count = count;
        const auto pot = fire_updates_.find(target);
        // A fresh arrow can light a body after its turn. A longer
        // fire or another arrow while burning must not clear the flag.
        const bool burning = inherited || flash || (c.visible && pot != fire_updates_.end() ? pot->second.previous :
                             fire == 100 ? bool(seen.flags & 1) : fire != 0);
        // Conversion copies the pig's visible flame immediately. Inherited
        // effects first publish their particles on the new body's own turn.
        if (conversion && e.kind == EntityKind::zombified_piglin)
            seen.track_effects({}, inherited, living);
        else if (cold && glowing)
            seen.track_effects({}, false, living, true);
        else if (!cold && (!c.visible || seen.refresh_effects || (!seen.direct && !splash_updates_.contains(target))))
            seen.track_effects(effects, burning, living, glowing);
    }
    if (witch && modifiers.drinking != (c.visible && c.walk->charging))
        living.witch_drinking = modifiers.drinking;
    if (gear && e.kind == EntityKind::armor_stand &&
        (living.flags || gear->invisible != (old_gear && old_gear->invisible)))
        living.flags = (c.wound ? c.wound->flags : 0) | (gear->invisible ? 32 : 0);
    if (gear && e.kind == EntityKind::camel && mob.health > 0.f &&
        (gear->last_pose < 0) != (old_gear && old_gear->last_pose < 0))
        living.pose = gear->last_pose < 0 ? 10 : 0;
    PetDisplay pet;
    if (cat) {
        const auto& profile = cat->profile;
        pet.owner = profile.owner;
        pet.flags = (pet.owner ? 4 : 0) | (cat->sitting_pose ? 1 : 0);
        pet.motion = cat->sprinting ? 8 : cat->crouching ? 2 : 0;
        pet.collar = profile.collar;
        pet.kitten = profile.age < 0;
        const auto ordinal = static_cast<std::uint8_t>(profile.variant);
        constexpr std::array<std::uint8_t, cat_variants.size()> registry{9, 1, 7, 8, 2, 3, 5, 6, 10, 4, 0};
        pet.variant = wire_.protocol() == 769 ? ordinal : registry[ordinal];
        const auto old = c.visible && c.walk->pet ? *c.walk->pet : PetDisplay{};
        if (pet.owner != old.owner) {
            living.pet_owner.emplace();
            if (pet.owner) *living.pet_owner = protocol::Uuid{pet.owner->hi, pet.owner->lo};
        }
        if (pet.flags != old.flags) living.pet_flags = pet.flags;
        if (pet.variant != old.variant) living.cat_variant = pet.variant;
        if (pet.kitten != old.kitten) living.kitten = pet.kitten;
        if (pet.collar != old.collar) living.collar = pet.collar;
        if (living.flags || pet.motion != old.motion)
            living.flags = (c.wound ? c.wound->flags : 0) | pet.motion;
    }
    VillageDisplay village;
    if (e.village_family()) {
        const auto& v = e.resident();
        const bool patient = e.kind == EntityKind::zombie_villager;
        const auto old = c.visible && c.walk->village ? *c.walk->village : VillageDisplay{};
        village.data = v.profile.data;
        village.data.xp = 0;
        village.child = v.age < 0;
        village.curing = v.curing >= 0;
        village.refusal = v.refusal;
        if (v.sleeping && v.home) village.bed = v.home->position;
        if (village.data != old.data || (!c.visible && wire_.protocol() == 769)) {
            if (patient) living.infected = village.data;
            else living.citizen = village.data;
        }
        if (village.child != old.child) living.child = village.child;
        if (village.curing != old.curing) living.curing = village.curing;
        if (village.refusal != old.refusal) living.refusal = village.refusal;
        if (village.bed != old.bed) {
            living.sleeping_at.emplace();
            if (village.bed) {
                const auto p = *village.bed;
                living.sleeping_at->emplace(p.x, p.y, p.z);
            }
            if (mob.health > 0.f) living.pose = village.bed ? 2 : 0;
        }
    }
    const auto send_resident = [&] {
        if (gear) equipped_gear(to, c.number, *c.walk, e, out, *gear);
        if (e.village_family()) {
            if (!c.walk->village) c.walk->village = std::make_unique<VillageDisplay>();
            *c.walk->village = village;
        }
        if (cat) {
            if (!c.walk->pet) c.walk->pet = std::make_unique<PetDisplay>();
            *c.walk->pet = pet;
        }
        if (!witch) return;
        c.walk->charging = modifiers.drinking;
        // Drinking metadata starts one publication before the bottle appears.
        const auto held = witch->remaining == 32 ? gameplay::WitchDrink::none : witch->drink;
        if (held == c.walk->drink) return;
        server::WireStack item{};
        if (held != gameplay::WitchDrink::none) {
            if (!data_ || !data_->with_potion) return;
            const auto patch = data_->with_potion({}, gameplay::detail::witch_potion(held));
            if (!patch) return;
            item = {tables_.item_id("minecraft:potion").value(), 1, 0, *patch};
        }
        const std::array<std::pair<std::uint8_t, server::WireStack>, 1> hand{{{0, std::move(item)}}};
        out.send(to, wire_.set_equipment(c.number, hand));
        c.walk->drink = held;
    };
    const auto name = update_name(c.name, e.animal_display(), !c.visible);
    const bool gear_changed = gear && (!old_gear || *old_gear != *gear);
    const bool changed = gear_changed || living.air || living.frozen || living.health || living.flags || living.arrows ||
                         living.particles || living.ambient || living.living || living.mob_flags || living.converting ||
                         living.skeleton_converting || living.bogged_sheared || living.fish_variant ||
                         living.carried_block || living.aggressive || living.stared || living.pose || living.warden_anger ||
                         living.blaze_charge || living.ghast_charge ||
                         living.witch_drinking || living.kitten || living.pet_flags || living.pet_owner ||
                         living.cat_variant || living.collar ||
                         living.citizen || living.infected || living.refusal || living.child ||
                         living.curing || living.sleeping_at ||
                         living.swell_direction || living.powered || living.ignited || living.climbing || living.player_created || living.slime_size ||
                         name.text || name.visible;
    Turn turn;
    if (!c.visible) {
        const auto place = known_place(take_turn(observer, e, creature_interval(e.kind), false, born), e.position);
        c.position = place;
        c.grounded = e.on_ground;
        if (!c.number) c.number = number_for(observer, target);
        const auto type = tables_.entity_type(gameplay::entity_kind_name(e.kind)).value();
        const auto delimiter = packet(wire_, "bundle_delimiter").take();
        auto data = wire_.player_data(c.number, living, name.text, name.visible, gear ? &*gear : nullptr, old_gear);
        out.send(to, delimiter);
        out.send(to, wire_.spawn_entity(c.number, display_uuid(e), type, place, mob.pitch, mob.yaw,
                                        mob.head, pose == 13 ? 1 : 0, e.velocity));
        out.send(to, data);
        // A saved speed modifier already exists on load. Otherwise
        // wait for the first turn, including across a paused world.
        const auto speed = mob.speed;
        // Movement speed normally arrives on the converted body's own
        // turn. A baby or an inherited pig speed effect already has a
        // modifier, sent on both the spawn and the first update.
        const bool inherited_speed = e.kind == EntityKind::zombified_piglin && speed_changed(attributes, {});
        const bool defer = conversion ? !mob.baby && !inherited_speed :
                                       !zombie && !saved_speed && !angry && !modifiers.shivering && !modifiers.drinking && !modifiers.size && (born || cold) && !speed_changed(attributes, {});
        c.animal = !defer ? AnimalState::current : born && !conversion ? AnimalState::awaiting_speed : AnimalState::loaded_speed;
        if (defer) {
            if (born && !conversion && !modifiers.own_speed) initial_speeds_.push_back({to, target, c.number, speed});
            if (attributes.jump_boost) send_any(out, to, animal_speed(wire_, c.number, speed, attributes, Motion{}, listed(e)));
        } else send_any(out, to, animal_speed(wire_, c.number, speed, attributes, {}, modifiers));
        c.walk = std::make_unique<Walk>(e.velocity, mob.yaw, mob.head, mob.pitch, e.last_tick);
        c.walk->angry_speed = angry;
        // Protocol 769 shows one extra flash after a pig transforms,
        // even with no stored burn time. Re-tracking starts afresh.
        c.walk->flash_on_first_turn = conversion && e.kind == EntityKind::zombified_piglin && wire_.protocol() == 769;
        if (e.kind == EntityKind::drowned || skeleton || creeper || e.fire_mob() || witch || e.village_family() || equipped)
            c.walk->identity = e.uuid;
        if (undead) undead_gear(to, c.number, *c.walk, e, out, true);
        send_resident();
        out.send(to, delimiter);
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
        if (!fish && cold && wire_.ids().protocol() == 769)
            out.send(to, vertical_move(wire_, c.number, 0, e.on_ground));
        // A zombie repeats both metadata and speed after the initial
        // zero move. A later subscription gets only one bundle.
        if (born) {
            modifiers.repeat = true;
            auto repeat = (zombie || modifiers.size) && !defer ?
                animal_speed(wire_, c.number, speed, attributes, {}, modifiers) : protocol::Bytes{};
            if (pending)
                pending->push_back({target, to, c.number, e.on_ground, std::move(data), false, std::move(repeat), {}, fish != nullptr});
            else {
                if (!fish) out.send(to, vertical_move(wire_, c.number, 0, e.on_ground));
                out.send(to, data);
                if (!repeat.empty()) out.send(to, repeat);
            }
        }
    } else {
        auto& walk = *c.walk;
        if (undead) undead_gear(to, c.number, walk, e, out, false);
        const auto contact = c.wound ? c.wound->melee_velocity : std::nullopt;
        const bool fresh = c.wound && c.wound->fresh;
        const auto speed = contact.value_or(e.velocity);
        // What the gear keeps besides its visible fields changes alone too.
        auto news = changed ? wire_.player_data(c.number, living, name.text, name.visible, gear ? &*gear : nullptr, old_gear)
                            : protocol::Bytes{};
        if (news == packet(wire_, "set_entity_data").varint(c.number).u8(0xff).bytes()) news.clear();
        const bool urgent = !news.empty() || fresh || contact || (c.animal == AnimalState::loaded_speed && e.tick_count) ||
                            previous != attributes || renewed || modifiers.modifier_changed || leaps(c.position, c.grounded, e);
        turn = take_turn(observer, e, creature_interval(e.kind), urgent);
        // Nobody is told of the motion of bats (seen/walkers).
        const bool moved = turn.told && changed_speed(speed, walk.sent) && !(turn.beat && e.kind == EntityKind::bat);
        const auto motion = fresh || moved ? wire_.entity_motion(c.number, speed) : protocol::Bytes{};
        if (moved || (fresh && c.wound->direct)) out.send(to, motion);
        if (turn.told) walk.sent = speed;
        if (!contact && turn.told) {
            auto movement = travel(turn, c, walk.yaw, walk.pitch, {e.position, mob.yaw, mob.pitch, e.on_ground},
                                   e.velocity, observer.seated.contains(e.id));
            if (!movement.empty()) out.send(to, std::move(movement));
        }
        if (!news.empty()) out.send(to, std::move(news));
        if (c.animal == AnimalState::loaded_speed && e.tick_count) {
            send_any(out, to, animal_speed(wire_, c.number, mob.speed, attributes, {}, modifiers));
            c.animal = AnimalState::current;
        } else if (previous != attributes || renewed || modifiers.modifier_changed) {
            send_any(out, to, animal_speed(wire_, c.number, mob.speed, attributes, previous, modifiers));
            if (speed_changed(attributes, previous) || modifiers.modifier_changed) c.animal = AnimalState::current;
        }
        walk.angry_speed = angry;
        send_resident();
        if (fresh) out.send(to, motion);
        // A fall too is told with the motion before and after the wound.
        else if (turn.beat && !contact && mob.health < c.animal_health) out.send(to, wire_.entity_motion(c.number, speed));
        if (c.wound) {
            auto& seen = *c.wound;
            seen.hit = seen.direct = seen.fresh = seen.thrown = false;
            seen.melee_velocity.reset();
            if (!seen.flags && !seen.count && !seen.frozen && effects.empty() && seen.particles.empty() && !seen.ambient)
                c.wound.reset();
        }
        if (contact) {
            walk.mob_flags = flags;
            if (e.kind == EntityKind::pufferfish) walk.fish_size = fish->puff;
            walk.converting = mob.converting;
            walk.using_item = using_item;
            walk.sheared = sheared;
            // The melee impulse precedes the pass that tracks movement
            // and drag from the contact position.
            c.animal_health = mob.health;
            return;
        }
        if (turn.regular) {
            if (packed_angle(mob.head) != packed_angle(walk.head))
                out.send(to, wire_.head_rotation(c.number, mob.head));
            walk.head = mob.head;
        }
        if (turn.told) {
            walk.yaw = mob.yaw;
            walk.pitch = mob.pitch;
        }
        walk.tick = e.last_tick;
    }
    if (creeper) {
        c.walk->creeper = true;
        c.walk->swell_direction = creeper->swell_dir;
        c.walk->powered = creeper->powered;
        c.walk->ignited = creeper->ignited;
    }
    if (e.fire_mob()) c.walk->charging = charged;
    if (breeze || warden) c.walk->mob_pose = pose;
    if (warden) {
        c.walk->warden_anger = warden->visible_anger;
    }
    if (ender) {
        c.walk->carried = ender->carried.raw();
        c.walk->stared = ender->stared;
    }
    if (spider) c.walk->climbing = spider->climbing;
    c.walk->mob_flags = flags;
    if (fish)
        c.walk->fish_size = e.kind == EntityKind::salmon ? static_cast<std::uint8_t>(fish->variant) : fish->puff;
    c.walk->converting = mob.converting;
    c.walk->using_item = using_item;
    c.walk->sheared = sheared;
    c.animal_health = mob.health;
}

namespace {
std::string_view cart_type(gameplay::CartType kind) {
    using enum gameplay::CartType;
    switch (kind) {
    case hopper: return "minecraft:hopper_minecart";
    case chest: return "minecraft:chest_minecart";
    case spawner: return "minecraft:spawner_minecart";
    case furnace: return "minecraft:furnace_minecart";
    case tnt: return "minecraft:tnt_minecart";
    case command: return "minecraft:command_block_minecart";
    case passenger: return "minecraft:minecart";
    }
    throw std::logic_error("unknown cart type");
}
} // namespace

void EntityView::cart_hit(Target target, float damage, net::Outbox& out, std::size_t& staged) {
    const auto peers = subscribers_.find(target);
    if (peers == subscribers_.end()) return;
    for (auto viewer : peers->second) {
        auto& c = observers_.at(slot(viewer)).candidates.at(target.second);
        if (!c.visible || !c.flight) continue;
        auto& state = *c.flight;
        state.cart_reversed = !state.cart_reversed;
        c.value = std::bit_cast<std::int32_t>(damage);
        c.coat = 10;
        out.send(viewer, packet(wire_, "set_entity_data").varint(c.number)
            .u8(8).varint(1).varint(10).u8(9).varint(1).varint(state.cart_reversed ? -1 : 1)
            .u8(10).varint(3).f32(damage).u8(0xff).take());
        out.send(viewer, wire_.entity_motion(c.number, state.velocity));
        if (++staged == 4096) { out.flush(); staged = 0; }
    }
}

// What a summon or an edit gave a kind without such fields of its own.
void EntityView::show_extras(ConnId viewer, Candidate& c, const Entity& e, net::Outbox& out) {
    using gameplay::EntityExtras;
    const auto flags = e.extras.read().flags;
    const auto changed = static_cast<std::uint8_t>(std::exchange(c.extras, flags) ^ flags);
    if (!(changed & ~EntityExtras::invulnerable)) return;
    auto w = packet(wire_, "set_entity_data");
    w.varint(c.number);
    if (changed & EntityExtras::glowing)
        w.u8(0).varint(0).u8(static_cast<std::uint8_t>((c.flight && c.flight->burning ? 1 : 0) | (flags & EntityExtras::glowing ? 64 : 0)));
    if (changed & EntityExtras::silent) w.u8(4).varint(8).boolean(flags & EntityExtras::silent);
    if (changed & EntityExtras::weightless) w.u8(5).varint(8).boolean(flags & EntityExtras::weightless);
    out.send(viewer, w.u8(0xff).take());
}

void EntityView::roll(const Observer& observer, Candidate& c, const Entity& body, const Turn& turn, float yaw, float pitch,
                      net::Outbox& out) {
    auto& sent = *c.flight;
    if (changed_speed(body.velocity, sent.velocity)) {
        out.send(observer.id, wire_.entity_motion(c.number, body.velocity));
        sent.velocity = body.velocity;
    }
    auto move = travel(turn, c, sent.yaw, sent.pitch, {body.position, yaw, pitch, body.on_ground},
                       body.velocity, observer.seated.contains(body.id));
    if (!move.empty()) out.send(observer.id, std::move(move));
    sent.yaw = yaw;
    sent.pitch = pitch;
}

void EntityView::display_boat(Observer& observer, Candidate& c, const Entity& body, net::Outbox& out, bool summoned,
                              std::vector<BirthUpdate>* family) {
    const auto& boat = body.boat();
    const auto& flags = boat.fittings;
    const auto& ride = boat.ride.read();
    const auto viewer = observer.id;
    const bool born = !c.visible;
    if (!c.number) c.number = number_for(observer, {observer.camera.dimension, body.id});
    const auto& load = boat.load;
    const bool news = !born && (c.flight->paddles != ride.paddles || (load ? load->hurt : 0) != c.coat ||
                                (load && load->reversed) != c.flight->cart_reversed ||
                                std::bit_cast<std::int32_t>(load ? load->damage : 0.f) != c.value);
    const auto turn = take_turn(observer, body, 3, news || (!born && leaps(c.position, c.grounded, body)), summoned);
    if (born) {
        c.flight = std::make_unique<Flight>(body.velocity, boat.yaw, flags.pitch);
        c.value = 0;
        c.coat = 0;
        const auto type = tables_.entity_type(gameplay::boat_name(boat)).value();
        out.send(viewer, packet(wire_, "bundle_delimiter").bytes());
        out.send(viewer, wire_.spawn_entity(c.number, display_uuid(body), type, known_place(turn, body.position),
                                            flags.pitch, boat.yaw, 0, 0, body.velocity));
        c.position = known_place(turn, body.position);
        c.grounded = body.on_ground;
        observer.visible.emplace(c.number, body.id);
        c.visible = true;
    } else if (turn.told) roll(observer, c, body, turn, boat.yaw, flags.pitch, out);
    const auto& data = boat.load;
    const auto hurt = data ? data->hurt : std::uint8_t{};
    const auto reversed = data && data->reversed;
    const auto damage = data ? data->damage : 0.f;
    const auto bits = std::bit_cast<std::int32_t>(damage);
    const bool name = born && data && !data->name.empty();
    const auto paddles = ride.paddles;
    const auto changed = c.flight->paddles ^ paddles;
    if (changed || name || hurt != c.coat || reversed != c.flight->cart_reversed || bits != c.value ||
        (born && (flags.glowing || flags.name_visible || flags.silent || flags.no_gravity))) {
        auto w = packet(wire_, "set_entity_data");
        w.varint(c.number);
        if (born && flags.glowing) w.u8(0).varint(0).u8(64);
        if (name) w.u8(2).varint(6).boolean(true).raw(data->name.added().front().value);
        if (born && flags.name_visible) w.u8(3).varint(8).boolean(true);
        if (born && flags.silent) w.u8(4).varint(8).boolean(true);
        if (born && flags.no_gravity) w.u8(5).varint(8).boolean(true);
        if (hurt != c.coat) w.u8(8).varint(1).varint(hurt);
        if (reversed != c.flight->cart_reversed) w.u8(9).varint(1).varint(reversed ? -1 : 1);
        if (bits != c.value) w.u8(10).varint(3).f32(damage);
        if (changed & 1) w.u8(11).varint(8).boolean(paddles & 1);
        if (changed & 2) w.u8(12).varint(8).boolean(paddles & 2);
        out.send(viewer, w.u8(0xff).take());
        c.value = bits;
        c.coat = hurt;
        c.flight->cart_reversed = reversed;
        c.flight->paddles = paddles;
    }
    if (born) {
        if (wire_.protocol() == 769) out.send(viewer, wire_.entity_motion(c.number, body.velocity));
        out.send(viewer, packet(wire_, "bundle_delimiter").bytes());
        // Official servers begin with a move by nothing (seen/walkers).
        if (summoned && turn.beat) {
            if (family) family->push_back({{observer.camera.dimension, body.id}, viewer, c.number, body.on_ground, {}});
            else out.send(viewer, vertical_move(wire_, c.number, 0, body.on_ground));
        }
    }
}

bool EntityView::obstructs_brush(ConnId viewer, const runtime::Engine& engine, Vec3 origin, Vec3 delta) const {
    const auto it = observers_.find(slot(viewer));
    if (it == observers_.end() || it->second.id != viewer) return false;
    const auto& observer = it->second;
    for (const auto& [id, seen] : observer.candidates) {
        if (!seen.visible || std::abs(seen.position.x - origin.x) > 16 ||
            std::abs(seen.position.z - origin.z) > 16 || std::abs(seen.position.y - origin.y) > 16) continue;
        const auto body = engine.entity(observer.camera.dimension, id);
        if (!body || (body->kind != EntityKind::boat && body->kind != EntityKind::minecart &&
                      body->kind != EntityKind::end_crystal && !gameplay::animal::accepts_arrow(*body))) continue;
        if (gameplay::detail::segment_entry(origin, delta, gameplay::detail::entity_box(*body), .1)) return true;
    }
    return false;
}

bool EntityView::holding_lead(ConnId viewer, PlayerKey key) const {
    const auto it = observers_.find(slot(viewer));
    if (it == observers_.end() || it->second.id != viewer || key == PlayerKey{}) return false;
    return std::ranges::any_of(it->second.links, [&](const auto& row) {
        return row.second.holder == entity::Uuid{key.hi, key.lo};
    });
}

std::optional<BlockPos> EntityView::knot(ConnId viewer, std::int32_t number) const {
    const auto it = observers_.find(slot(viewer));
    if (it == observers_.end() || it->second.id != viewer) return {};
    for (const auto& [pos, id] : it->second.knots)
        if (id == number) return pos;
    return {};
}

void EntityView::leashes(Observer& o, net::Outbox& out, const Shooter& player,
                         const Lookup& read) {
    const auto level = o.camera.dimension;
    std::set<BlockPos> retained;
    std::set<EntityId> quad;
    // Reuse the tick's immutable snapshots. Resolve a previously unseen
    // UUID only after this viewer has received every visible spawn.
    std::optional<std::map<entity::Uuid, EntityId>> actors;
    const auto resolve_mob = [&](Link& link) {
        const auto cached = network_id(o.id, {level, link.resolved});
        if (cached && link.resolved.value) {
            const auto& body = read({level, link.resolved});
            if (body && body->uuid == link.holder) return *cached;
        }
        link.resolved = {};
        if (!actors) {
            actors.emplace();
            for (const auto& [_, id] : o.visible) {
                if (const auto& actor = read({level, id}); actor && actor->leash_body())
                    actors->emplace(actor->uuid, id);
            }
        }
        const auto it = actors->find(link.holder);
        if (it == actors->end()) return 0;
        link.resolved = it->second;
        return network_id(o.id, {level, it->second}).value_or(0);
    };
    for (auto it = o.links.begin(); it != o.links.end();) {
        auto& link = it->second;
        const auto body = network_id(o.id, {level, it->first});
        if (!body) {
            it = o.links.erase(it);
            continue;
        }
        int next{};
        if (link.fence) {
            const auto p = *link.fence;
            if (chunks_.watching(o.id, {level, chunk_of(p)})) {
                retained.insert(p);
                auto [node, fresh] = o.knots.try_emplace(p);
                if (fresh) {
                    if (!shared_last_ && o.next > INT32_MAX) throw std::overflow_error("knot network IDs exhausted");
                    node->second = shared_last_ ? allocate_shared() : static_cast<int>(o.next++);
                    // The spawn packet carries the integer anchor. The
                    // client applies the knot's own sub-block offset.
                    const protocol::Uuid uuid{0x436972634b6e6f74ULL,
                        (std::uint64_t{static_cast<std::uint32_t>(level)} << 32) |
                        static_cast<std::uint32_t>(node->second)};
                    out.send(o.id, wire_.spawn_entity(node->second, uuid,
                             tables_.entity_type("minecraft:leash_knot").value(),
                             {double(p.x), double(p.y), double(p.z)}, 0, 0, 0, 0, {}));
                }
                next = node->second;
            }
        } else if (link.holder != entity::Uuid{}) {
            if (player) next = player(o.id, {link.holder.high, link.holder.low}).value_or(0);
            if (!next) {
                next = resolve_mob(link);
                if (next && link.large) {
                    const auto& holder = read({level, link.resolved});
                    if (holder && holder->kind == EntityKind::happy_ghast) quad.insert(link.resolved);
                }
            }
        }
        if (next != link.sent) {
            out.send(o.id, wire_.entity_link(*body, next));
            link.sent = next;
        }
        if (!link.fence && link.holder == entity::Uuid{}) it = o.links.erase(it);
        else ++it;
    }
    for (auto it = o.knots.begin(); it != o.knots.end();) {
        if (retained.contains(it->first)) ++it;
        else {
            out.send(o.id, wire_.remove_entities({it->second}));
            it = o.knots.erase(it);
        }
    }
    const auto set_quad = [&](EntityId target, bool active) {
        const auto it = o.candidates.find(target);
        if (it == o.candidates.end()) return;
        auto& c = it->second;
        if (!c.visible || !c.walk || !c.walk->equipped) return;
        auto& metadata = c.walk->equipped->metadata;
        if (metadata.species != GroundSpecies::happy_ghast || metadata.quad_leash == active) return;
        const auto old = metadata;
        metadata.quad_leash = active;
        out.send(o.id, wire_.player_data(c.number, {}, nullptr, {}, &metadata, &old));
    };
    for (auto id : o.quad) if (!quad.contains(id)) set_quad(id, false);
    for (auto id : quad) set_quad(id, true);
    o.quad = std::move(quad);
}

void EntityView::passengers(Observer& observer, net::Outbox& out, const Shooter& player) const {
    // Passenger identity becomes usable only after both entities are in the
    // observer's roster. A later login or column can complete a pending pair.
    for (auto it = observer.mounts.begin(); it != observer.mounts.end();) {
        auto& mount = it->second;
        const Target hull{observer.camera.dimension, it->first};
        const auto number = network_id(observer.id, hull);
        if (!number) {
            for (const auto& seat : mount.seats) observer.seated.erase(seat.creature);
            it = observer.mounts.erase(it);
            continue;
        }
        std::vector<std::int32_t> riders;
        for (const auto& seat : mount.seats) {
            if (!seat.occupied()) break;
            std::optional<std::int32_t> id;
            if (seat.creature.value) id = network_id(observer.id, {hull.first, seat.creature});
            else if (player) id = player(observer.id, seat.player);
            // Never expose the rear seat as the controller when the driver
            // is outside this viewer's tracking range.
            if (!id) break;
            riders.push_back(*id);
        }
        if (riders != mount.sent) {
            out.send(observer.id, wire_.passengers(*number, riders));
            mount.sent = std::move(riders);
        }
        if (mount.seats.empty() || !mount.seats[0].occupied()) it = observer.mounts.erase(it);
        else ++it;
    }
}

void EntityView::display_cart(Observer& observer, Candidate& c, const Entity& body, net::Outbox& out,
                              std::span<const gameplay::CartStep> path, bool summoned, std::vector<BirthUpdate>* family) {
    const bool interpolated = data_ && data_->minecart_improvements;
    const auto& car = body.minecart();
    const auto& data = car.load;
    const auto viewer = observer.id;
    const Target target{observer.camera.dimension, body.id};
    const bool born = !c.visible;
    if (!c.number) c.number = number_for(observer, target);
    const bool news = !born && ((data ? data->hurt : 0) != c.coat || (data && data->reversed) != c.flight->cart_reversed ||
                                std::bit_cast<std::int32_t>(data ? data->damage : 0.f) != c.value);
    const auto turn = interpolated ? Turn{} : take_turn(observer, body, 3, news || (!born && leaps(c.position, c.grounded, body)), summoned);
    if (born) {
        c.flight = std::make_unique<Flight>(body.velocity, car.yaw, interpolated ? car.pitch : 0.f);
        c.value = 0;
        c.coat = 0;
        out.send(viewer, packet(wire_, "bundle_delimiter").bytes());
        const auto kind = tables_.entity_type(cart_type(data.type())).value();
        out.send(viewer, wire_.spawn_entity(c.number, display_uuid(body), kind, known_place(turn, body.position),
                                            car.pitch, car.yaw, 0, 0, body.velocity));
        c.position = known_place(turn, body.position);
        c.grounded = body.on_ground;
        observer.visible.emplace(c.number, body.id);
        c.visible = true;
    } else if (interpolated) {
        c.grounded = body.on_ground;
    } else if (turn.told) roll(observer, c, body, turn, car.yaw, 0, out);
    const auto hurt = data ? data->hurt : std::uint8_t{};
    const bool reversed = data && data->reversed;
    const auto damage = data ? data->damage : 0.f;
    const auto bits = std::bit_cast<std::int32_t>(damage);
    const bool name = born && data && !data->name.empty();
    const bool lit = data.type() == gameplay::CartType::furnace &&
                     std::get<contracts::FurnaceCart>(data->device).burning;
    const auto& previous = c.flight->program;
    const auto program = data.type() == gameplay::CartType::command
        ? std::get<contracts::CommandCart>(data->device).program : CommandRecord{};
    const bool command = program && (previous ? previous->command != program->command : !program->command.empty());
    const bool output = program && (previous ? previous->output != program->output : !program->output.empty());
    if (name || hurt != c.coat || reversed != c.flight->cart_reversed || bits != c.value ||
        lit != c.flight->cart_lit || command || output) {
        auto w = packet(wire_, "set_entity_data");
        w.varint(c.number);
        if (name) w.u8(2).varint(6).boolean(true).raw(data->name.added().front().value);
        if (hurt != c.coat) w.u8(8).varint(1).varint(hurt);
        if (reversed != c.flight->cart_reversed) w.u8(9).varint(1).varint(reversed ? -1 : 1);
        if (bits != c.value) w.u8(10).varint(3).f32(damage);
        if (lit != c.flight->cart_lit) w.u8(wire_.protocol() == 769 ? 14 : 13).varint(8).boolean(lit);
        if (command) w.u8(wire_.protocol() == 769 ? 14 : 13).varint(4).string(program->command);
        if (output) {
            w.u8(wire_.protocol() == 769 ? 15 : 14).varint(5);
            if (program->output.empty()) protocol::nbt::write_network(w, protocol::nbt::Tag::string(""));
            else if (wire_.protocol() == 772) w.raw(program->output.bytes());
            else {
                protocol::Reader r(program->output.bytes());
                const auto component = protocol::nbt::read_network(r);
                if (!component || r.remaining()) throw std::logic_error("invalid command cart output");
                const auto value = auth::Json::parse(component->text());
                if (!value) throw std::logic_error("invalid command cart text");
                protocol::nbt::write_network(w, server::item_metadata::display_text(*value, wire_.protocol()));
            }
        }
        out.send(viewer, w.u8(0xff).take());
        c.value = bits;
        c.coat = hurt;
        c.flight->cart_reversed = reversed;
        c.flight->cart_lit = lit;
    }
    c.flight->program = program;
    if (born) {
        if (wire_.protocol() == 769) out.send(viewer, wire_.entity_motion(c.number, body.velocity));
        out.send(viewer, packet(wire_, "bundle_delimiter").bytes());
        // Official servers begin with a move by nothing (seen/walkers).
        if (summoned && turn.beat) {
            if (family) family->push_back({target, viewer, c.number, body.on_ground, {}});
            else out.send(viewer, vertical_move(wire_, c.number, 0, body.on_ground));
        }
    }
    if (interpolated) {
        // A new viewer has no position at the start of the tick. Do
        // not play old corners backwards on entry or after a reload.
        const gameplay::CartStep single{body.position, body.velocity, car.yaw, car.pitch, 1.f};
        if (born || path.empty()) {
            if (!born && c.position == body.position && c.flight->velocity == body.velocity &&
                c.flight->yaw == car.yaw && c.flight->pitch == car.pitch) return;
            path = std::span{&single, 1};
        }
        auto w = packet(wire_, "move_minecart_along_track");
        w.varint(c.number).varint(static_cast<std::int32_t>(path.size()));
        for (const auto& s : path)
            w.f64(s.position.x).f64(s.position.y).f64(s.position.z)
             .f64(s.velocity.x).f64(s.velocity.y).f64(s.velocity.z)
             .angle(s.yaw).angle(s.pitch).f32(s.weight);
        out.send(viewer, w.take());
        c.position = body.position;
        c.flight->velocity = body.velocity;
        c.flight->yaw = car.yaw;
        c.flight->pitch = car.pitch;
    }
}

std::optional<std::pair<EntityView::Target, std::uint8_t>>
EntityView::resolve_dragon(ConnId id, std::int32_t number) const {
    if (!portal_view_ || number <= 0) return {};
    const auto it = observers_.find(slot(id));
    if (it == observers_.end() || it->second.id != id) return {};
    const auto& observer = it->second;
    auto root = observer.visible.lower_bound(number);
    if (root == observer.visible.begin() || (root != observer.visible.end() && root->first == number)) return {};
    --root;
    const auto offset = number - root->first;
    if (offset < 1 || offset > 8) return {};
    const auto entry = observer.candidates.find(root->second);
    if (entry == observer.candidates.end() || !entry->second.visible ||
        !entry->second.dragon || entry->second.number != root->first) return {};
    return std::pair{Target{observer.camera.dimension, root->second}, static_cast<std::uint8_t>(offset)};
}

void EntityView::display_dragon(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out,
                                bool born, std::vector<BirthUpdate>* family) {
    const auto& d = e.dragon();
    const auto viewer = observer.id;
    const Target target{observer.camera.dimension, e.id};
    // The client creates the parts itself, at root+1 through root+8.
    // Reserve the whole range on the first allocation, even if this
    // viewer leaves before any other player starts tracking the dragon.
    if (!c.number) c.number = number_for(observer, target, 8);
    const auto* prior = c.visible ? c.dragon.get() : nullptr;
    const bool dying = d.health <= 0 || d.phase == gameplay::DragonPhase::dying;
    const bool phase = d.phase != (prior ? prior->phase : gameplay::DragonPhase::hover);
    const bool hp = d.health != (prior ? c.animal_health : 1.f);
    const bool pose = dying != (prior && prior->dying);
    const bool quiet = d.silent != (prior && prior->silent);
    const bool disabled = d.no_ai != (prior && prior->disabled);
    protocol::Bytes data;
    if (hp || pose || phase || quiet || disabled) {
        auto metadata = packet(wire_, "set_entity_data");
        metadata.varint(c.number);
        if (quiet) metadata.u8(4).varint(8).boolean(d.silent);
        if (pose) metadata.u8(6).varint(21).varint(dying ? 7 : 0);
        if (hp) metadata.u8(9).varint(3).f32(d.health);
        if (disabled) metadata.u8(15).varint(0).u8(d.no_ai);
        if (phase) metadata.u8(16).varint(1).varint(static_cast<int>(d.phase));
        data = metadata.u8(0xff).take();
    }
    if (!prior) {
        const auto type = tables_.entity_type("minecraft:ender_dragon").value();
        const auto delimiter = packet(wire_, "bundle_delimiter").bytes();
        out.send(viewer, delimiter);
        out.send(viewer, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, d.pitch, d.yaw, 0, 0, e.velocity));
        if (!data.empty()) out.send(viewer, data);
        out.send(viewer, delimiter);
        if (born && family) family->push_back({target, viewer, c.number, e.on_ground, std::move(data)});
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
    } else {
        auto delta = travel({}, c, prior->yaw, prior->pitch, {e.position, d.yaw, d.pitch, e.on_ground}, e.velocity);
        if (!delta.empty()) out.send(viewer, std::move(delta));
        if (!data.empty()) out.send(viewer, std::move(data));
        if (changed_speed(e.velocity, prior->velocity)) out.send(viewer, wire_.entity_motion(c.number, e.velocity));
    }
    if (!c.dragon) c.dragon = std::make_unique<DragonImage>();
    *c.dragon = {e.velocity, d.yaw, d.pitch, d.phase, dying, d.silent, d.no_ai, e.uuid};
    c.position = e.position;
    c.grounded = e.on_ground;
    c.animal_health = d.health;
}

void EntityView::display_crystal(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out,
                                 bool born, std::vector<BirthUpdate>* family) {
    const auto& gem = e.crystal();
    const auto viewer = observer.id;
    const Target target{observer.camera.dimension, e.id};
    if (!c.number) c.number = number_for(observer, target);
    const auto* previous = c.visible ? c.crystal.get() : nullptr;
    const bool beam = previous ? previous->beam != gem.beam : gem.beam.has_value();
    const bool bottom = previous ? previous->bottom != gem.bottom : !gem.bottom;
    protocol::Bytes data;
    if (beam || bottom) {
        auto w = packet(wire_, "set_entity_data");
        w.varint(c.number);
        if (beam) {
            w.u8(8).varint(11).boolean(gem.beam.has_value());
            if (gem.beam) w.position({gem.beam->x, gem.beam->y, gem.beam->z});
        }
        if (bottom) w.u8(9).varint(8).boolean(gem.bottom);
        data = w.u8(0xff).take();
    }
    if (!c.visible) {
        const auto type = tables_.entity_type("minecraft:end_crystal").value();
        const auto delimiter = packet(wire_, "bundle_delimiter").bytes();
        out.send(viewer, delimiter);
        out.send(viewer, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, gem.pitch, gem.yaw, 0, 0, e.velocity));
        if (!data.empty()) out.send(viewer, data);
        out.send(viewer, delimiter);
        if (born && family) family->push_back({target, viewer, c.number, e.on_ground, std::move(data)});
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
    } else {
        if (e.position != c.position || e.on_ground != c.grounded || !previous ||
            previous->yaw != gem.yaw || previous->pitch != gem.pitch)
            out.send(viewer, packet(wire_, "entity_position_sync").varint(c.number)
                .f64(e.position.x).f64(e.position.y).f64(e.position.z)
                .f64(e.velocity.x).f64(e.velocity.y).f64(e.velocity.z)
                .f32(gem.yaw).f32(gem.pitch).boolean(e.on_ground).take());
        if (!data.empty()) out.send(viewer, std::move(data));
    }
    if (!c.crystal) c.crystal = std::make_unique<gameplay::CrystalPayload>();
    *c.crystal = gem;
    c.position = e.position;
    c.grounded = e.on_ground;
}

void EntityView::display_fireball(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out,
                                  bool born, std::vector<BirthUpdate>* family, const Shooter& shooter) {
    const auto& flight = e.fireball();
    const auto viewer = observer.id;
    const auto burning = flight.fire > 0 && e.tick_count > 1;
    const auto flags = static_cast<std::uint8_t>((burning ? 1 : 0) | (flight.glowing ? 64 : 0));
    const unsigned interval = e.kind == EntityKind::shulker_bullet ? 3 : 10;
    const auto turn = take_turn(observer, e, interval, c.visible && c.flight->burning != burning, born);
    if (!c.visible) {
        const Target target{observer.camera.dimension, e.id};
        if (!c.number) c.number = number_for(observer, target);
        const auto type = tables_.entity_type(gameplay::entity_kind_name(e.kind)).value();
        const auto owner = flight.owner;
        const auto player = shooter && owner != entity::Uuid{} ? shooter(viewer, {owner.high, owner.low}) : std::nullopt;
        const auto caster = player ? *player : projectile_owner(observer, owner, {}, shooter);
        std::optional<server::WireStack> item;
        if (!flight.item.empty()) {
            const auto id = tables_.item_id(mapping_.item_name(flight.item.item)).value();
            item.emplace(id, 1, flight.item.damage, flight.item.components);
        }
        protocol::Bytes data;
        const bool dangerous = e.kind == EntityKind::wither_skull && flight.power;
        if (flags || flight.silent || flight.no_gravity || item || dangerous)
            data = wire_.fireball_metadata(c.number, flags ? std::optional{flags} : std::nullopt,
                                           flight.silent, flight.no_gravity, item, dangerous);
        const auto delimiter = packet(wire_, "bundle_delimiter").take();
        out.send(viewer, delimiter);
        out.send(viewer, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, flight.pitch,
                                             flight.yaw, 0, caster, e.velocity));
        if (!data.empty()) out.send(viewer, data);
        if (wire_.protocol() == 769) out.send(viewer, wire_.entity_motion(c.number, e.velocity));
        out.send(viewer, delimiter);
        c.flight = std::make_unique<Flight>(e.velocity, flight.yaw, flight.pitch);
        c.position = e.position;
        c.grounded = e.on_ground;
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
        if (born && family) family->push_back({target, viewer, c.number, e.on_ground, std::move(data)});
    } else {
        auto& sent = *c.flight;
        // A bullet has no power of its own.
        if (e.kind != EntityKind::shulker_bullet && (!turn.beat || turn.told) && changed_speed(e.velocity, sent.velocity)) {
            const auto delimiter = packet(wire_, "bundle_delimiter").take();
            out.send(viewer, delimiter);
            out.send(viewer, wire_.entity_motion(c.number, e.velocity));
            out.send(viewer, packet(wire_, "projectile_power").varint(c.number).f64(flight.acceleration).take());
            out.send(viewer, delimiter);
            sent.velocity = e.velocity;
        }
        move_throw(viewer, c, {e.position, flight.yaw, flight.pitch, e.on_ground}, e.velocity, turn, out);
        if (sent.burning != burning)
            out.send(viewer, wire_.fireball_metadata(c.number, flags, false, false, {}));
    }
    c.flight->burning = burning;
}

void EntityView::display_cloud(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out,
                               bool born, std::vector<BirthUpdate>* family) {
    const auto& cloud = e.area_cloud();
    const auto radius = std::bit_cast<std::int32_t>(cloud.radius);
    const bool waiting = cloud.waiting();
    const auto viewer = observer.id;
    if (!c.visible) {
        const Target target{observer.camera.dimension, e.id};
        if (!c.number) c.number = number_for(observer, target);
        gameplay::GameData::ItemEffects levels;
        levels.reserve(cloud.effects.size());
        for (const auto& effect : cloud.effects)
            levels.emplace_back(effect.id, effect.levels.front());
        const auto color = cloud.dragon_breath() ? std::optional<std::int32_t>{} :
                           cloud.lingering() ? std::optional{std::bit_cast<std::int32_t>(cloud.potion.read().color)} :
                           std::optional<std::int32_t>{server::mixed_potion_color(levels)};
        auto metadata = wire_.cloud_metadata(c.number, cloud.radius == 3.f ? std::nullopt : std::optional{cloud.radius},
            waiting ? std::optional{true} : std::nullopt, color, cloud.dragon_breath());
        const auto type = tables_.entity_type("minecraft:area_effect_cloud").value();
        const auto delimiter = packet(wire_, "bundle_delimiter").bytes();
        out.send(viewer, delimiter);
        out.send(viewer, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, 0, 0, 0, 0, {}));
        out.send(viewer, metadata);
        if (wire_.protocol() == 769) out.send(viewer, wire_.entity_motion(c.number, {}));
        out.send(viewer, delimiter);
        // The birth batch sends the first movement and repeated metadata after source removal.
        if (born && family) family->push_back({target, viewer, c.number, false, std::move(metadata)});
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
        c.position = e.position;
    } else if (c.value != radius || c.cloud_waiting != waiting) {
        out.send(viewer, wire_.cloud_metadata(c.number,
            c.value != radius ? std::optional{cloud.radius} : std::nullopt,
            c.cloud_waiting != waiting ? std::optional{waiting} : std::nullopt, {}));
    }
    c.value = radius;
    c.cloud_waiting = waiting;
}

void EntityView::display(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out,
                         bool born, const Vec3* mate, std::vector<BirthUpdate>* family, bool defer_updates,
                         const Shooter& shooter, std::optional<float> offspring_head,
                         std::span<const gameplay::CartStep> path) {
    if (portal_view_) {
        c.identity = e.uuid;
        if (const auto* data = e.leash(); data || observer.links.contains(e.id)) {
            auto& link = observer.links[e.id];
            const auto holder = data ? data->holder : entity::Uuid{};
            if (holder != link.holder) link.resolved = {};
            link.holder = holder;
            link.fence = data && data->fence_age != 102 ? data->fence : std::nullopt;
            link.large = e.quad_leash_body();
        }
        seat(observer, e);
        if (e.kind == EntityKind::wither) {
            display_living(observer, c, e, out, born, family, {}, shooter);
            wither_bar(observer, e, out);
            return;
        }
        if (e.kind == EntityKind::endermite || e.has_ground_body() || e.undead_family() || e.fish_family())
            return display_living(observer, c, e, out, born, family, {}, shooter);
        if (e.kind == EntityKind::minecart)
            return display_cart(observer, c, e, out, path, born, family);
        if (e.kind == EntityKind::boat)
            return display_boat(observer, c, e, out, born, family);
        if (e.kind == EntityKind::end_crystal)
            return display_crystal(observer, c, e, out, born, family);
        if (e.exhibition()) {
            if (e.kind == EntityKind::marker) return;
            const auto viewer = observer.id;
            const auto& d = e.exhibit().object;
            const auto* track = follow({observer.camera.dimension, e.id}, e, born);
            if (c.visible && c.position != e.position) {
                if (!track) out.send(viewer, wire_.entity_position(c.number, e.position, d.yaw, d.pitch, e.on_ground));
                c.position = e.position;
                c.grounded = e.on_ground;
            }
            if (c.visible && c.stack == d.item) return;
            const Target target{observer.camera.dimension,e.id};
            if (!c.number) c.number = number_for(observer,target);
            const auto key = gameplay::exhibit_type(e.kind);
            std::optional<server::WireStack> stack;
            if (!d.item.empty())
                stack.emplace(tables_.item_id(mapping_.item_name(d.item.item)).value(),d.item.count,d.item.damage,d.item.components);
            if (c.visible) {
                // An empty stack explicitly clears field 23.
                Exhibit delta;
                delta.item = d.item;
                if (!stack) stack.emplace();
                out.send(viewer, wire_.exhibit_metadata(c.number, key, delta, stack, 0));
                c.stack = d.item;
                return;
            }
            const auto type = tables_.entity_type(gameplay::entity_kind_name(e.kind)).value();
            int block_id{};
            if (e.kind == EntityKind::block_display && d.state) {
                if (!falling_blocks_) falling_blocks_.emplace(tables_,mapping_);
                block_id = falling_blocks_->wire(gameplay::BlockState::decode(d.state).value());
            }
            auto data = wire_.exhibit_metadata(c.number,key,d,stack,block_id);
            const auto delimiter = packet(wire_,"bundle_delimiter").take();
            out.send(viewer,delimiter);
            out.send(viewer,wire_.spawn_entity(c.number,display_uuid(e),type,track ? track->trail.base() : e.position,
                                               d.pitch,d.yaw,0,0,e.velocity));
            if (!data.empty()) out.send(viewer,data);
            out.send(viewer,delimiter);
            if (born && family) {
                if (wire_.protocol() == 772 && key >= contracts::ExhibitType::item && !d.transform.start)
                    data = wire_.exhibit_metadata(c.number,key,d,stack,block_id,true);
                family->push_back({target,viewer,c.number,e.on_ground,std::move(data)});
            }
            c.visible = true;
            c.position = e.position;
            c.grounded = e.on_ground;
            c.stack = d.item;
            observer.visible.emplace(c.number,e.id);
            return;
        }
        if (e.hanging()) {
            const auto viewer = observer.id;
            const Target target{observer.camera.dimension,e.id};
            const auto& d = e.wall().object;
            const bool art = e.kind == EntityKind::painting;
            const auto face = std::to_underlying(d.face);
            const auto flags = static_cast<std::uint8_t>((e.wall().fire > 0 && e.tick_count > 1 ? 1 : 0) |
                                                        (d.invisible ? 32 : 0) | (d.glowing ? 64 : 0));
            const bool spawn = !c.visible;
            // A filled map can move to another cell without changing its metadata.
            if (!spawn && c.position != e.position)
                out.send(viewer, wire_.entity_position(c.number, e.position, d.yaw(), d.pitch(), e.on_ground));
            else if (!spawn && flags == c.coat && c.stack == d.item && c.value == d.rotation) return;
            if (!c.number) c.number = number_for(observer,target);
            std::optional<server::WireStack> stack;
            if (spawn ? !d.item.empty() : c.stack != d.item) {
                if (d.item.empty()) stack.emplace();
                else stack.emplace(tables_.item_id(mapping_.item_name(d.item.item)).value(), 1,
                                   d.item.damage,d.item.components);
            }
            auto data = wire_.wall_metadata(c.number,
                (spawn ? flags != 0 : flags != c.coat) ? std::optional{flags} : std::nullopt,
                spawn && d.silent,spawn && d.no_gravity,
                spawn && d.face != contracts::Direction::south ? std::optional{face} : std::nullopt,
                spawn && art && d.variant ? std::optional{d.variant} : std::nullopt, std::move(stack),
                !art && (spawn ? d.rotation != 0 : c.value != d.rotation) ? std::optional{d.rotation} : std::nullopt);
            if (spawn) {
                const auto type = tables_.entity_type(gameplay::entity_kind_name(e.kind)).value();
                const auto delimiter = packet(wire_, "bundle_delimiter").take();
                out.send(viewer,delimiter);
                out.send(viewer,wire_.spawn_entity(c.number,display_uuid(e),type,e.position,d.pitch(),d.yaw(),0,face,{}));
                if (!data.empty()) out.send(viewer,data);
                out.send(viewer,delimiter);
                if (born && family) family->push_back({target,viewer,c.number,e.on_ground,std::move(data)});
                observer.visible.emplace(c.number,e.id);
                c.visible = true;
            } else if (!data.empty()) out.send(viewer,data);
            c.position = e.position;
            c.grounded = e.on_ground;
            c.coat = flags;
            if (!art && d.item.item == gameplay::items::filled_map && !d.item.empty())
                frames_.insert_or_assign(target, std::pair{d.cell, d.face});
            else frames_.erase(target);
            c.stack = d.item;
            c.value = d.rotation;
            return;
        }
        const auto stationary = [&](const auto& spawner) {
            const auto viewer = observer.id;
            const auto flags = static_cast<std::uint8_t>((spawner.fire > 0 && e.tick_count > 1 ? 1 : 0) |
                                                         (spawner.glowing ? 64 : 0));
            // Fangs have no item slot. Eyes additionally track motion and rotation.
            const bool flying = e.kind == EntityKind::eye_of_ender;
            const auto turn = flying ? take_turn(observer, e, 4, c.visible && flags != c.coat, born) : Turn{};
            if (flying && c.visible)
                move_throw(viewer, c, {e.position, spawner.yaw, spawner.pitch, e.on_ground}, e.velocity, turn, out);
            if (!c.visible) {
                const Target target{observer.camera.dimension, e.id};
                if (!c.number) c.number = number_for(observer, target);
                const auto type = tables_.entity_type(gameplay::entity_kind_name(e.kind)).value();
                std::optional<server::WireStack> stack;
                if constexpr (requires { spawner.item; }) {
                    if (const auto& item = spawner.item; !item.empty())
                        stack.emplace(tables_.item_id(mapping_.item_name(item.item)).value(), item.count,
                                      item.damage, item.components);
                }
                protocol::Bytes data;
                if (flags || spawner.silent || spawner.no_gravity || stack)
                    data = wire_.fireball_metadata(c.number, flags ? std::optional{flags} : std::nullopt,
                                                   spawner.silent, spawner.no_gravity, stack);
                const auto delimiter = packet(wire_, "bundle_delimiter").take();
                out.send(viewer, delimiter);
                out.send(viewer, wire_.spawn_entity(c.number, display_uuid(e), type, e.position,
                                                    spawner.pitch, spawner.yaw, 0, 0, e.velocity));
                if (!data.empty()) out.send(viewer, data);
                if (flying) {
                    c.flight = std::make_unique<Flight>(e.velocity, spawner.yaw, spawner.pitch);
                    if (wire_.protocol() == 769) out.send(viewer, wire_.entity_motion(c.number, e.velocity));
                }
                out.send(viewer, delimiter);
                if (born && family) family->push_back({target, viewer, c.number, e.on_ground, std::move(data)});
                observer.visible.emplace(c.number, e.id);
                c.visible = true;
            } else if (flags != c.coat) {
                out.send(viewer, wire_.fireball_metadata(c.number, flags, false, false, {}));
            }
            c.position = e.position;
            c.grounded = e.on_ground;
            c.coat = flags;
        };
        if (e.kind == EntityKind::eye_of_ender) return stationary(e.eye());
        if (e.kind == EntityKind::ominous_item_spawner) return stationary(e.ominous_item());
        if (e.kind == EntityKind::evoker_fangs) return stationary(e.fangs());
        if (e.kind == EntityKind::ender_dragon)
            return display_dragon(observer, c, e, out, born, family);
        if (e.directional_projectile())
            return display_fireball(observer, c, e, out, born, family, shooter);
        if (e.kind == EntityKind::area_effect_cloud)
            return display_cloud(observer, c, e, out, born, family);
        if (e.kind == EntityKind::firework_rocket)
            return display_throw(observer, c, e, e.rocket(), out, born, family, shooter);
        if (e.kind == EntityKind::fishing_bobber)
            return display_line(observer, c, e, out, born, shooter);
        if (e.kind == EntityKind::trident)
            return display_trident(observer, c, e, out, born, shooter);
        if (const auto* shot = player_throw(e))
            return display_throw(observer, c, e, *shot, out, born, family, shooter);
    }
    if (portal_view_ && e.kind == EntityKind::arrow && e.arrow().shot)
        return display_arrow(observer, c, e, out, born, shooter);
    const auto to = observer.id;
    const bool spawn = !c.visible;
    // What appears is bundled with its data and, in 1.21.4, its motion.
    const bool bundled = spawn && portal_view_;
    const auto species = gameplay::animal_species(e.kind);
    // The integer injury field can represent several distinct health values.
    // Compare precisely what is sent to observers, including tiny positive HP.
    const auto attributes = portal_view_ && species
        ? Motion::read(e.animal_effects(), e.animal_effect_profile().detached,
                       e.contact.frost_modifier ? e.frozen_ticks : 0) : Motion{};
    const auto health = !species ? 0.f : portal_view_ ? e.animal_health() : animal_defaults(*species).health;
    const bool hurt = !spawn && species && c.animal_health != health;
    const bool notified = c.wound && c.wound->hit;
    const bool direct = notified && c.wound->direct;
    const bool guarded = notified && !c.wound->fresh;
    const bool injured = notified ? !guarded : hurt && health < c.animal_health;
    // A fresh direct strike reports velocity twice around metadata.
    // During protection only an independently changed motion can repeat.
    const bool impulse = direct && !guarded;
    const bool thrown = impulse && c.wound->thrown;
    // A melee impulse is observed before the same turn's gravity and drag.
    // Keep only the current delivery's last direct hit on this tracked body.
    const auto speed = notified && c.wound->melee_velocity ? *c.wound->melee_velocity : e.velocity;
    const bool moved = c.wound && changed_speed(speed, c.wound->sent);
    // For a fixed animal the contact impulse and the result of the
    // first movement step belong to different tracker updates. A NoAI
    // body can lose speed without moving in the earlier protocol.
    const bool contact = notified && c.wound->melee_velocity.has_value();
    const bool displaced = !spawn && portal_view_ && species && c.wound && e.animal().fixed_profile() &&
        (contact || (!notified && !hurt && !e.animal().timers.no_ai &&
                     (moved || c.position != e.position || c.grounded != e.on_ground)));
    AnimalUpdate* impact{};
    const bool lead_motion = (injured && !notified) || impulse || (notified && moved);
    // A periodic arrow effect notifies its damage immediately. During
    // continuous simulation the viewer receives the resulting health
    // and motion at the next update, as it does for a fall. The last
    // step of a frozen clock sends these before returning.
    const bool pulse = notified && !direct && !guarded;
    if (defer_updates && hurt && (pulse || (!notified && injured && e.animal().injury.landed))) {
        animal_updates_.push_back({to, {observer.camera.dimension, e.id}, c.number, {},
                                   wire_.entity_motion(c.number, e.velocity), {}, lead_motion});
        impact = &animal_updates_.back();
    } else if (lead_motion) out.send(to, wire_.entity_motion(c.number, speed));
    if (thrown && c.wound->hatch_repeat) {
        out.send(to, vertical_move(wire_, c.number, 0, c.grounded));
        out.send(to, std::move(*c.wound->hatch_repeat));
        c.wound->hatch_repeat.reset();
    }
    const auto traits = portal_view_ && species ? e.animal_traits() : gameplay::AnimalTraits{};
    const bool walking = portal_view_ && species && e.animal().activity.walking();
    // A newborn is already subject to gravity, even without a navigation target.
    const bool pig = portal_view_ && e.kind == EntityKind::pig;
    const bool moving = walking || (pig && e.animal().pig.read().rider != PlayerKey{}) || (portal_view_ && species &&
                                    e.animal().activity.origin == gameplay::animal::BreedOrigin::born);
    // It looks around unless it has a mate, a rider or fixed angles.
    const bool idle = walking && !mate && !traits.angles() && !e.animal().injury.dead(e.kind) &&
        e.animal().activity.target == entity::Uuid{} && e.animal().pig.read().rider == PlayerKey{};
    // It goes on in every tick, also in those in which nobody is told.
    const auto* looks = idle ? &farm_head({observer.camera.dimension, e.id}, e) : nullptr;
    const float pitch = looks ? looks->pitch : traits.pitch;
    const auto news = [&] {
        if (spawn || !species) return false;
        const auto& state = e.animal();
        const Target actor{observer.camera.dimension, e.id};
        const auto known = embedded_.find(actor);
        const auto count = known == embedded_.end() ? 0 : known->second.count;
        const auto coat = e.kind == EntityKind::sheep ? state.wool_color | (state.sheared ? 0x10 : 0) : 0;
        const auto& label = e.animal_display();
        return hurt || notified || contact || c.value != (state.timers.age < 0) || c.coat != coat || c.air != e.air ||
               (c.wound ? c.wound->frozen != e.frozen_ticks || c.wound->count != count || c.wound->refresh_effects ||
                              c.wound->motion != attributes || fire_updates_.contains(actor)
                        : count || state.timers.arrow_fire || e.frozen_ticks || !e.animal_effects().empty()) ||
               (c.name ? *c.name != label : label.visible || !label.text.empty()) ||
               (pig && (c.stack != state.pig.read().saddle || c.pig_boost != state.pig.read().boost)) ||
               leaps(c.position, c.grounded, e);
    };
    const auto turn = portal_view_ && species ? take_turn(observer, e, 3, news(), born) : Turn{};
    const bool seated = observer.seated.contains(e.id);
    // A body without AI can slow down where it is. Its viewers hear of that
    // before its place (seen/shots).
    const bool slowed = !spawn && species && !moving && turn.told && moved && !lead_motion && !injured && !hurt &&
                        e.animal().timers.no_ai;
    if (slowed) {
        out.send(to, wire_.entity_motion(c.number, e.velocity));
        c.wound->sent = speed;
    }
    bool sent_angles = spawn;
    const auto before = c.position;
    auto reached = e.position; // what the viewer knows in the end
    const auto* track = follow({observer.camera.dimension, e.id}, e, born);
    const auto place = track ? track->trail.base() : spawn ? known_place(turn, e.position) : e.position;
    if (spawn) {
        if (!c.number) {
            const Target target{observer.camera.dimension, e.id};
            // The extra update belongs to the orb's first appearance. A
            // later observer of an already tracked orb only gets its spawn.
            if (!family && e.kind == EntityKind::experience_orb && wire_.orbs_are_entities() && e.orb().experience != 0) {
                const bool tracked = shared_last_ ? shared_numbers_.contains(target)
                    : std::ranges::any_of(subscribers_.at(target), [&](ConnId id) { return network_id(id, target).has_value(); });
                if (!tracked) pending_orb_values_.emplace(target, e.orb().experience);
            }
            c.number = number_for(observer, target);
        }
        if (portal_view_ && e.kind == EntityKind::lightning_bolt) {
            const auto type = tables_.entity_type("minecraft:lightning_bolt").value();
            const auto delimiter = packet(wire_, "bundle_delimiter").bytes();
            out.send(to, delimiter);
            out.send(to, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, 0, e.lightning().yaw, 0, 0, {}));
            if (wire_.protocol() == 769) out.send(to, wire_.entity_motion(c.number, {}));
            out.send(to, delimiter);
            if (family && born) family->push_back({{observer.camera.dimension, e.id}, to, c.number, false, {}});
            c.position = e.position;
            observer.visible.emplace(c.number, e.id);
            c.visible = true;
            return;
        }
        if (family && born && e.kind == EntityKind::item) {
            // Ordered grants send all the birth bundles before their initial
            // movement and metadata repeats. Load and re-track stay ordinary.
            const auto& item = e.item();
            const auto& stack = item.stack;
            const auto type = tables_.item_id(mapping_.item_name(stack.item)).value();
            auto data = send_given_item(wire_, to, {c.number, display_uuid(e), e.position, e.velocity, item.rotation.yaw,
                                                     {type, stack.count, stack.damage, stack.components}}, out);
            family->push_back({{observer.camera.dimension, e.id}, to, c.number, e.on_ground, std::move(data)});
            c.stack = stack;
            c.position = e.position;
            c.grounded = e.on_ground;
            observer.visible.emplace(c.number, e.id);
            c.visible = true;
            return;
        }
        const auto type = tables_.entity_type(gameplay::entity_type_name(e.kind, gameplay::entity_payload(e))).value();
        if (e.kind == EntityKind::experience_orb) {
            if (bundled) out.send(to, packet(wire_, "bundle_delimiter").bytes());
            if (bundled && wire_.orbs_are_entities())
                out.send(to, wire_.spawn_entity(c.number, display_uuid(e), type, place, 0, 0, 0, 0, e.velocity));
            else
                out.send(to, wire_.experience_orb(c.number, display_uuid(e), type, place, e.orb().experience));
            if (bundled && !wire_.orbs_are_entities()) out.send(to, wire_.entity_motion(c.number, e.velocity));
        } else {
            std::int32_t data = 0;
            if (e.kind == EntityKind::falling_block) {
                if (!falling_blocks_) falling_blocks_.emplace(tables_, mapping_);
                data = falling_blocks_->wire(e.falling().carried);
            }
            if (species || bundled) out.send(to, packet(wire_, "bundle_delimiter").bytes());
            if (moving) {
                const auto& brain = e.animal().activity;
                const auto head = traits.angles() ? traits.yaw : looks ? looks->yaw : look_at_mate(brain, e.position, mate, {});
                c.walk = std::make_unique<Walk>(e.velocity, traits.body_yaw(brain.yaw), head, pitch, e.last_tick);
                if (!walking && offspring_head && !traits.angles()) c.walk->head = *offspring_head;
            }
            const bool hatched = portal_view_ && e.kind == EntityKind::chicken && e.animal().hatched;
            const auto yaw = walking ? c.walk->yaw : hatched ? e.animal().activity.yaw
                           : bundled && e.kind == EntityKind::item ? std::fmod(e.item().rotation.yaw, 360.f) : 0.f;
            const auto head = walking ? c.walk->head : offspring_head.value_or(0.f);
            out.send(to, wire_.spawn_entity(c.number, display_uuid(e), type, place, idle ? c.walk->pitch : traits.pitch,
                                            traits.body_yaw(yaw), traits.body_yaw(head), data, e.velocity));
        }
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
    } else if (!turn.told) {
        // Its viewers hear of it on its turn.
    } else if (moving) {
        // Feeding may start an approach on an already visible adult.
        // Keep its existing number and establish a known velocity once.
        const bool starting = !c.walk;
        if (starting) c.walk = std::make_unique<Walk>();
        auto& walk = *c.walk;
        // The first of the two injury packets already carries this velocity.
        const bool changed = starting || changed_speed(e.velocity, walk.sent);
        if (changed && !hurt && !notified) out.send(to, wire_.entity_motion(c.number, e.velocity));
        if (changed || hurt) walk.sent = e.velocity;
        auto motion = travel(turn, c, walk.yaw, walk.pitch,
                             {e.position, traits.body_yaw(e.animal().activity.yaw), pitch, e.on_ground}, e.velocity, seated);
        reached = c.position;
        if (impact) impact->precursor = std::move(motion);
        else if (!motion.empty()) out.send(to, motion);
        const auto& brain = e.animal().activity;
        walk.yaw = traits.body_yaw(brain.yaw);
        walk.pitch = pitch;
        if (!turn.regular) {
            // The head waits for the turn.
        } else if (walking && e.last_tick != walk.tick) {
            if (c.animal == AnimalState::awaiting_speed && !speed_changed(attributes, {})) {
                send_any(out, to, animal_speed(wire_, c.number, animal_defaults(*species).speed, {}, {}, listed(e)));
                c.animal = AnimalState::current;
            }
            const auto head = looks ? looks->yaw : look_at_mate(brain, before, mate, walk.head);
            if (packed_angle(head) != packed_angle(walk.head))
                out.send(to, wire_.head_rotation(c.number, head));
            walk.head = head;
            walk.tick = e.last_tick;
        } else if (!walking && !e.animal().hatched && !traits.angles() && e.last_tick != walk.tick && walk.head) {
            // The initial head offset of an egg child clears on its first turn.
            if (packed_angle(walk.head)) out.send(to, wire_.head_rotation(c.number, 0));
            walk.head = 0;
            walk.tick = e.last_tick;
        }
    } else if (!track && !displaced && !seated &&
               (e.position != c.position || e.on_ground != c.grounded || turn.rest || turn.full)) {
        // Growth may move the feet vertically. Quantize both positions
        // before subtraction, including half units at negative heights.
        const auto unit = [](double y) { return std::floor(y * 4096 + 0.5); };
        const auto dy = species ? unit(e.position.y) - unit(c.position.y) : 0;
        if (species && !turn.full && e.position.x == c.position.x && e.position.z == c.position.z &&
            (!turn.beat || e.on_ground == c.grounded) && dy >= INT16_MIN && dy <= INT16_MAX) {
            const bool silent = turn.beat && !turn.rest && !tellable(c.position, e.position);
            if (silent) reached = c.position;
            else told(turn, e.position, false);
            if (!silent && (dy != 0 || e.on_ground != c.grounded || turn.rest))
                out.send(to, vertical_move(wire_, c.number, static_cast<std::int16_t>(dy), e.on_ground));
        } else if (turn.beat) {
            auto move = travel(turn, c, c.walk ? c.walk->yaw : 0.f, c.walk ? c.walk->pitch : 0.f, {e.position, traits.yaw, traits.pitch, e.on_ground}, e.velocity);
            if (!move.empty()) out.send(to, std::move(move));
            reached = c.position;
            sent_angles = true;
        } else {
            out.send(to, wire_.entity_position(c.number, e.position, traits.yaw, traits.pitch, e.on_ground));
            sent_angles = true;
        }
    }
    // A command can turn a stationary adult, including back to zero.
    // Keep the default orientation implicit until the first turn.
    if (portal_view_ && species && !moving && (spawn || turn.told) && (traits.angles() || c.walk)) {
        if (!c.walk) c.walk = std::make_unique<Walk>();
        auto& walk = *c.walk;
        if (!sent_angles && (packed_angle(traits.yaw) != packed_angle(walk.yaw) ||
                             packed_angle(traits.pitch) != packed_angle(walk.pitch)))
            out.send(to, packet(wire_, "move_entity_rot").varint(c.number)
                             .angle(traits.yaw).angle(traits.pitch).boolean(e.on_ground).take());
        if (!spawn && packed_angle(traits.yaw) != packed_angle(walk.head))
            out.send(to, wire_.head_rotation(c.number, traits.yaw));
        walk.yaw = walk.head = traits.yaw;
        walk.pitch = traits.pitch;
    }
    if (!displaced && (spawn || turn.told)) {
        c.position = spawn && turn.beat ? place : reached;
        c.grounded = e.on_ground;
    }
    if (species) {
        const bool baby = e.animal().timers.age < 0;
        const bool age_changed = c.value != baby;
        const bool sheep = portal_view_ && *species == AnimalSpecies::sheep;
        const std::uint8_t coat = sheep ? e.animal().wool_color | (e.animal().sheared ? 0x10 : 0) : 0;
        std::optional<std::uint8_t> wool;
        if (coat != (spawn ? 0 : c.coat)) wool = coat;
        if (!spawn && !impact && (c.coat & 0x10) && !(coat & 0x10) && e.animal().timers.grazing && defer_updates) {
            // Always send initial metadata to a new viewer. An established
            // viewer gets the new coat in the following publication, before
            // any fresh shearing. The last step of a frozen clock is final.
            animal_updates_.push_back({to, {observer.camera.dimension, e.id}, c.number,
                                 animal_metadata(wire_, c.number, e.animal(), 0, false, false, false, wool)});
            c.coat = coat;
            wool.reset();
        }
        const bool controlled = e.animal().activity.origin == gameplay::animal::BreedOrigin::controlled;
        const float base = controlled ? 0.f : animal_defaults(*species).speed;
        protocol::Bytes frost_speed;
        server::Wire::PlayerData changes{};
        if (portal_view_) {
            if (e.air != (spawn ? gameplay::damage::max_air : c.air)) changes.air = e.air;
            c.air = e.air;
            const auto& state = e.animal();
            const auto& effects = e.animal_effects();
            const auto it = embedded_.find({observer.camera.dimension, e.id});
            const auto count = it == embedded_.end() ? 0 : it->second.count;
            const bool drifting = state.fixed_profile() && (!state.timers.no_ai || traits.held_motion) &&
                                  e.velocity != Vec3{};
            if (!c.wound && (count || state.timers.arrow_fire || e.frozen_ticks || !effects.empty() || drifting))
                c.wound = std::make_unique<Wound>();
            if (c.wound) {
                auto& seen = *c.wound;
                // Attribute changes arrive on the impact step, even when
                // particles wait until the creature's next turn.
                const auto previous = std::exchange(seen.motion, attributes);
                const bool renewed = std::exchange(seen.motion_tick, e.tick_count) != e.tick_count && attributes.frost;
                if (!spawn && (previous != attributes || renewed)) {
                    auto update = animal_speed(wire_, c.number, base, attributes, previous, listed(e));
                    // At full frost the attribute repeats each turn even
                    // though no new frozen count needs to be sent.
                    if (attributes.frost || previous.frost) frost_speed = std::move(update);
                    else send_any(out, to, update);
                    if (speed_changed(attributes, previous)) c.animal = AnimalState::current;
                }
                if (seen.frozen != e.frozen_ticks) changes.frozen = seen.frozen = e.frozen_ticks;
                if (seen.count != count) changes.arrows = seen.count = count;
                // Effects caused by an arrow enter tracked data on the
                // following animal turn. New subscriptions see the live state.
                const Target actor{observer.camera.dimension, e.id};
                if (spawn || seen.refresh_effects || (!direct && !splash_updates_.contains(actor))) {
                    const auto pot = fire_updates_.find(actor);
                    const auto burning = !spawn && pot != fire_updates_.end() ?
                        pot->second.previous : state.timers.arrow_fire != 0;
                    seen.track_effects(effects, burning, changes);
                }
                // A stationary NoAI body can still have a changing velocity.
                // Send it in its turns and before new tracked data (seen/shots).
                // Recovery has no second velocity or damage notification.
                const bool stationary = state.timers.no_ai && !moving && !spawn && !lead_motion && !injured;
                const bool recovery = stationary && defer_updates && hurt && health > c.animal_health;
                const bool refresh = stationary && moved && !slowed && (turn.told || changes.flags || changes.ambient || changes.particles);
                if (recovery) {
                    animal_updates_.push_back({to, {observer.camera.dimension, e.id}, c.number, {}});
                    impact = &animal_updates_.back();
                }
                if (refresh) {
                    auto motion = wire_.entity_motion(c.number, e.velocity);
                    if (recovery) impact->precursor = std::move(motion);
                    else out.send(to, motion);
                }
                if (spawn || lead_motion || injured || refresh) seen.sent = speed;
                seen.melee_velocity.reset();
                seen.hit = seen.fresh = seen.direct = seen.thrown = false;
            }
        }
        protocol::Bytes metadata;
        const auto name = portal_view_ ? update_name(c.name, e.animal_display(), spawn) : NameUpdate{};
        const auto& ride = e.animal().pig.read();
        const bool saddle = pig && (spawn ? !ride.saddle.empty() : c.stack != ride.saddle);
        const bool boost = pig && (spawn ? ride.boost != 0 : c.pig_boost != ride.boost);
        if (pig) {
            c.stack = ride.saddle;
            c.pig_boost = ride.boost;
            if (saddle && wire_.protocol() == 772) {
                server::WireStack item;
                if (!c.stack.empty())
                    item = {tables_.item_id(mapping_.item_name(c.stack.item)).value(), c.stack.count,
                            c.stack.damage, c.stack.components};
                const std::array<std::pair<std::uint8_t, server::WireStack>, 1> slot{{{7, std::move(item)}}};
                out.send(to, wire_.set_equipment(c.number, slot));
            }
        }
        if (spawn || age_changed || hurt || wool || changes.air || changes.frozen || changes.flags || changes.ambient ||
            changes.particles || changes.arrows || name.text || name.visible || boost ||
            (saddle && wire_.protocol() == 769)) {
            c.value = baby;
            c.coat = coat;
            c.animal_health = health;
            const auto fields = [&](NameUpdate display) {
                return animal_metadata(wire_, c.number, e.animal(), health, spawn, age_changed, hurt, wool,
                                       &changes, portal_view_ ? species : std::nullopt,
                                       portal_view_ && e.animal_traits().left_handed, display, saddle, boost);
            };
            metadata = fields(name);
            if (impact) {
                impact->primary = std::move(metadata);
                impact->attributes = std::move(frost_speed);
                return;
            }
            // Only an interaction with a parent delays the label in 769.
            // A baby placed on a block already has it in its first bundle.
            const bool late = spawn && offspring_head && baby && name.text && wire_.protocol() == 769;
            if (late) out.send(to, fields({}));
            else out.send(to, metadata);
            if (injured) out.send(to, wire_.entity_motion(c.number, speed));
        } else if (thrown) {
            // A thrown item delivers both velocity frames even at unchanged
            // health. It has no embedded-arrow or damage metadata to add.
            out.send(to, wire_.entity_motion(c.number, speed));
        }
        if (!frost_speed.empty()) out.send(to, frost_speed);
        if (displaced && !turn.told) return;
        if (displaced) {
            auto& sent = c.wound->sent;
            protocol::Bytes drag;
            if (changed_speed(e.velocity, sent)) {
                drag = wire_.entity_motion(c.number, e.velocity);
                sent = e.velocity;
            }
            const auto yaw = traits.body_yaw(e.animal().activity.yaw);
            auto step = travel(turn, c, yaw, traits.pitch, {e.position, yaw, traits.pitch, e.on_ground}, e.velocity, seated);
            if (step.empty() && drag.empty()) return;
            if (defer_updates) {
                // One delivery owns both frames. A camera leaving its range
                // before the next update must invalidate them together.
                if (step.empty()) step.swap(drag);
                animal_updates_.push_back({to, {observer.camera.dimension, e.id}, c.number,
                                           std::move(step), {}, std::move(drag)});
            } else {
                if (!drag.empty()) out.send(to, drag);
                if (!step.empty()) out.send(to, step);
            }
            return;
        }
        if (!spawn) return;
        // A zero-speed override is already tracked inside the first
        // bundle and sent again with the initial metadata. Default speeds
        // appear on the next tick. Returning viewers see one complete bundle.
        const bool defer = born && !controlled && !speed_changed(attributes, {});
        c.animal = defer ? AnimalState::awaiting_speed : AnimalState::current;
        if (!defer) send_any(out, to, animal_speed(wire_, c.number, base, attributes, {}, listed(e)));
        else if (attributes.jump_boost) send_any(out, to, animal_speed(wire_, c.number, base, attributes, Motion{}, listed(e)));
        out.send(to, packet(wire_, "bundle_delimiter").bytes());
        if (born) {
            if (family) {
                family->push_back({{observer.camera.dimension, e.id}, to, c.number, e.on_ground, std::move(metadata),
                                   e.kind == EntityKind::chicken && e.animal().hatched});
            } else {
                out.send(to, vertical_move(wire_, c.number, 0, e.on_ground));
                out.send(to, metadata);
            }
            if (controlled) send_any(out, to, animal_speed(wire_, c.number, 0, attributes, {}, listed(e)));
            else if (defer && !listed(e).own_speed) initial_speeds_.push_back({to, {observer.camera.dimension, e.id}, c.number, base});
        }
    } else if (e.kind == EntityKind::item && (spawn || c.stack != e.item().stack)) {
        const auto& s = e.item().stack;
        const auto item = tables_.item_id(mapping_.item_name(s.item)).value();
        // A new observer needs the persistent flag. Changes to the stack
        // alone leave the existing client's gravity setting untouched.
        const auto metadata = wire_.item_metadata(c.number, {item, s.count, s.damage, s.components},
                                                   spawn && e.item().no_gravity);
        out.send(to, metadata);
        if (bundled) {
            if (wire_.protocol() == 769) out.send(to, wire_.entity_motion(c.number, e.velocity));
            out.send(to, packet(wire_, "bundle_delimiter").bytes());
            // A retracked item needs the current state only. During
            // creation the first movement carries the same metadata again.
            if (born) {
                out.send(to, vertical_move(wire_, c.number, 0, e.on_ground));
                out.send(to, metadata);
            }
        }
        c.stack = s;
    } else if (e.kind == EntityKind::primed_tnt && (spawn || c.value != e.tnt().fuse)) {
        out.send(to, wire_.tnt_metadata(c.number, e.tnt().fuse));
        if (bundled) {
            if (wire_.protocol() == 769) out.send(to, wire_.entity_motion(c.number, e.velocity));
            out.send(to, packet(wire_, "bundle_delimiter").bytes());
        }
        c.value = e.tnt().fuse;
    } else if (e.kind == EntityKind::experience_orb && wire_.orbs_are_entities() &&
               (spawn ? e.orb().experience != 0 : c.value != e.orb().experience)) {
        out.send(to, wire_.orb_metadata(c.number, e.orb().experience));
        c.value = e.orb().experience;
    }
    if (bundled && e.kind == EntityKind::falling_block) {
        if (wire_.protocol() == 769) out.send(to, wire_.entity_motion(c.number, e.velocity));
        out.send(to, packet(wire_, "bundle_delimiter").bytes());
        if (born && track) {
            if (family) family->push_back({{observer.camera.dimension, e.id}, to, c.number, e.on_ground, {}});
            else out.send(to, vertical_move(wire_, c.number, 0, e.on_ground));
        }
    }
    if (bundled && e.kind == EntityKind::experience_orb) {
        out.send(to, packet(wire_, "bundle_delimiter").bytes());
        if (!family) return;
        protocol::Bytes metadata;
        if (wire_.orbs_are_entities()) metadata = wire_.orb_metadata(c.number, e.orb().experience);
        family->push_back({{observer.camera.dimension, e.id}, to, c.number, e.on_ground, std::move(metadata)});
    }
}

void EntityView::listen(const runtime::Engine& engine, Target target, const Entity& e, net::Outbox& out) {
    const auto known = gaits_.find(target);
    if (known != gaits_.end() && known->second.at() == e.position) return;
    const bool wet = footsteps::wet(e.position, [&](BlockPos at) {
        return engine.block(target.first, at).value_or(gameplay::blocks::air());
    });
    if (known == gaits_.end()) {
        (void)gaits_.emplace(target, footsteps::Gait(e.position, wet)).first->second.land(e);
        return;
    }
    auto turn = known->second.advance(e.position, wet);
    turn.fallen = known->second.land(e);
    if ((turn.entered || turn.due || turn.fallen > 1) && hear_(engine, target.first, e, turn, out)) known->second.stepped(e.kind);
}

void EntityView::publish(const runtime::Engine& engine, net::Outbox& out, const Blocks& blocks,
                         const std::function<void()>& events, bool paused_after_tick, const Shooter& shooter,
                         const FrozenEntities* frozen) {
    again_ = std::exchange(again_next_, false);
    publication_ += !again_;
    auto changes = chunks_.publish(engine, out);
    if (blocks) blocks(changes);
    if (!pending_orb_values_.empty() && published_ != engine.time()) {
        if (published_ && engine.time() == *published_ + 1) {
            for (const auto& [target, value] : pending_orb_values_) {
                const auto audience = subscribers_.find(target);
                if (audience == subscribers_.end()) continue;
                for (auto id : audience->second)
                    if (auto number = network_id(id, target)) out.send(id, wire_.orb_metadata(*number, value));
            }
        }
        pending_orb_values_.clear();
    }
    if (!animal_updates_.empty() && (published_ != engine.time() || paused_after_tick)) {
        for (const auto& update : animal_updates_) {
            if (network_id(update.viewer, update.target) != update.number) continue;
            const auto& camera = observers_.at(slot(update.viewer)).camera;
            const auto current = engine.entity(update.target.first, update.target.second);
            if (!current || !gameplay::animal_species(current->kind) || !in_range(camera, *current) ||
                !chunks_.watching(update.viewer, {camera.dimension, chunk_of(block_of(current->position))})) continue;
            if (update.lead_motion && !update.motion.empty()) out.send(update.viewer, update.motion);
            if (!update.precursor.empty()) out.send(update.viewer, update.precursor);
            out.send(update.viewer, update.primary);
            if (!update.attributes.empty()) out.send(update.viewer, update.attributes);
            if (!update.motion.empty()) out.send(update.viewer, update.motion);
        }
        animal_updates_.clear();
    }
    // Embedded arrows decay on world time. Advance the sparse deadlines
    // before processing new impacts, even if no observer is currently close.
    while (!expiry_.empty() && expiry_.begin()->first <= engine.time()) {
        const auto [time, target] = *expiry_.begin();
        expiry_.erase(expiry_.begin());
        auto& state = embedded_.at(target);
        if (--state.count) {
            state.started = time;
            state.due = time + AvatarView::arrow_lifetime(state.count);
            expiry_.emplace(state.due, target);
        } else embedded_.erase(target);
        if (const auto audience = subscribers_.find(target); audience != subscribers_.end())
            for (auto peer : audience->second) changes.introduced[peer].insert(target.second);
    }
    const bool send_paths = data_ && data_->minecart_improvements && published_ != engine.time();
    const auto due = published_ != engine.time() ? initial_speeds_.size() : 0;
    const bool carry = !animal_updates_.empty();
    if (events) events();
    if (observers_.empty()) {
        transmitters_.reset();
        animal_updates_.clear();
        splash_updates_.clear();
        fire_updates_.clear();
        initial_speeds_.clear();
        published_ = engine.time();
        return;
    }
    std::map<ConnId, std::vector<EntityId>> pending;
    for (const auto& [peer, ids] : changes.introduced)
        pending[peer].assign(ids.begin(), ids.end());
    std::erase_if(fire_updates_, [&](const auto& change) {
        const auto& [target, fire] = change;
        if (fire.tick >= engine.time()) return false;
        if (const auto audience = subscribers_.find(target); audience != subscribers_.end()) {
            for (auto peer : audience->second) pending[peer].push_back(target.second);
        }
        return true;
    });
    std::erase_if(splash_updates_, [&](const auto& change) {
        const auto& [target, due_tick] = change;
        if (due_tick > engine.time()) return false;
        if (const auto audience = subscribers_.find(target); audience != subscribers_.end()) {
            for (auto peer : audience->second) {
                auto& c = observers_.at(slot(peer)).candidates.at(target.second);
                if (!c.visible) continue;
                if (!c.wound) c.wound = std::make_unique<Wound>();
                c.wound->refresh_effects = true;
                pending[peer].push_back(target.second);
            }
        }
        return true;
    });
    if (frozen) {
        for (const auto& [target, birth] : frozen->spawned) {
            const auto column = chunk_of(block_of(birth.position));
            if (const auto shown = changes.delivered.find({target.first, column}); shown != changes.delivered.end())
                for (auto peer : shown->second) pending[peer].push_back(target.second);
        }
        // An entity that crossed into a watched column while paused can
        // have no previous subscribers there. Newly delivered columns also
        // need its current location, even if the baseline lacks it.
        for (const auto& [target, image] : frozen->carts) {
            const auto column = chunk_of(block_of(image.position));
            if (const auto shown = changes.delivered.find({target.first, column}); shown != changes.delivered.end())
                for (auto peer : shown->second) pending[peer].push_back(target.second);
        }
        for (auto target : frozen->changed) {
            if (const auto it = subscribers_.find(target); it != subscribers_.end())
                for (auto peer : it->second) pending[peer].push_back(target.second);
            if (const auto it = frozen->carts.find(target); it != frozen->carts.end())
                for (auto peer : chunks_.watchers({target.first, chunk_of(block_of(it->second.position))}))
                    pending[peer].push_back(target.second);
        }
    }
    // Shooting schedules updates in publication time, including periods
    // when only the cameras advance. A new viewer joins the existing cycle.
    for (auto target : arrow_updates_[publication_ % arrow_interval]) {
        if (again_ || arrow_starts_.at(target) == publication_) continue;
        for (auto viewer : subscribers_.at(target))
            if (network_id(viewer, target)) pending[viewer].push_back(target.second);
    }
    // Bodies whose turn it is, though nothing happens to them now.
    const auto nominate = [&](Target target) {
        const auto audience = subscribers_.find(target);
        if (audience == subscribers_.end() || (!beats_.contains(target) && !arrow_starts_.contains(target))) return;
        for (auto viewer : audience->second)
            if (network_id(viewer, target)) pending[viewer].push_back(target.second);
    };
    if (!again_)
        for (auto target : rests_[publication_ % rests_.size()]) nominate(target);
    while (!waiting_.empty() && waiting_.begin()->first <= publication_) {
        const auto due = waiting_.extract(waiting_.begin()); // must outlive the loop
        for (auto target : due.mapped()) nominate(target);
    }
    for (auto& [_, observer] : observers_) {
        if (!observer.moved && !changes.forgot.contains(observer.id)) continue;
        for (const auto& [id, candidate] : observer.candidates) pending[observer.id].push_back(id);
        if (frozen && observer.moved) {
            for (const auto& [target, birth] : frozen->spawned)
                if (target.first == observer.camera.dimension &&
                    chunks_.watching(observer.id, {target.first, chunk_of(block_of(birth.position))}))
                    pending[observer.id].push_back(target.second);
        }
        observer.moved = false;
    }

    for (auto& [_, observer] : observers_) {
        observer.shown -= std::min(observer.shown, entity_refill);
        // Enough to use up the room of one turn, and little to read again.
        for (int i = 0; i < 64 && !observer.waiting.empty() && observer.shown < entity_components; ++i)
            pending[observer.id].push_back(observer.waiting.extract(observer.waiting.begin()).value());
    }

    // Resolve a changed entity once, including when many cameras move on
    // the same tick. The old and new columns can have disjoint audiences.
    std::map<Target, std::optional<Entity>> snapshots;
    auto read = [&](Target target) -> const std::optional<Entity>& {
        auto [it, fresh] = snapshots.try_emplace(target);
        if (fresh) {
            auto& image = it->second;
            if (frozen && frozen->captured.contains(target)) return image;
            image = engine.entity(target.first, target.second);
            if (frozen && !image) {
                if (const auto birth = frozen->spawned.find(target); birth != frozen->spawned.end()) image = birth->second;
            }
            if (frozen) {
                if (const auto cart = frozen->carts.find(target); cart != frozen->carts.end()) image = cart->second;
            }
            if (frozen && image) {
                if (image->kind == EntityKind::creeper && frozen->ignited.contains(target))
                    image->creeper().ignited = true;
                // A frozen attack advances the victim's visible body while
                // chunk reads still use the last complete world snapshot.
                if (auto entry = frozen->contacts.find(target); entry != frozen->contacts.end()) {
                    const auto& hit = entry->second;
                    image->velocity = hit.velocity;
                    if (image->has_ground_body()) image->hostile_mob().health = hit.health;
                    else if (image->fish_family()) image->fish().health = hit.health;
                    else if (image->undead_family()) image->undead().health = hit.health;
                    else if (image->kind == EntityKind::endermite) image->endermite().health = hit.health;
                    else if (!image->set_animal_health(hit.health, 0))
                        throw std::logic_error("invalid frozen animal health");
                }
            }
            if (frozen && image && image->kind == EntityKind::sheep) {
                if (const auto color = frozen->colors.find(target); color != frozen->colors.end())
                    image->animal().wool_color = color->second;
            }
        }
        return it->second;
    };
    if (published_ != engine.time()) {
        for (auto target : engine.changes().entities) {
            const auto [dimension, id] = target;
            const auto& e = read(target);
            if (transmitters_) update_transmitter(target, e ? &*e : nullptr);
            // An item that a current carries is told of in every tick (seen/walkers).
            if (e && e->kind == EntityKind::item && e->velocity != Vec3{})
                if (const auto track = tracks_.find(target); track != tracks_.end()) {
                    const auto cell = engine.block(dimension, block_of(e->position));
                    if (cell && gameplay::fluid_ticks::target(*cell) == gameplay::fluid_ticks::flowing_water) track->second.urgent = true;
                }
            // A viewer present on both sides of a move needs just one update.
            const auto prior = subscribers_.find(target);
            const std::set<ConnId> empty;
            const auto& before = prior == subscribers_.end() ? empty : prior->second;
            const auto& after = e ? chunks_.audience({dimension, chunk_of(block_of(e->position))}) : empty;
            if (!e) gaits_.erase(target);
            else if (hear_ && !after.empty() && footsteps::moving(*e)) listen(engine, target, *e, out);
            auto it = before.begin();
            for (auto peer : after) {
                while (it != before.end() && *it < peer) pending[*it++].push_back(id);
                if (it != before.end() && *it == peer) ++it;
                pending[peer].push_back(id);
            }
            while (it != before.end()) pending[*it++].push_back(id);
        }
        published_ = engine.time();
    }

    for (auto& [peer, ids] : pending) {
        // The change feed is ordered already, but introductions, movement
        // and timers can nominate the same entity and arrive out of order.
        if (!std::ranges::is_sorted(ids)) std::ranges::sort(ids);
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        auto& observer = observers_.at(slot(peer));
        const auto level = observer.camera.dimension;
        std::vector<std::int32_t> removed;
        std::vector<const Entity*> shown;
        for (auto id : ids) {
            const Target target{level, id};
            const auto& e = read(target);
            const bool watched = e && !e->returns && chunks_.watching(peer, {level, chunk_of(block_of(e->position))});
            auto& candidates = observer.candidates;
            const auto [it, added] = watched ? candidates.try_emplace(id) : std::pair{candidates.find(id), false};
            if (it == candidates.end()) continue;
            if (added) subscribers_[target].insert(peer);
            auto& c = it->second;
            if (watched) {
                bool visible = in_range(observer.camera, *e);
                if (observer.held_item_distance && e->kind == EntityKind::item) {
                    if (!added && c.position.x == e->position.x && c.position.z == e->position.z) {
                        visible = c.visible;
                    } else if (added && visible && observer.held_item_distance < observer.camera.view_distance) {
                        // A newly sent column can reintroduce old items. Keep
                        // their previous limit until movement. Ordered births
                        // were already announced using the new preference.
                        const auto sent = changes.delivered.find({level, chunk_of(block_of(e->position))});
                        if (sent != changes.delivered.end() && sent->second.contains(peer)) {
                            auto camera = observer.camera;
                            camera.view_distance = observer.held_item_distance;
                            visible = in_range(camera, *e);
                        }
                    }
                }
                if (visible) {
                    shown.push_back(&*e);
                    continue;
                }
                // Remember the position even when this item was never shown.
                if (e->kind == EntityKind::item) c.position = e->position;
            }
            if (c.visible) {
                // These animals leave the tracker one at a time. Preserve
                // the existing batches for all unrelated entity kinds.
                if (c.animal == AnimalState::none) removed.push_back(c.number);
                else out.send(peer, wire_.remove_entities({c.number}));
                observer.visible.erase(c.number);
                c.visible = false;
                c.walk.reset();
                c.wound.reset();
                c.flight.reset();
            }
            if (!watched) {
                unsubscribe(peer, target);
                candidates.erase(it);
            }
        }
        // Retire old references before announcing new identities. A live
        // candidate leaving distance alone keeps its number for re-entry.
        if (!removed.empty()) out.send(peer, wire_.remove_entities(removed));
        // Both partners advance a love timer and therefore appear in the
        // same change feed. A new viewer also gets the visible snapshots.
        // Never read a new column or resolve a hidden target for a look.
        std::map<std::pair<EntityKind, entity::Uuid>, Vec3> mates;
        // A target and a walking animal need not belong to the same pair.
        bool walking = false, courting = false;
        if (portal_view_) {
            // Who sits down in this tick does not move by itself any more.
            for (const auto* e : shown) seat(observer, *e);
            for (const auto* e : shown) {
                if (!gameplay::animal_species(e->kind)) continue;
                const auto& activity = e->animal().activity;
                walking |= activity.walking();
                courting |= activity.target != entity::Uuid{};
                if (walking && courting) break;
            }
        }
        if (walking && courting) {
            for (const auto* e : shown)
                if (gameplay::animal_species(e->kind)) mates.emplace(std::pair{e->kind, e->uuid}, e->position);
        }
        for (const auto* e : shown) try {
            if (!observer.refused.empty()) {
                const auto wait = observer.refused.find(e->id);
                if (wait != observer.refused.end() && publication_ < wait->second) continue;
            }
            if (!may_show(observer, observer.candidates.at(e->id), *e)) {
                observer.waiting.insert(e->id);
                continue;
            }
            auto mate = mates.end();
            if (!mates.empty() && gameplay::animal_species(e->kind)) {
                const auto target = e->animal().activity.target;
                if (target != entity::Uuid{}) mate = mates.find({e->kind, target});
            }
            auto& candidate = observer.candidates.at(e->id);
            const bool known = candidate.visible;
            if (portal_view_ && known) own_attributes(observer, candidate.number, *e, out, false);
            display(observer, candidate, *e, out, false,
                    mate == mates.end() ? nullptr : &mate->second, nullptr, !paused_after_tick, shooter, {},
                    send_paths && e->kind == EntityKind::minecart ? engine.cart_path(level, e->id) :
                    std::span<const gameplay::CartStep>{});
            if (!known) candidate.extras = 0;
            if (candidate.visible && candidate.extras != e->extras.read().flags) show_extras(peer, candidate, *e, out);
            if (portal_view_ && !known && candidate.visible) own_attributes(observer, candidate.number, *e, out, true);
            if (!observer.refused.empty()) observer.refused.erase(e->id);
        } catch (const std::exception& error) {
            if (!fault_ || !fault_(error, peer, *e)) throw;
            constexpr std::uint64_t pause = 20;
            hide(observer, observer.candidates.at(e->id), out);
            observer.refused[e->id] = publication_ + pause;
        }
    }

    if (!stirred_.empty()) tell_tracks(out);
    if (portal_view_)
        for (auto& [_, observer] : observers_)
        {
            // Includes dimension changes where the candidate map has
            // already been cleared, and never resolves a hidden entity.
            std::erase_if(observer.withers, [&](const auto& entry) {
                const auto& [subject, bar] = entry;
                const auto it = observer.candidates.find(subject.second);
                if (observer.camera.dimension == subject.first && it != observer.candidates.end() &&
                    it->second.visible) return false;
                out.send(observer.id, wire_.boss_remove(bar.key));
                return true;
            });
            if (!observer.mounts.empty()) passengers(observer, out, shooter);
            if (!observer.links.empty() || !observer.knots.empty() || !observer.quad.empty())
                leashes(observer, out, shooter, read);
        }

    // A skeleton releases the bow after the shot sound and before the
    // arrow's first relative update. Skip anyone who left in between.
    for (const auto& [viewer, target, number] : releases_) {
        if (network_id(viewer, target) == number)
            finish_shot(viewer, observers_.at(slot(viewer)).candidates.at(target.second), out);
    }
    releases_.clear();

    // A camera-only publication can remove an animal while an update
    // is pending. Drop that subscription now, before the same network
    // number can be used for a new appearance with the current state.
    if (carry) {
        std::erase_if(animal_updates_, [&](const auto& update) {
            return network_id(update.viewer, update.target) != update.number;
        });
    }

    // New announcements above belong to the following tick. Verify the
    // original viewer and number even when the logical ID was reused.
    std::size_t kept = 0;
    for (std::size_t i = 0; i < due; ++i) {
        const auto& initial = initial_speeds_[i];
        if (network_id(initial.viewer, initial.target) != initial.number) continue;
        auto& c = observers_.at(slot(initial.viewer)).candidates.at(initial.target.second);
        if (c.animal != AnimalState::awaiting_speed) continue;
        // They belong to the second turn of the body (seen/walkers).
        if (const auto beat = beats_.find(initial.target);
            beat != beats_.end() && publication_ < beat->second.start + 1 + beat->second.interval) {
            initial_speeds_[kept++] = initial;
            continue;
        }
        c.animal = AnimalState::current;
        out.send(initial.viewer, animal_speed(wire_, initial.number, initial.speed));
    }
    if (due) initial_speeds_.erase(initial_speeds_.begin() + kept, initial_speeds_.begin() + due);
}

} // namespace circuit::view
