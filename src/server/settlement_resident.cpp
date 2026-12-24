// SPDX-License-Identifier: AGPL-3.0-only
#include "settlement_resident.hpp"
#include <circuit/contracts/cat.hpp>
#include <algorithm>
#include <cmath>
#include <set>

namespace circuit::server {
namespace {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

struct Species {
    std::string_view name;
    EntityKind kind;
    float health, speed;
};
constexpr Species kinds[]{
    {"minecraft:cat", EntityKind::cat, 10, .3f},
    {"minecraft:cow", EntityKind::cow, 10, .2f},
    {"minecraft:pig", EntityKind::pig, 10, .25f},
    {"minecraft:sheep", EntityKind::sheep, 8, .23f},
    {"minecraft:iron_golem", EntityKind::iron_golem, 100, .25f},
};

bool list(const Tag& tag, TagType type, std::size_t count) {
    return tag.type() == TagType::list && tag.items().size() == count && tag.element() == type;
}

bool text(const Tag* tag, std::string_view name) {
    return tag && tag->type() == TagType::string && tag->text() == name;
}

// Older templates record the complete base profile. The only additional
// value in this profile is the follow-range modifier, including signed zero.
bool attributes(const Tag& values, const Species& type, std::optional<double>& bonus) {
    if (values.type() != TagType::list || values.items().size() > 7) return false;
    std::set<std::string_view> seen;
    for (const auto& attr : values.items()) {
        const auto* key = attr.find("id");
        const auto* base = attr.find("base");
        const auto* modifiers = attr.find("modifiers");
        if (!key || key->type() != TagType::string || !base || base->type() != TagType::double_ ||
            attr.keys().size() != (modifiers ? 3u : 2u) || !seen.insert(key->text()).second) return false;
        const auto& name = key->text();
        double expected{};
        if (name == "minecraft:follow_range") expected = 16.;
        else if (name == "minecraft:max_health") expected = type.health;
        else if (name == "minecraft:knockback_resistance") expected = type.kind == EntityKind::iron_golem;
        else if (name == "minecraft:movement_speed") expected = type.speed;
        else if (name != "minecraft:armor" && name != "minecraft:armor_toughness" &&
                 name != "minecraft:attack_knockback") return false;
        if (expected != base->real()) return false;
        if (!modifiers) continue;
        if (name != "minecraft:follow_range" || !list(*modifiers, TagType::compound, 1)) return false;
        const auto& modifier = modifiers->items().front();
        const auto* amount = modifier.find("amount");
        if (modifier.keys().size() != 3 || !text(modifier.find("id"), "minecraft:random_spawn_bonus") ||
            !text(modifier.find("operation"), "add_multiplied_base") || !amount ||
            amount->type() != TagType::double_ || !std::isfinite(amount->real())) return false;
        bonus = amount->real();
    }
    return true;
}

bool flag(const Tag& tag, bool& out) {
    if (tag.type() != TagType::byte_ || (tag.integer() != 0 && tag.integer() != 1)) return false;
    out = tag.integer() != 0;
    return true;
}

bool dye(const Tag& tag) {
    return tag.type() == TagType::byte_ && tag.integer() >= 0 && tag.integer() < 16;
}

bool defaults(std::string_view key, const Tag& tag, const Species& type) {
    if (key == "Dimension" || key == "PortalCooldown" || key == "Age" || key == "ForcedAge" ||
        key == "HurtByTimestamp" || key == "InLove") return tag == Tag::int_(0);
    if (key == "HurtTime" || key == "DeathTime") return tag == Tag::short_(0);
    if (key == "CanPickUpLoot" || key == "Invulnerable" || key == "Leashed" || key == "FallFlying" ||
        (type.kind == EntityKind::pig && key == "Saddle") ||
        (type.kind == EntityKind::cat && key == "Sitting") ||
        (type.kind == EntityKind::iron_golem && key == "PlayerCreated")) return tag == Tag::boolean(false);
    if (key == "Air") return tag == Tag::short_(300);
    if (key == "fall_distance") return tag == Tag::double_(0.);
    if (key == "AbsorptionAmount" || key == "FallDistance") return tag == Tag::float_(0);
    if (key == "Health") return tag == Tag::float_(type.health);
    if (key == "HandItems" || key == "ArmorItems")
        return list(tag,TagType::compound,key == "ArmorItems" ? 4 : 2) &&
            std::ranges::all_of(tag.items(),[](const Tag& item) { return item.keys().empty(); });
    if (key == "HandDropChances" || key == "ArmorDropChances")
        return list(tag,TagType::float_,key == "ArmorDropChances" ? 4 : 2) &&
            std::ranges::all_of(tag.items(),[](const Tag& value) { return value.real() == .085f; });
    return type.kind == EntityKind::cat && key == "OwnerUUID" && text(&tag, "");
}

std::optional<Entity> create(const Tag& body, Vec3 feet, float yaw, gameplay::LevelRandom& random,
                             const VersionBundle& bundle) {
    if (body.type() != TagType::compound || !bundle.rules || bundle.rules->id != portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772) || !within_border(feet) ||
        !bundle.world.contains_position_y(feet.y) || !(std::abs(yaw) < 360.f)) return {};
    const auto* id = body.find("id");
    if (!id || id->type() != TagType::string) return {};
    const auto* type = std::ranges::find(kinds, id->text(), &Species::name);
    if (type == std::end(kinds))
        return equipped_resident(body,feet,yaw,random,bundle);
    const bool cat = type->kind == EntityKind::cat;
    const bool sheep = type->kind == EntityKind::sheep;
    Entity actor{type->kind};
    actor.position = feet;
    gameplay::AnimalTraits traits;
    traits.mobile = true;
    traits.yaw = yaw;
    traits.persistent = false;
    bool cooled = false;
    for (const auto& key : body.keys()) {
        const auto& tag = *body.find(key);
        if (key == "id") continue;
        // UUID and absolute position belong to the authoring world.
        if (key == "UUID") {
            if (tag.type() != TagType::int_array || tag.array().size() != 4) return {};
        } else if (key == "Pos" || key == "Motion") {
            if (!list(tag,TagType::double_,3)) return {};
            const auto& vec = tag.items();
            if (!std::ranges::all_of(vec,[](const Tag& v){return std::isfinite(v.real());})) return {};
            if (key == "Motion") actor.velocity = {vec[0].real(), vec[1].real(), vec[2].real()};
        } else if (key == "Rotation") {
            if (!list(tag,TagType::float_,2) || !std::isfinite(tag.items().front().real())) return {};
            traits.pitch = static_cast<float>(tag.items().back().real());
        } else if (key == "attributes") {
            if (!attributes(tag,*type,traits.follow_bonus)) return {};
        } else if (key == "Fire") {
            if (tag.type() != TagType::short_ || (tag.integer() != -1 && tag.integer() != 0)) return {};
            cooled = bundle.protocol == 769 && tag.integer() == -1;
        } else if (key == "LeftHanded") {
            if (!flag(tag, traits.left_handed)) return {};
        } else if (key == "PersistenceRequired") {
            if (!flag(tag, traits.persistent)) return {};
        } else if (key == "OnGround") {
            if (!flag(tag, actor.on_ground)) return {};
        } else if (cat && key == "variant") {
            const auto found = std::ranges::find(cat_variants,tag.text());
            if (tag.type() != TagType::string || found == cat_variants.end()) return {};
            actor.mob().edit_cat().profile.variant = static_cast<CatVariant>(found - cat_variants.begin());
        } else if (cat && key == "CatType") {
            if (tag.type() != TagType::int_ || tag.integer() < 0 ||
                tag.integer() >= static_cast<int>(cat_variants.size()) ||
                !text(body.find("variant"),cat_variants[tag.integer()])) return {};
        } else if (cat && key == "CollarColor") {
            if (!dye(tag)) return {};
            actor.mob().edit_cat().profile.collar = static_cast<std::uint8_t>(tag.integer());
        } else if (sheep && key == "Color") {
            if (!dye(tag)) return {};
            actor.animal().wool_color = static_cast<std::uint8_t>(tag.integer());
        } else if (sheep && key == "Sheared") {
            bool sheared{};
            if (!flag(tag,sheared)) return {};
            actor.animal().sheared = sheared;
        } else if (!defaults(key,tag,*type)) return {};
    }
    if (!traits.valid() || !gameplay::valid_velocity(actor.velocity)) return {};
    if (cat || type->kind == EntityKind::iron_golem) {
        auto& mob = actor.mob();
        mob.health = type->health;
        mob.persistent = traits.persistent;
        mob.left_handed = traits.left_handed;
        mob.follow_bonus = traits.follow_bonus;
        mob.yaw = mob.head_yaw = yaw;
        mob.pitch = traits.pitch;
        if (cat) {
            auto& state = mob.edit_cat();
            state.cooled = cooled;
            state.speed_attribute = body.find("attributes") != nullptr;
        }
    } else {
        using enum gameplay::animal::BreedOrigin;
        auto& activity = actor.animal().activity;
        actor.animal().timers.no_ai = false;
        activity.origin = type->kind == EntityKind::cow ? mobile : walking_flock;
        activity.yaw = traits.steering_yaw();
        if (!actor.set_animal_traits(traits)) return {};
    }
    auto trial = random;
    actor.seeded = true;
    actor.own_random = gameplay::LevelRandom(trial.next_long()).state();
    if (gameplay::entity_payload_fault(actor)) return {};
    random = trial;
    return actor;
}
} // namespace

std::optional<gameplay::Entity> settlement_resident(
    const protocol::nbt::Tag& body, contracts::Vec3 feet, float yaw, gameplay::LevelRandom& random,
    const contracts::VersionBundle& bundle) {
    return create(body,feet,yaw,random,bundle);
}
} // namespace circuit::server
