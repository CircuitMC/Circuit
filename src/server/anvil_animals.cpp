// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_animals.hpp"
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/items.hpp>
#include "anvil_effects.hpp"
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/animal_motion.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

namespace circuit::server::anvil::livestock {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using gameplay::Entity;
using gameplay::EntityKind;
using contracts::AnimalVariant;
using contracts::VersionBundle;

constexpr std::array<std::string_view, 3> variants{
    "minecraft:temperate", "minecraft:warm", "minecraft:cold"
};

bool active(const VersionBundle& bundle, contracts::DimensionId level) {
    return bundle.rules && bundle.rules->id == contracts::portal_rules &&
           contracts::valid_dimension(static_cast<std::uint8_t>(level)) && (bundle.protocol == 769 || bundle.protocol == 772);
}

} // namespace

Tag cause(contracts::PlayerKey player) {
    const auto word = [](std::uint64_t v) { return std::bit_cast<std::int32_t>(std::uint32_t(v)); };
    return Tag::int_array({word(player.hi >> 32), word(player.hi), word(player.lo >> 32), word(player.lo)});
}

std::optional<contracts::PlayerKey> read_cause(const Tag& tag) {
    const auto& words = tag.array();
    if (tag.type() != TagType::int_array || words.size() != 4) return {};
    const auto pair = [&](unsigned i) {
        return (std::uint64_t{std::uint32_t(words[i])} << 32) | std::uint32_t(words[i + 1]);
    };
    return contracts::PlayerKey{pair(0), pair(2)};
}

void write_attacker(Tag& out, const Entity& e) {
    const auto source = e.animal_attacker();
    out.set("HurtByTimestamp", Tag::int_(source.loading ? source.previous_stamp : source.mob_stamp));
    if (source.live_769) return;
    if (source.player) {
        out.set("last_hurt_by_player", cause(source.owner));
        out.set("last_hurt_by_player_memory_time", Tag::int_(source.remaining(e.tick_count)));
    }
    if (source.mob) {
        out.set("last_hurt_by_mob", cause(source.owner));
        out.set("ticks_since_last_hurt_by_mob",
                Tag::int_(source.loading ? source.mob_stamp : source.elapsed(e.tick_count)));
    }
}

bool read_attacker(const Tag& input, Entity& e, const VersionBundle& bundle) {
    const auto* stamp = input.find("HurtByTimestamp");
    if (!stamp || stamp->type() != TagType::int_) return false;
    gameplay::AnimalAttacker source;
    if (bundle.protocol == 769) {
        source.mob_stamp = static_cast<std::int32_t>(stamp->integer());
        return e.set_animal_attacker(source);
    }
    if (const auto* player = input.find("last_hurt_by_player")) {
        const auto id = read_cause(*player);
        const auto* time = input.find("last_hurt_by_player_memory_time");
        if (!id || !time || time->type() != TagType::int_ ||
            time->integer() < 0 || time->integer() > gameplay::player_credit_ticks) return false;
        source.owner = *id;
        source.player = true;
        const auto credit = static_cast<std::uint8_t>(time->integer());
        source.player_stamp = credit - gameplay::player_credit_ticks;
        // Corpses still carry the visual source until the clock ends.
        // A dead body must never award another set of orbs.
        if (e.kind == EntityKind::endermite) {
            if (e.endermite().health > 0.f) e.endermite().player_credit = credit;
        } else if (e.fish_family()) {
            if (e.fish().health > 0.f) e.fish().player_credit = credit;
        } else if (e.undead_family()) {
            if (e.undead().health > 0.f) e.undead().player_credit = credit;
        } else if (e.has_ground_body()) {
            if (e.hostile_mob().health > 0.f) e.hostile_mob().player_credit = credit;
        } else if (e.animal_health() > 0.f) e.animal().player_credit = credit;
    }
    if (const auto* mob = input.find("last_hurt_by_mob")) {
        const auto id = read_cause(*mob);
        const auto* age = input.find("ticks_since_last_hurt_by_mob");
        if (!id || (source.player && *id != source.owner) || !age || age->type() != TagType::int_) return false;
        source.owner = *id;
        source.mob = true;
        // A saved age of 9 becomes timestamp 9 on reload. The actor
        // starts again at tick zero, so its first elapsed value is -9.
        source.mob_stamp = static_cast<std::int32_t>(age->integer());
    }
    source.previous_stamp = static_cast<std::int32_t>(stamp->integer());
    source.loading = source.previous_stamp || source.mob_stamp;
    return e.set_animal_attacker(source);
}

namespace {
void empty_slots(Tag& out, std::string_view part, unsigned count) {
    auto items = Tag::list(TagType::compound);
    auto chances = Tag::list(TagType::float_);
    for (unsigned i = 0; i < count; ++i) {
        items.push(Tag::compound());
        chances.push(Tag::float_(0.f));
    }
    out.set(std::string(part) + "Items", std::move(items));
    out.set(std::string(part) + "DropChances", std::move(chances));
}

std::optional<contracts::Vec3> vector(const Tag* data) {
    if (!data || data->type() != TagType::list || data->element() != TagType::double_ || data->items().size() != 3)
        return {};
    const auto& values = data->items();
    const contracts::Vec3 point{values[0].real(), values[1].real(), values[2].real()};
    return contracts::finite(point) ? std::optional{point} : std::nullopt;
}

namespace effects = gameplay::effects;
namespace attributes = gameplay::attributes;
using Profile = gameplay::AnimalEffectProfile;

using saved_effects::same_record;
using saved_effects::save_levels;
using saved_effects::attribute;
using saved_effects::change;

double movement_base(EntityKind kind) {
    return kind == EntityKind::cow ? .2f : kind == EntityKind::sheep ? .23f : .25f;
}

void save_effects(Tag& out, const Entity& e, const VersionBundle& bundle) {
    const auto& active = e.animal_effects();
    const auto profile = e.animal_effect_profile();
    if (!active.empty() || profile.expired_poison) {
        auto list = Tag::list(TagType::compound);
        for (const auto& effect : active) list.push(save_levels(effect));
        if (profile.expired_poison) list.push(save_levels({18, {*profile.expired_poison}}));
        out.set("active_effects", std::move(list));
    }
    // These attributes mirror only the visible effects. Never install
    // a second modifier from disk on top of the live effect.
    const auto movement = gameplay::AnimalMotionEffects::read(active, profile.detached);
    auto list = Tag::list(TagType::end);
    const bool mite = e.kind == EntityKind::endermite;
    if (const auto bonus = mite ? e.endermite().traits.follow_bonus : e.animal_traits().follow_bonus) {
        auto modifier = Tag::compound();
        modifier.set("id", Tag::string("minecraft:random_spawn_bonus"));
        modifier.set("operation", Tag::string("add_multiplied_base"));
        modifier.set("amount", Tag::double_(*bonus));
        auto changes = Tag::list(TagType::compound);
        changes.push(std::move(modifier));
        list.push(attribute("follow_range", 16., std::move(changes)));
    }
    if (mite) {
        auto attack = Tag::list(TagType::compound);
        for (const auto& effect : active) {
            const auto value = attributes::effect_modifier(effect.id, effect.levels.front().amplifier);
            if (value && value->attribute == attributes::Attribute::attack_damage)
                attack.push(change(value->modifier));
        }
        if (!attack.items().empty()) list.push(attribute("attack_damage", 2., std::move(attack)));
    }
    if (profile.speed_base || movement.speed || movement.slowness) {
        auto changes = Tag::list(TagType::compound);
        if (const auto m = movement.speed_modifier()) changes.push(change(*m));
        if (const auto m = movement.slowness_modifier()) changes.push(change(*m));
        list.push(attribute("movement_speed", movement_base(e.kind), std::move(changes)));
    }
    if (const auto m = movement.jump_modifier()) {
        auto changes = Tag::list(TagType::compound);
        changes.push(change(*m));
        list.push(attribute("safe_fall_distance", attributes::base(attributes::Attribute::safe_fall_distance),
                            std::move(changes)));
    }
    if (bundle.protocol == 772 && !(profile.detached & Profile::invisible)) {
        for (const auto& effect : active) {
            if (Profile::attribute(effect.id) != Profile::invisible) continue;
            auto changes = Tag::list(TagType::compound);
            changes.push(change({"effect.waypoint_transmit_range_hide", -(effect.levels.front().amplifier + 1.),
                                 attributes::Operation::add_multiplied_total}));
            list.push(attribute("waypoint_transmit_range", 0., std::move(changes)));
        }
    }
    out.set("attributes", std::move(list));
}

// Both releases may materialize the unchanged speed base after the
// first turn. No implicit base can explain a missing live modifier.
bool saved_attributes(const Tag& actual, const Tag& expected, const Entity& e) {
    if (same_record(actual, expected)) return true;
    if (actual.type() != TagType::list || actual.items().size() != expected.items().size() + 1) return false;
    const auto profile = e.animal_effect_profile();
    if (profile.speed_base || profile.has_speed(e.animal_effects())) return false;
    auto extra = expected;
    extra.push(attribute("movement_speed", movement_base(e.kind), Tag::list(TagType::end)));
    return same_record(actual, extra);
}

bool can_save_effect(const effects::Effect& effect) {
    constexpr std::array<std::string_view, 15> observed{
        "speed", "slowness", "jump_boost", "poison", "regeneration", "fire_resistance", "resistance",
        "invisibility", "glowing", "wither", "slow_falling", "water_breathing", "weakness", "strength", "haste"
    };
    const auto names = effects::names();
    return effect.id < names.size() && std::ranges::contains(observed, names[effect.id]);
}

// A newly summoned effect need not have a matching attribute. Preserve
// the distinction. The full record comparison below still rejects any
// unexpected amount, operation, extra modifier or duplicate resource.
Profile binding(const Tag& attributes, std::span<const effects::Effect> levels, const VersionBundle& bundle) {
    Profile profile;
    std::uint8_t applied{};
    bool base{};
    for (const auto& item : attributes.items()) {
        const auto* id = item.find("id");
        const auto* modifiers = item.find("modifiers");
        if (!modifiers) {
            if (id && id->text() == "minecraft:movement_speed") base = true;
            continue;
        }
        for (const auto& modifier : modifiers->items()) {
            const auto* name = modifier.find("id");
            if (!name) continue;
            if (name->text() == "minecraft:effect.speed") applied |= Profile::speed;
            if (name->text() == "minecraft:effect.slowness") applied |= Profile::slowness;
            if (name->text() == "minecraft:effect.jump_boost") applied |= Profile::jump;
            if (name->text() == "minecraft:effect.waypoint_transmit_range_hide") applied |= Profile::invisible;
        }
    }
    for (const auto& level : levels) {
        const auto bit = Profile::attribute(level.id);
        if ((bit != Profile::invisible || bundle.protocol == 772) && !(applied & bit)) profile.detached |= bit;
    }
    profile.speed_base = base && profile.detached;
    return profile;
}

bool read_effects(const Tag& source, Entity& animal, const VersionBundle& bundle) {
    const auto* active = source.find("active_effects");
    if (!active) return true;
    if (active->type() != TagType::list || active->element() != TagType::compound ||
        active->items().empty() || active->items().size() > effects::count) return false;
    const auto* attrs = source.find("attributes");
    if (!attrs || attrs->type() != TagType::list ||
        attrs->items().size() > (animal.kind == EntityKind::endermite ? 5U : 4U) ||
        attrs->element() != (attrs->items().empty() ? TagType::end : TagType::compound)) return false;
    std::optional<effects::Level> expired;
    std::vector<effects::Effect> result;
    for (const auto& effect : active->items()) {
        auto saved = saved_effects::read_levels(effect);
        if (!saved) return false;
        const auto id = saved->id;
        result.push_back(std::move(*saved));
        const auto& levels = result.back().levels;
        // A zero-duration spectral hit remains visible for its impact
        // frame. Keep it in the live list for the normal level checks.
        if (!levels.front().duration && id != effects::id("glowing")) {
            if (id != 18 || levels.size() != 1 || expired) return false;
            expired = levels.front();
            result.pop_back();
        }
    }
    std::ranges::sort(result, {}, &effects::Effect::id);
    auto profile = binding(*attrs, result, bundle);
    profile.expired_poison = expired;
    return animal.set_splash_effects(std::move(result)) && animal.set_animal_effect_profile(profile);
}

bool read_traits(const Tag& source, Entity& animal) {
    const auto* persistent = source.find("PersistenceRequired");
    const auto* hand = source.find("LeftHanded");
    const auto* attrs = source.find("attributes");
    const auto* rotation = source.find("Rotation");
    const bool mite = animal.kind == EntityKind::endermite;
    if (!persistent || !hand || !attrs || attrs->type() != TagType::list ||
        attrs->items().size() > (mite ? 5U : 4U) || !rotation || rotation->type() != TagType::list ||
        rotation->element() != TagType::float_ || rotation->items().size() != 2) return false;
    const auto yaw = static_cast<float>(rotation->items()[0].real());
    const auto pitch = static_cast<float>(rotation->items()[1].real());
    std::optional<double> bonus;
    for (const auto& item : attrs->items()) {
        const auto* id = item.find("id");
        if (!id || id->text() != "minecraft:follow_range") continue;
        const auto* list = item.find("modifiers");
        if (bonus || !list || list->type() != TagType::list || list->items().size() != 1) return false;
        const auto* amount = list->items()[0].find("amount");
        if (!amount || amount->type() != TagType::double_) return false;
        bonus = amount->real();
    }
    // complete() also verifies the base, modifier resource and operation.
    if (mite) {
        auto& m = animal.endermite();
        m.yaw = m.head_yaw = yaw;
        m.pitch = pitch;
        m.traits.persistent = persistent->integer() != 0;
        m.traits.left_handed = hand->integer() != 0;
        m.traits.follow_bonus = bonus;
        return m.valid_traits(m.traits);
    }
    gameplay::AnimalTraits traits;
    auto& p = animal.animal();
    traits.mobile = !p.timers.no_ai;
    traits.floating = traits.mobile && p.no_gravity;
    traits.held_motion = p.timers.no_ai && (!p.no_gravity || animal.fall_distance ||
        (!p.fixed_motion() && animal.velocity != contracts::Vec3{}));
    traits.yaw = yaw;
    traits.pitch = pitch;
    if (p.activity.walking()) p.activity.yaw = traits.steering_yaw();
    traits.persistent = persistent->integer() != 0;
    traits.left_handed = hand->integer() != 0;
    traits.follow_bonus = bonus;
    return animal.set_animal_traits(traits);
}

// The official save is a complete record. Check fixed fields and the
// exact shape of represented fields, independently of compound key order.
bool complete(const Tag& source, const Entity& animal, const VersionBundle& bundle,
              const projectiles::Stacks& stacks) {
    auto expected = Tag::compound();
    if (!write(expected, animal, bundle, stacks)) return false;
    // Zero is normally omitted. An explicit int zero has the same
    // tracked value and no transient movement penalty.
    if (!animal.frozen_ticks && source.find("TicksFrozen")) expected.set("TicksFrozen", Tag::int_(0));
    expected.set("OnGround", Tag::boolean(animal.on_ground));
    if (bundle.protocol == 769) expected.set("FallDistance", Tag::float_(static_cast<float>(animal.fall_distance)));
    else expected.set("fall_distance", Tag::double_(animal.fall_distance));
    // The caller verified id, UUID, Pos and Motion before this comparison.
    if (source.keys().size() != expected.keys().size() + 4) return false;
    for (const auto& key : expected.keys()) {
        const auto* field = source.find(key);
        if (!field) return false;
        if (key == "Fire" && bundle.protocol == 769 && *expected.find(key) == Tag::short_(0) &&
            *field == Tag::short_(-1)) continue;
        if (key == "attributes") {
            if (!saved_attributes(*field, *expected.find(key), animal)) return false;
            continue;
        }
        if (key == "active_effects" || key == "equipment") {
            if (!same_record(*field, *expected.find(key))) return false;
            continue;
        }
        if (*field != *expected.find(key)) return false;
    }
    return true;
}
} // namespace

std::optional<Tag> effect_record(const effects::Effect& value) {
    if (value.id >= effects::names().size() || value.levels.empty() || value.levels.size() > 64) return {};
    return save_levels(value);
}

std::optional<EntityKind> kind(std::string_view name) noexcept {
    if (name == "minecraft:endermite") return EntityKind::endermite;
    if (name == "minecraft:cow") return EntityKind::cow;
    if (name == "minecraft:chicken") return EntityKind::chicken;
    if (name == "minecraft:pig") return EntityKind::pig;
    if (name == "minecraft:sheep") return EntityKind::sheep;
    return {};
}

bool supported(const Entity& e, const VersionBundle& bundle, contracts::DimensionId level) {
    const bool mite = e.kind == EntityKind::endermite;
    // Tracked air is signed 32-bit. Avoid a lossy region rewrite
    // after a submerged entity descends below the short range.
    if (e.air < INT16_MIN || e.air > INT16_MAX) return false;
    if (!active(bundle, level) || (!mite && !gameplay::animal_species(e.kind)) || !e.matches_kind() ||
        !e.supports_animal_traits(bundle) || !e.supports_animal_variant(bundle) ||
        !e.supports_animal_attacker(bundle) ||
        !e.supports_animal_effect_profile(bundle) ||
        !contracts::within_border(e.position) || !gameplay::entity_level(bundle, bundle.shape(level), e.position.y) ||
        !e.id.value || e.uuid == entity::Uuid{} || gameplay::entity_payload_fault(e)) return false;
    if (e.fall_distance > 131072. + bundle.shape(level).height + 4096. ||
        (bundle.protocol == 769 && e.fall_distance != static_cast<float>(e.fall_distance))) return false;
    if (mite) {
        const auto& m = e.endermite();
        // The region stores neither a separate head angle nor a live
        // pursuit or protection window. Reject those before writing.
        const gameplay::EndermiteActivity idle{.arrow_fire = m.activity.arrow_fire};
        return e.seeded && e.supports_endermite(bundle) && gameplay::valid_velocity(e.velocity) &&
               std::isfinite(e.fall_distance) && !std::signbit(e.fall_distance) &&
               std::bit_cast<std::uint32_t>(m.yaw) == std::bit_cast<std::uint32_t>(m.head_yaw) &&
               m.activity == idle && (!m.health || !m.hurt_time) &&
               (!m.player_credit || e.animal_attacker().player) &&
               std::ranges::all_of(e.animal_effects(), can_save_effect);
    }
    const auto& p = e.animal();
    const auto traits = e.animal_traits();
    if (traits.mobile) {
        if (p.activity.target != entity::Uuid{} || p.activity.waypoint_code ||
            std::abs(traits.body_yaw(p.activity.yaw)) >= 360.f) return false;
    } else if (!e.has_active_kind(contracts::portal_rules) || !p.timers.no_ai ||
               (!p.no_gravity && !traits.held_motion)) return false;
    // Once protection expires the previous impact is inert, including
    // when healing has reduced the remaining deficit below that impact.
    return !p.hatched && !p.snow_contact &&
           (!p.player_credit || e.animal_attacker().player) &&
           !p.timers.grazing && !p.food_follow.present() &&
           (p.injury.dead(e.kind) || !p.injury.hurt_time) &&
           std::ranges::all_of(e.animal_effects(), can_save_effect);
}

bool write(Tag& out, const Entity& e, const VersionBundle& bundle, const projectiles::Stacks& stacks) {
    // Both releases accept negative counts on input. Retain a signed
    // live value here, even if the release would omit it when saving.
    if (e.frozen_ticks) out.set("TicksFrozen", Tag::int_(e.frozen_ticks));
    auto rotation = Tag::list(TagType::float_);
    if (e.kind == EntityKind::endermite) {
        const auto& m = e.endermite();
        rotation.push(Tag::float_(m.yaw));
        rotation.push(Tag::float_(m.pitch));
        out.set("Rotation", std::move(rotation));
        if (m.traits.no_ai) out.set("NoAI", Tag::boolean(true));
        if (m.traits.no_gravity) out.set("NoGravity", Tag::boolean(true));
        out.set("PersistenceRequired", Tag::boolean(m.traits.persistent || e.animal_display().persistent));
        out.set("Air", Tag::short_(static_cast<std::int16_t>(e.air)));
        out.set("Fire", Tag::short_(static_cast<std::int16_t>(m.activity.arrow_fire)));
        out.set("Health", Tag::float_(m.health));
        out.set("AbsorptionAmount", Tag::float_(0.f));
        out.set("HurtTime", Tag::short_(m.traits.restored_hurt ? m.traits.restored_hurt : m.hurt_time));
        out.set("DeathTime", Tag::short_(m.death_time));
        out.set("Lifetime", Tag::int_(m.saved_lifetime()));
    } else {
        const auto& p = e.animal();
        const auto& clock = p.timers;
        const auto traits = e.animal_traits();
        rotation.push(Tag::float_(traits.body_yaw(p.activity.yaw)));
        rotation.push(Tag::float_(traits.pitch));
        out.set("Rotation", std::move(rotation));
        if (clock.no_ai) out.set("NoAI", Tag::boolean(true));
        if (p.no_gravity) out.set("NoGravity", Tag::boolean(true));
        out.set("PersistenceRequired", Tag::boolean(traits.persistent));
        out.set("Air", Tag::short_(static_cast<std::int16_t>(e.air)));
        out.set("Fire", Tag::short_(static_cast<std::int16_t>(clock.arrow_fire)));
        out.set("Health", Tag::float_(e.animal_health()));
        out.set("AbsorptionAmount", Tag::float_(0.f));
        out.set("HurtTime", Tag::short_(p.restored_hurt ? p.restored_hurt : p.snow_contact.value_or(p.injury.hurt_time)));
        out.set("DeathTime", Tag::short_(p.injury.death_time));
    }
    write_attacker(out, e);
    out.set("Invulnerable", Tag::boolean(false));
    out.set("CanPickUpLoot", Tag::boolean(false));
    out.set("LeftHanded", Tag::boolean(e.kind == EntityKind::endermite ?
                                     e.endermite().traits.left_handed : e.animal_traits().left_handed));
    out.set("FallFlying", Tag::boolean(false));
    out.set("PortalCooldown", Tag::int_(0));
    auto brain = Tag::compound();
    brain.set("memories", Tag::compound());
    out.set("Brain", std::move(brain));
    save_effects(out, e, bundle);
    if (e.kind == EntityKind::endermite) {
        if (bundle.protocol == 769) {
            empty_slots(out, "Hand", 2);
            empty_slots(out, "Armor", 4);
        }
        return true;
    }
    const auto& p = e.animal();
    const auto& clock = p.timers;
    out.set("Age", Tag::int_(clock.age));
    out.set("ForcedAge", Tag::int_(p.forced_age));
    out.set("InLove", Tag::int_(clock.in_love));
    if (p.love_cause) out.set("LoveCause", cause(*p.love_cause));
    if (bundle.protocol == 769) {
        empty_slots(out, "Hand", 2);
        empty_slots(out, "Armor", 4);
        if (e.kind == EntityKind::pig) out.set("Saddle", Tag::boolean(!p.pig.read().saddle.empty()));
    } else if (e.kind != EntityKind::sheep) {
        out.set("variant", Tag::string(std::string(variants.at(std::to_underlying(p.variant)))));
    }
    if (e.kind == EntityKind::chicken) {
        out.set("EggLayTime", Tag::int_(*clock.egg_lay_time));
        out.set("IsChickenJockey", Tag::boolean(false));
    }
    if (e.kind == EntityKind::sheep) {
        out.set("Color", Tag::byte(static_cast<std::int8_t>(p.wool_color)));
        out.set("Sheared", Tag::boolean(p.sheared));
    }
    if (e.kind == EntityKind::pig) {
        const auto& ride = p.pig.read();
        if (ride.silent) out.set("Silent", Tag::boolean(true));
        if (bundle.protocol == 772) {
            if (!ride.saddle.empty()) {
                if (!stacks.save) return false;
                auto gear = Tag::compound();
                auto saddle = stacks.save(ride.saddle);
                if (!saddle || (stacks.load && stacks.load(*saddle) != ride.saddle)) return false;
                gear.set("saddle", std::move(*saddle));
                out.set("equipment", std::move(gear));
            }
            if (ride.drop != (ride.saddle.empty() ? 0.f : .085f)) {
                auto chances = Tag::compound();
                chances.set("saddle", Tag::float_(ride.drop));
                out.set("drop_chances", std::move(chances));
            }
        }
    }
    return true;
}

std::optional<Entity> read(const Tag& source, EntityKind species, entity::Uuid uuid, contracts::EntityId id,
                           contracts::ChunkPos slot, const VersionBundle& bundle, contracts::DimensionId level,
                           const projectiles::Stacks& stacks) {
    const bool mite = species == EntityKind::endermite;
    if (!active(bundle, level) || (!mite && !gameplay::animal_species(species))) return {};
    const auto feet = vector(source.find("Pos"));
    const auto speed = vector(source.find("Motion"));
    if (!feet || !contracts::within_border(*feet) || !gameplay::entity_level(bundle, bundle.shape(level), feet->y) ||
        contracts::chunk_of(contracts::block_of(*feet)) != slot || !speed || !gameplay::valid_velocity(*speed)) return {};
    Entity e(species);
    e.assign_spawn_id(id);
    e.uuid = uuid;
    e.position = *feet;
    e.velocity = *speed;
    // complete() checks every source type and value against the writer.
    // Absent or wrongly typed input cannot silently become a default.
    const auto number = [&](std::string_view field, TagType type) -> std::int32_t {
        const auto* tag = source.find(field);
        return tag && tag->type() == type ? static_cast<std::int32_t>(tag->integer()) : 0;
    };
    e.on_ground = number("OnGround", TagType::byte_) != 0;
    e.air = number("Air", TagType::short_);
    e.frozen_ticks = number("TicksFrozen", TagType::int_);
    const auto* distance = source.find(bundle.protocol == 769 ? "FallDistance" : "fall_distance");
    if (!distance || distance->type() != (bundle.protocol == 769 ? TagType::float_ : TagType::double_)) return {};
    e.fall_distance = distance->real();
    const auto* health = source.find("Health");
    if (!health || health->type() != TagType::float_) return {};
    const auto hp = static_cast<float>(health->real());
    if (mite) {
        // A region has no native random stream. Allocate one in logical
        // ID order, as for a newly imported member of the herd.
        e.seeded = true;
        e.own_random = gameplay::animal::birth_random(id);
        auto& m = e.endermite();
        m.set_lifetime(number("Lifetime", TagType::int_));
        m.traits.no_ai = number("NoAI", TagType::byte_) != 0;
        m.traits.no_gravity = number("NoGravity", TagType::byte_) != 0;
        m.health = hp;
        const auto hurt = static_cast<std::uint8_t>(number("HurtTime", TagType::short_));
        if (hp > 0) m.traits.restored_hurt = hurt;
        else m.hurt_time = hurt;
        m.death_time = static_cast<std::uint8_t>(number("DeathTime", TagType::short_));
        m.activity.arrow_fire = static_cast<std::uint16_t>(std::max(0, number("Fire", TagType::short_)));
        if (!read_traits(source, e) || !read_effects(source, e, bundle) || !read_attacker(source, e, bundle)) return {};
        if (!supported(e, bundle, level) || !complete(source, e, bundle, stacks)) return {};
        return e;
    }
    auto& p = e.animal();
    p.timers.age = number("Age", TagType::int_);
    p.timers.no_ai = number("NoAI", TagType::byte_) != 0;
    p.no_gravity = number("NoGravity", TagType::byte_) != 0;
    if (!p.timers.no_ai) {
        using enum gameplay::animal::BreedOrigin;
        p.activity.origin = p.timers.age < 0 ? born :
            gameplay::local_origin(species, level, species == EntityKind::cow ? mobile : walking_flock);
    }
    p.timers.in_love = number("InLove", TagType::int_);
    p.forced_age = number("ForcedAge", TagType::int_);
    if (const auto* tag = source.find("LoveCause")) {
        p.love_cause = read_cause(*tag);
        if (!p.love_cause) return {};
    }
    if (species == EntityKind::pig) {
        gameplay::PigRide ride;
        ride.silent = number("Silent", TagType::byte_) != 0;
        if (bundle.protocol == 769) {
            if (number("Saddle", TagType::byte_)) ride.saddle = {gameplay::items::saddle, 1};
        } else {
            if (const auto* gear = source.find("equipment")) {
                if (gear->type() != TagType::compound || !stacks.load) return {};
                const auto* field = gear->find("saddle");
                if (!field || field->type() != TagType::compound) return {};
                const auto saddle = stacks.load(*field);
                if (!saddle || saddle->empty()) return {};
                ride.saddle = *saddle;
                ride.drop = .085f;
            }
            if (const auto* chances = source.find("drop_chances")) {
                if (chances->type() != TagType::compound) return {};
                const auto* field = chances->find("saddle");
                if (!field || field->type() != TagType::float_) return {};
                ride.drop = static_cast<float>(field->real());
            }
        }
        if (!ride.valid()) return {};
        if (ride.active()) p.pig.edit() = std::move(ride);
    }
    if (species == EntityKind::chicken) p.timers.egg_lay_time = number("EggLayTime", TagType::int_);
    if (species == EntityKind::sheep) {
        const auto color = number("Color", TagType::byte_);
        if (color < 0 || color > 15) return {};
        p.wool_color = static_cast<std::uint8_t>(color);
        p.sheared = number("Sheared", TagType::byte_) != 0;
    } else if (bundle.protocol == 772) {
        const auto* value = source.find("variant");
        if (!value || value->type() != TagType::string) return {};
        const auto found = std::ranges::find(variants, value->text());
        if (found == variants.end()) return {};
        p.variant = static_cast<AnimalVariant>(found - variants.begin());
    }
    const auto maximum = static_cast<float>(gameplay::AnimalInjury::maximum(species));
    // A past wound without a protection window has no remaining impact
    // amount on disk. Use its cumulative loss as the inert native value.
    if (!e.set_animal_health(hp, maximum - hp)) return {};
    if (!read_traits(source, e)) return {};
    // Frozen, immediately after loading a saved column, both servers
    // accept a new weaker hit while the previous HurtTime is still 10.
    const auto hurt = static_cast<std::uint8_t>(number("HurtTime", TagType::short_));
    if (hp > 0) p.restored_hurt = hurt;
    else p.injury.hurt_time = hurt;
    p.injury.death_time = static_cast<std::uint8_t>(number("DeathTime", TagType::short_));
    p.timers.arrow_fire = static_cast<std::uint16_t>(std::max(0, number("Fire", TagType::short_)));
    if (!read_effects(source, e, bundle) || !read_attacker(source, e, bundle)) return {};
    if (!supported(e, bundle, level) || !complete(source, e, bundle, stacks)) return {};
    return e;
}

} // namespace circuit::server::anvil::livestock
