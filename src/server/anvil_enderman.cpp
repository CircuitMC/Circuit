// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_enderman.hpp"
#include "anvil_actor_body.hpp"
#include "anvil_animals.hpp"
#include "anvil_effects.hpp"
#include "anvil_living_fields.hpp"
#include "anvil_tags.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include "enderman_data.hpp"
#include "cat_data.hpp"
#include <circuit/gameplay/entity_height.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::server::anvil::hostile_living {
using gameplay::Entity;
using gameplay::EntityKind;
using contracts::VersionBundle;
using contracts::DimensionId;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace registry = gameplay::registry;

namespace {
std::optional<Tag> block_record(gameplay::BlockState state, std::string_view release) {
    const auto id = gameplay::registry_equivalent(state);
    if (!id || !registry::to_wire(release, *id)) return {};
    const auto block = registry::block_of(*id);
    if (!block) return {};
    auto tag = Tag::compound();
    tag.set("Name", Tag::string("minecraft:" + std::string(registry::game_name(*block))));
    auto fields = Tag::compound();
    for (auto [key, value] : registry::properties(*id)) fields.set(key, Tag::string(std::move(value)));
    if (!fields.keys().empty()) tag.set("Properties", std::move(fields));
    if (enderman_data::carried(release, tag) != state) return {};
    return tag;
}

Tag player(contracts::PlayerKey key) {
    const auto [hi, lo] = key;
    return Tag::int_array({static_cast<std::int32_t>(hi >> 32), static_cast<std::int32_t>(hi),
                           static_cast<std::int32_t>(lo >> 32), static_cast<std::int32_t>(lo)});
}

template<class State, class Visit>
bool breeze_timers(State& b, Visit visit) {
    return visit("minecraft:breeze_jump_inhaling", b.inhaling) &&
           visit("minecraft:breeze_jump_cooldown", b.jump_cooldown) &&
           visit("minecraft:breeze_shoot", b.shoot) &&
           visit("minecraft:breeze_shoot_charging", b.charging) &&
           visit("minecraft:breeze_shoot_recover", b.recovering) &&
           visit("minecraft:breeze_shoot_cooldown", b.shoot_cooldown);
}

constexpr auto jump_target = "minecraft:breeze_jump_target";

Tag write_memories(const gameplay::BreezeState& b) {
    auto memories = Tag::compound();
    breeze_timers(b, [&](const char* name, auto count) {
        if (count) {
            auto entry = Tag::compound();
            entry.set("value", Tag::compound());
            entry.set("ttl", Tag::long_(count - 1));
            memories.set(name, std::move(entry));
        }
        return true;
    });
    if (b.landing) {
        auto entry = Tag::compound();
        entry.set("value", Tag::int_array({b.landing->x, b.landing->y, b.landing->z}));
        memories.set(jump_target, std::move(entry));
    }
    return memories;
}

bool read_memories(const Tag& source, gameplay::BreezeState& b) {
    const auto* brain = source.find("Brain");
    const auto* memories = brain ? brain->find("memories") : nullptr;
    if (!memories || memories->type() != TagType::compound || memories->keys().size() > 7) return false;
    if (const auto* entry = memories->find(jump_target)) {
        const auto* value = entry->find("value");
        if (!value || value->type() != TagType::int_array || value->array().size() != 3) return false;
        const auto& xyz = value->array();
        b.landing = contracts::BlockPos{static_cast<int>(xyz[0]), static_cast<int>(xyz[1]), static_cast<int>(xyz[2])};
    }
    // A ttl of zero remains present for the last turn. The final frame
    // comparison below also checks empty values and rejects unknown keys.
    return breeze_timers(b, [&]<class Count>(const char* name, Count& count) {
        const auto* entry = memories->find(name);
        if (!entry) return true;
        const auto* ttl = entry->find("ttl");
        if (!ttl || ttl->type() != TagType::long_ || ttl->integer() < 0 || ttl->integer() > 200) return false;
        count = static_cast<Count>(ttl->integer() + 1);
        return true;
    }) && b.valid();
}

void write_resident(Tag& out, const Entity& e) {
    const auto& m = e.mob();
    std::optional<double> speed;
    if (e.kind == EntityKind::cat) {
        const auto& cat = m.cat();
        if (cat.speed_attribute) speed = .3f;
        const auto& p = cat.profile;
        out.set("Age", Tag::int_(p.age));
        out.set("ForcedAge", Tag::int_(p.forced_age));
        out.set("InLove", Tag::int_(p.in_love));
        if (p.love_cause) out.set("LoveCause", player(*p.love_cause));
        if (p.owner) out.set("Owner", player(*p.owner));
        out.set("Sitting", Tag::boolean(p.sitting));
        out.set("CollarColor", Tag::byte(p.collar));
        out.set("variant", Tag::string(std::string(contracts::cat_variants[std::to_underlying(p.variant)])));
    } else {
        const auto& witch = m.witch();
        if (witch.speed_attribute) speed = .25;
        out.set("CanJoinRaid", Tag::boolean(witch.can_join_raid));
        out.set("PatrolLeader", Tag::boolean(false));
        out.set("Patrolling", Tag::boolean(false));
        out.set("Wave", Tag::int_(0));
    }
    // Cat and witch attribute lists are ordered differently on both releases.
    out.set("attributes", living_nbt::attributes(m.follow_bonus, speed, 16.,
        e.kind == EntityKind::cat ? living_nbt::AttributeOrder::movement_first :
                                    living_nbt::AttributeOrder::follow_first));
}

bool read_resident(const Tag& source, Entity& e) {
    auto& m = e.mob();
    if (e.kind == EntityKind::cat) {
        auto& cat = m.edit_cat();
        for (const auto* key : {"Age", "ForcedAge", "InLove", "Sitting", "CollarColor", "Owner", "LoveCause", "variant"})
            if (const auto* value = source.find(key); value && !cat_data::field(cat.profile, key, *value)) return false;
        cat.sitting_pose = cat.profile.owner && cat.profile.sitting;
    } else {
        const auto* can_join = source.find("CanJoinRaid");
        if (!can_join || can_join->type() != TagType::byte_) return false;
        m.edit_witch().can_join_raid = can_join->integer() != 0;
    }
    return true;
}

// These species have the common hostile body, with no separate clock
// for a surviving wound or the legacy cooled Fire value.
struct GroundFire { bool cooled{}; };

Tag slime_attributes(const Entity& e, int protocol) {
    const auto body = gameplay::ground_body(e);
    auto list = Tag::list(TagType::compound);
    const auto add = [&](const char* name, double base) {
        list.push(saved_effects::attribute(name, base, Tag::list(TagType::end)));
    };
    if (e.kind == EntityKind::magma_cube) add("armor", 3. * e.mob().slime.size);
    if (protocol == 769) add("max_health", body.health);
    else add("attack_damage", body.attack);
    add("movement_speed", body.speed);
    if (protocol == 769) add("attack_damage", body.attack);
    else add("max_health", body.health);
    return list;
}

void write_ground(Tag& out, const Entity& e, int protocol) {
    const auto& m = e.hostile_mob();
    living_nbt::write_body(out, m, GroundFire{}, 0);
    out.set("CanPickUpLoot", Tag::boolean(false));
    out.set("Brain", Tag::compound()).set("memories", Tag::compound());
    write_entity_tags(out, m.tags);
    out.set("attributes", e.slime_family() ? slime_attributes(e, protocol) : Tag::list(TagType::end));
    if (protocol == 769) {
        living_nbt::empty_slots(out, "Hand", 2, 0.f);
        living_nbt::empty_slots(out, "Armor", 4, 0.f);
    }
    if (e.kind == EntityKind::creeper) {
        const auto& c = e.creeper();
        out.set("Fuse", Tag::short_(c.fuse));
        out.set("ExplosionRadius", Tag::byte(static_cast<std::int8_t>(c.explosion_radius)));
        out.set("ignited", Tag::boolean(c.ignited));
        if (protocol == 772 || c.powered) out.set("powered", Tag::boolean(c.powered));
    } else if (e.slime_family()) {
        out.set("Size", Tag::int_(e.mob().slime.size - 1));
        out.set("wasOnGround", Tag::boolean(e.mob().slime.was_on_ground));
    } else if (e.kind == EntityKind::iron_golem) {
        out.set("AngerTime", Tag::int_(0));
        out.set("PlayerCreated", Tag::boolean(e.mob().player_created));
    } else if (e.kind == EntityKind::warden) {
        auto& listener = out.set("listener", Tag::compound());
        listener.set("event_delay", Tag::int_(0));
        listener.set("selector", Tag::compound()).set("tick", Tag::long_(-1));
        auto& suspects = out.set("anger", Tag::compound()).set("suspects", Tag::list(TagType::end));
        for (const auto& suspect : e.mob().warden.read().suspects) {
            auto& row = suspects.push(Tag::compound());
            row.set("uuid", player({suspect.uuid.high, suspect.uuid.low}));
            row.set("anger", Tag::int_(suspect.anger));
        }
    }
    living_nbt::write_life(out, e); // fault() checked the effects
}

bool read_ground(const Tag& source, Entity& e, const VersionBundle& bundle, DimensionId level) {
    auto& m = e.hostile_mob();
    GroundFire fire;
    std::uint8_t restored{};
    living_nbt::read_body(source, m, fire, restored);
    if (restored || fire.cooled) return false;
    if (const auto* list = source.find("Tags")) {
        auto tags = read_entity_tags(*list);
        if (!tags) return false;
        m.tags = std::move(*tags);
    }
    const auto number = [&](std::string_view key) {
        const auto* field = source.find(key);
        return field ? field->integer() : 0;
    };
    if (e.kind == EntityKind::creeper) {
        auto& c = e.creeper();
        c.fuse = static_cast<std::int16_t>(number("Fuse"));
        c.explosion_radius = static_cast<std::uint8_t>(number("ExplosionRadius"));
        c.ignited = number("ignited") != 0;
        c.powered = number("powered") != 0;
    } else if (e.slime_family()) {
        const auto size = number("Size");
        if (size < 0 || size > 126) return false;
        e.mob().slime.size = static_cast<std::uint8_t>(size + 1);
        e.mob().slime.was_on_ground = number("wasOnGround") != 0;
    } else if (e.kind == EntityKind::iron_golem) {
        e.mob().player_created = number("PlayerCreated") != 0;
    } else if (e.kind == EntityKind::warden) {
        const auto* anger = source.find("anger");
        const auto* list = anger ? anger->find("suspects") : nullptr;
        if (!list || list->type() != TagType::list || list->items().size() > 65535) return false;
        auto& suspects = e.mob().warden.edit().suspects;
        for (const auto& entry : list->items()) {
            const auto* id = entry.find("uuid");
            const auto* value = entry.find("anger");
            if (!id || !value) return false;
            const auto key = livestock::read_cause(*id);
            if (!key) return false;
            suspects.push_back({{key->hi, key->lo}, static_cast<std::uint8_t>(value->integer())});
        }
    }
    if (!living_nbt::read_life(source, e, bundle) || fault(e, bundle, level)) return false;
    auto expected = Tag::compound();
    write_ground(expected, e, bundle.protocol);
    if (e.slime_family()) {
        // The two 1.21.8 recordings enumerate the same bases in different orders.
        const auto* list = source.find("attributes");
        if (!list || !saved_effects::same_record(*list, *expected.find("attributes"))) return false;
        expected.set("attributes", *list);
    }
    return living_nbt::matches(source, std::move(expected), e, bundle);
}

bool cold_ground(const Entity& e) {
    const auto& m = e.hostile_mob();
    auto temporary = m.activity;
    temporary.arrow_fire = 0;
    if (m.head_yaw != m.yaw || m.spawn_guard || temporary != gameplay::HostileActivity{} ||
        e.ground_roam() || e.animal_attacker().live_769) return true;
    if (e.spider_family()) return e.spider().climbing;
    if (e.kind == EntityKind::creeper) return e.creeper().swell || e.creeper().swell_dir != -1;
    const auto& g = e.mob();
    if (g.victim != entity::Uuid{} || g.wake_ticks || g.slime.turn_delay || g.slime.jump_delay) return true;
    if (e.kind != EntityKind::warden) return false;
    auto local = g.warden.read();
    local.suspects.clear();
    return local != gameplay::WardenState{};
}

bool effects(const Tag& source, Entity& actor) {
    const auto* active = source.find("active_effects");
    if (!active) return true;
    if (active->type() != TagType::list || active->items().empty() ||
        active->items().size() > gameplay::effects::count) return false;
    std::vector<gameplay::effects::Effect> list;
    for (const auto& tag : active->items()) {
        auto entry = saved_effects::read_levels(tag);
        if (!entry || !livestock::effect_record(*entry)) return false;
        list.push_back(std::move(*entry));
    }
    return actor.set_splash_effects(std::move(list));
}
} // namespace

std::optional<EntityKind> kind(std::string_view id) noexcept {
    for (const auto k : ground_kinds)
        if (gameplay::entity_kind_name(k) == id) return k;
    if (id == "minecraft:cat") return EntityKind::cat;
    if (id == "minecraft:breeze") return EntityKind::breeze;
    if (id == "minecraft:witch") return EntityKind::witch;
    if (id == "minecraft:enderman") return EntityKind::enderman;
    if (id == "minecraft:blaze") return EntityKind::blaze;
    if (id == "minecraft:ghast") return EntityKind::ghast;
    return {};
}

std::optional<std::string_view> fault(const Entity& e, const VersionBundle& bundle, DimensionId level) {
    if (!supported_kind(e) || !e.matches_kind() || !bundle.rules ||
        bundle.rules->id != contracts::portal_rules || (bundle.protocol != 769 && bundle.protocol != 772) ||
        !e.supports_breeze(bundle) || !e.supports_equipped(bundle) ||
        !e.supports_fire_mob(bundle) || !e.supports_hut_resident(bundle) || !e.supports_animal_name(bundle)) return "species or release";
    if (!e.id.value || !e.seeded || e.uuid == entity::Uuid{} || e.returns || gameplay::entity_payload_fault(e))
        return "identity or invalid live fields";
    if (!contracts::within_border(e.position) || !gameplay::entity_level(bundle, bundle.shape(level), e.position.y) ||
        e.fall_distance > 131072. + bundle.shape(level).height + 4096. ||
        (bundle.protocol == 769 && e.fall_distance != static_cast<float>(e.fall_distance)))
        return "position or fall distance";
    if (!std::in_range<std::int16_t>(e.air) || e.contact.present() || e.frozen_ticks < 0)
        return "air or contact state";
    const auto& m = e.hostile_mob();
    if (ground(e.kind)) {
        if (m.follow_bonus) return "unrecorded follow range";
        if (m.health && m.hurt_time) return "active damage guard";
        if (e.kind == EntityKind::iron_golem && e.mob().anger_time) return "angry iron golem";
        if (e.kind == EntityKind::warden && e.mob().warden.read().pending) return "pending warden vibration";
    }
    if (e.kind == EntityKind::witch && e.mob().witch().drinking()) return "witch holding a potion";
    if ((e.kind == EntityKind::enderman && m.head_yaw != m.yaw) || std::abs(m.yaw) >= 360.f) return "independent head or rotation";
    if (!e.supports_animal_attacker(bundle) || (m.player_credit && !e.animal_attacker().player))
        return "unrepresentable attacker";
    if (e.kind == EntityKind::enderman && !e.mob().enderman.carried.is_air() &&
        !block_record(e.mob().enderman.carried, bundle.schema.content_release))
        return "unavailable carried block";
    for (const auto& effect : e.animal_effects())
        if (!livestock::effect_record(effect)) return "unsupported effect";
    return {};
}

bool cold(const Entity& e) {
    if (ground(e.kind)) return cold_ground(e);
    const auto& m = e.mob();
    if (e.kind == EntityKind::breeze && (m.breeze().sliding || m.head_yaw != m.yaw)) return true;
    if (resident(e.kind) && m.head_yaw != m.yaw) return true;
    if (e.kind == EntityKind::witch && (m.witch().next_throw || m.witch().seen)) return true;
    if (e.kind == EntityKind::cat) {
        const auto& c = m.cat();
        if (c.mate != entity::Uuid{} || c.follow_delay || c.flee_ticks || c.crouching || c.sprinting ||
            c.sitting_pose != (c.profile.owner && c.profile.sitting)) return true;
    }
    if (e.fire_mob()) {
        const auto& a = m.airborne();
        if (a.destination || a.charge || a.next_shot || a.height_delay || a.height_offset ||
            m.head_yaw != m.yaw) return true;
    }
    return m.activity.target != contracts::PlayerKey{} || m.victim != entity::Uuid{} || m.activity.attack_delay ||
           m.activity.search_delay || m.activity.idle_ticks || m.activity.last_hit || m.activity.unseen ||
           m.activity.waypoint || e.ground_roam() || e.animal_attacker().live_769 || (m.health && m.hurt_time);
}

void write(Tag& out, const Entity& e, const VersionBundle& bundle) {
    if (ground(e.kind)) return write_ground(out, e, bundle.protocol);
    const auto& m = e.mob();
    auto angles = Tag::list(TagType::float_);
    angles.push(Tag::float_(m.yaw));
    angles.push(Tag::float_(m.pitch));
    out.set("Rotation", std::move(angles));
    const bool cooled = e.kind == EntityKind::breeze ? m.breeze().cooled :
                        e.kind == EntityKind::witch ? m.witch().cooled :
                        e.kind == EntityKind::cat ? m.cat().cooled :
                        e.fire_mob() ? m.airborne().cooled : bundle.protocol == 769;
    out.set("Fire", Tag::short_(m.activity.arrow_fire ? static_cast<std::int16_t>(m.activity.arrow_fire)
                                                       : cooled ? -1 : 0));
    out.set("Air", Tag::short_(static_cast<std::int16_t>(e.air)));
    if (e.frozen_ticks) out.set("TicksFrozen", Tag::int_(e.frozen_ticks));
    out.set("Health", Tag::float_(m.health));
    const auto restored = e.kind == EntityKind::breeze ? m.breeze().restored_hurt :
                          e.kind == EntityKind::witch ? m.witch().restored_hurt :
                          e.kind == EntityKind::cat ? m.cat().restored_hurt :
                          e.fire_mob() ? m.airborne().restored_hurt : m.enderman.restored_hurt;
    out.set("HurtTime", Tag::short_(m.hurt_time ? m.hurt_time : restored));
    out.set("DeathTime", Tag::short_(m.death_time));
    livestock::write_attacker(out, e);
    out.set("PortalCooldown", Tag::int_(0));
    out.set("AbsorptionAmount", Tag::float_(0));
    out.set("FallFlying", Tag::boolean(false));
    out.set("CanPickUpLoot", Tag::boolean(false));
    out.set("LeftHanded", Tag::boolean(m.left_handed));
    out.set("PersistenceRequired", Tag::boolean(m.persistent));
    out.set("Invulnerable", Tag::boolean(m.invulnerable));
    if (m.no_ai) out.set("NoAI", Tag::boolean(true));
    if (m.no_gravity) out.set("NoGravity", Tag::boolean(true));
    if (m.silent) out.set("Silent", Tag::boolean(true));
    if (m.glowing) out.set("Glowing", Tag::boolean(true));
    if (e.kind == EntityKind::enderman) out.set("AngerTime", Tag::int_(m.anger_time));
    if (e.kind == EntityKind::ghast) out.set("ExplosionPower", Tag::byte(m.airborne().power));
    if (m.angry_at != contracts::PlayerKey{}) out.set("AngryAt", player(m.angry_at));
    if (!m.enderman.carried.is_air())
        out.set("carriedBlockState", block_record(m.enderman.carried, bundle.schema.content_release).value());
    auto brain = Tag::compound();
    brain.set("memories", e.kind == EntityKind::breeze ? write_memories(m.breeze()) : Tag::compound());
    out.set("Brain", std::move(brain));
    if (e.fire_mob()) {
        // Both versions put the optional follow bonus before movement
        // for these two creatures. A birth before the first turn can
        // lack the movement attribute altogether.
        const bool blaze = e.kind == EntityKind::blaze;
        std::optional<double> speed;
        if (m.airborne().speed_attribute) speed = blaze ? static_cast<double>(.23f) : .7;
        out.set("attributes", living_nbt::attributes(m.follow_bonus, speed, blaze ? 48. : 100.,
                                                     living_nbt::AttributeOrder::follow_first));
    } else if (e.kind == EntityKind::breeze) {
        std::optional<double> speed;
        if (m.breeze().speed_attribute) speed = .63f;
        const bool first = (bundle.protocol == 769) != m.breeze().reversed_attributes;
        const auto order = first ? living_nbt::AttributeOrder::movement_first : living_nbt::AttributeOrder::follow_first;
        out.set("attributes", living_nbt::attributes(m.follow_bonus, speed, 24., order));
    } else if (resident(e.kind)) write_resident(out, e);
    else if (!e.tick_count && !m.follow_bonus) {
        // Both releases save freshly summoned endermen before materializing
        // the movement base or cooling the initial fire counter.
        out.set("attributes", Tag::list(TagType::end));
        if (!m.activity.arrow_fire) out.set("Fire", Tag::short_(0));
    } else out.set("attributes", living_nbt::attributes(m.follow_bonus, .3f, 64., bundle.protocol));
    write_entity_tags(out, m.tags);
    if (!e.animal_effects().empty()) {
        auto active = Tag::list(TagType::compound);
        for (const auto& effect : e.animal_effects()) active.push(livestock::effect_record(effect).value());
        out.set("active_effects", std::move(active));
    }
    if (bundle.protocol == 769) {
        living_nbt::empty_slots(out, "Hand", 2, 0.f);
        living_nbt::empty_slots(out, "Armor", 4, 0.f);
    }
}

std::optional<Entity> read(const Tag& source, EntityKind species, entity::Uuid uuid, contracts::EntityId id,
                           contracts::ChunkPos slot,
                           const VersionBundle& bundle, DimensionId level, std::string_view& reason) {
    if (ground(species)) {
        reason = "invalid or unsupported ground mob fields";
        if (source.type() != TagType::compound || source.keys().size() > 48) return {};
        auto body = living_nbt::frame(source, species, uuid, id, slot, bundle, level);
        if (!body || !read_ground(source, *body, bundle, level)) return {};
        return body;
    }
    const bool visitor = species == EntityKind::enderman;
    const bool hut = resident(species);
    const bool breeze = species == EntityKind::breeze;
    if (!visitor && !hut && !breeze && species != EntityKind::blaze && species != EntityKind::ghast) return {};
    reason = hut ? "invalid witch or cat frame" : visitor ? "invalid enderman frame" : "invalid breeze or flying monster frame";
    if (source.type() != TagType::compound || source.keys().size() > 48) return {};
    auto body = living_nbt::frame(source, species, uuid, id, slot, bundle, level);
    if (!body) return {};
    const auto number = [&](std::string_view key) {
        const auto* value = source.find(key);
        return value ? value->integer() : 0;
    };
    auto& m = body->mob();
    const auto* rotation = source.find("Rotation");
    m.yaw = m.head_yaw = static_cast<float>(rotation->items()[0].real());
    m.pitch = static_cast<float>(rotation->items()[1].real());
    m.health = static_cast<float>(source.find("Health")->real());
    const auto hurt = static_cast<std::uint8_t>(number("HurtTime"));
    if (m.health <= 0.f) m.hurt_time = hurt;
    else if (breeze) m.edit_breeze().restored_hurt = hurt;
    else if (visitor) m.enderman.restored_hurt = hurt;
    else if (species == EntityKind::cat) m.edit_cat().restored_hurt = hurt;
    else if (species == EntityKind::witch) m.edit_witch().restored_hurt = hurt;
    else m.edit_airborne().restored_hurt = hurt;
    if (hut) {
        if (!read_resident(source, *body)) return {};
        if (species == EntityKind::cat) m.edit_cat().cooled = number("Fire") == -1;
        else m.edit_witch().cooled = number("Fire") == -1;
    } else if (breeze) {
        auto& b = m.edit_breeze();
        b.cooled = number("Fire") == -1;
        if (!read_memories(source, b)) return {};
    } else if (!visitor) {
        auto& flight = m.edit_airborne();
        flight.cooled = number("Fire") == -1;
        if (species == EntityKind::ghast)
            flight.power = static_cast<std::uint8_t>(number("ExplosionPower"));
    }
    m.death_time = static_cast<std::uint8_t>(number("DeathTime"));
    if (number("Fire") > 0) m.activity.arrow_fire = static_cast<std::uint16_t>(number("Fire"));
    m.no_ai = number("NoAI") != 0;
    m.no_gravity = number("NoGravity") != 0;
    m.silent = number("Silent") != 0;
    m.invulnerable = number("Invulnerable") != 0;
    m.glowing = number("Glowing") != 0;
    m.left_handed = number("LeftHanded") != 0;
    m.persistent = number("PersistenceRequired") != 0;
    m.anger_time = static_cast<std::uint16_t>(number("AngerTime"));
    if (const auto* anger = source.find("AngryAt")) {
        const auto angry = enderman_data::angry_at(*anger);
        if (!angry) return {};
        m.angry_at = *angry;
    }
    if (const auto* block = source.find("carriedBlockState")) {
        reason = "unrecognized enderman block";
        const auto state = enderman_data::carried(bundle.schema.content_release, *block);
        if (!state) return {};
        m.enderman.carried = *state;
    }
    reason = hut ? "unrecognized witch or cat traits" : visitor ? "unrecognized enderman traits" : "unrecognized breeze or flying monster traits";
    if (const auto* list = source.find("Tags")) {
        auto names = read_entity_tags(*list);
        if (!names) return {};
        m.tags = std::move(*names);
    }
    const auto* fields = source.find("attributes");
    if (!fields || fields->type() != TagType::list || fields->items().size() > 2) return {};
    for (const auto& field : fields->items()) {
        const auto* key = field.find("id");
        if (!key || key->type() != TagType::string) return {};
        if (key->text() == "minecraft:movement_speed") {
            if (species == EntityKind::cat) m.edit_cat().speed_attribute = true;
            else if (species == EntityKind::witch) m.edit_witch().speed_attribute = true;
            else if (breeze) m.edit_breeze().speed_attribute = true;
            else if (!visitor) m.edit_airborne().speed_attribute = true;
            continue;
        }
        if (key->text() != "minecraft:follow_range") return {};
        const auto* mods = field.find("modifiers");
        if (!mods || mods->type() != TagType::list || mods->items().size() != 1) return {};
        const auto* amount = mods->items().front().find("amount");
        if (!amount || amount->type() != TagType::double_) return {};
        m.follow_bonus = amount->real();
    }
    if (breeze && m.follow_bonus && m.breeze().speed_attribute) {
        const bool first = fields->items().front().find("id")->text() == "minecraft:movement_speed";
        m.edit_breeze().reversed_attributes = first != (bundle.protocol == 769);
    }
    if (!effects(source, *body) || !livestock::read_attacker(source, *body, bundle)) return {};
    if (const auto failure = fault(*body, bundle, level)) {
        reason = *failure;
        return {};
    }
    auto expected = Tag::compound();
    write(expected, *body, bundle);
    if (visitor && !m.follow_bonus && !fields->items().empty()) {
        // A previously active enderman has the same native defaults.
        expected.set("attributes", living_nbt::attributes({}, .3f, 64., bundle.protocol));
        if (!m.activity.arrow_fire && bundle.protocol == 769) expected.set("Fire", Tag::short_(-1));
    }
    reason = hut ? "unknown, missing or incompatible witch or cat fields" :
             visitor ? "unknown, missing or incompatible enderman fields" :
                       "unknown, missing or incompatible breeze or flying monster fields";
    if (!living_nbt::matches(source, std::move(expected), *body, bundle)) return {};
    return body;
}

Tag natural_attributes(const Tag& record, Entity body, int protocol) {
    if (body.slime_family()) {
        const auto* size = record.find("Size");
        if (!size || size->type() != TagType::int_ || size->integer() < 0 || size->integer() > 126) return Tag::list(TagType::end);
        body.mob().slime.size = static_cast<std::uint8_t>(size->integer() + 1);
        return slime_attributes(body, protocol);
    }
    return body.kind == EntityKind::enderman ? living_nbt::attributes({}, .3f, 64., protocol) : Tag::list(TagType::end);
}
} // namespace circuit::server::anvil::hostile_living
