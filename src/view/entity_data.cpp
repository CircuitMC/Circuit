// SPDX-License-Identifier: AGPL-3.0-only
#include "entity_data.hpp"
#include "../server/anvil_locator.hpp"
#include "../server/anvil_tags.hpp"
#include "../server/storage_order.hpp"
#include "../server/anvil_animals.hpp"
#include "../server/anvil_fish.hpp"
#include "../server/anvil_village.hpp"
#include "../server/anvil_undead.hpp"
#include "../server/anvil_equipped.hpp"
#include <utility>
#include "../server/functions.hpp"
#include <circuit/runtime/engine.hpp>
#include <algorithm>

namespace circuit::view {
namespace {
using gameplay::Entity;
using gameplay::EntityKind;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using server::anvil::projectiles::Projection;

Tag uuid(std::uint64_t high, std::uint64_t low) {
    return Tag::int_array({static_cast<std::int32_t>(high >> 32), static_cast<std::int32_t>(high),
                           static_cast<std::int32_t>(low >> 32), static_cast<std::int32_t>(low)});
}

Tag coordinates(contracts::Vec3 point) {
    auto out = Tag::list(TagType::double_);
    for (double n : {point.x, point.y, point.z}) out.push(Tag::double_(n));
    return out;
}

void rotation(Tag& out, float yaw, float pitch) {
    auto angles = Tag::list(TagType::float_);
    angles.push(Tag::float_(yaw));
    angles.push(Tag::float_(pitch));
    out.set("Rotation", std::move(angles));
}

Tag common(const Entity& entity, int protocol) {
    auto out = Tag::compound();
    out.set("Pos", coordinates(entity.position));
    out.set("Motion", coordinates(entity.velocity));
    if (protocol == 769) out.set("FallDistance", Tag::float_(static_cast<float>(entity.fall_distance)));
    else out.set("fall_distance", Tag::double_(entity.fall_distance));
    out.set("Air", Tag::short_(static_cast<std::int16_t>(entity.air)));
    out.set("OnGround", Tag::boolean(entity.on_ground));
    out.set("UUID", uuid(entity.uuid.high, entity.uuid.low));
    if (entity.frozen_ticks > 0) out.set("TicksFrozen", Tag::int_(entity.frozen_ticks));
    if (!entity.own_tag_slot()) server::anvil::write_entity_tags(out, entity.labels);
    return out;
}

// Select just one tracked field. A complete living record also needs
// untracked goals, attributes and memories and must not be reconstructed.
std::optional<Tag> living(const Entity& e, std::string_view key, const contracts::VersionBundle& bundle,
                          const Projection& writer) {
    if (key.empty() || !e.supports_animal_name(bundle)) return {};
    if (key == "Air" && !std::in_range<std::int16_t>(e.air)) return {};
    auto root = common(e, bundle.protocol);
    const auto one = [&](const Tag* value) {
        auto result = Tag::compound();
        if (value) result.set(std::string(key), *value);
        return result;
    };
    if (const auto* field = root.find(key)) return one(field);
    if (key == "TicksFrozen" || key == "FallDistance" || key == "fall_distance") return Tag::compound();
    if (key == "CustomNameVisible" && e.animal_name_visible()) return one(&root.set("CustomNameVisible", Tag::boolean(true)));
    if (key == "CustomNameVisible") return Tag::compound();
    if (gameplay::equipped_kind(e.kind)) {
        if (!server::anvil::equipped::project(root, e, bundle, writer.item)) return {};
        return server::storage_order(one(root.find(key)), false);
    }
    if (e.village_family()) {
        constexpr std::string_view tracked[]{
            "Rotation", "Health", "HurtTime", "DeathTime", "Fire", "LeftHanded", "CanPickUpLoot",
            "PersistenceRequired", "Invulnerable", "Silent", "Glowing", "NoAI", "NoGravity", "Tags",
            "IsBaby", "CanBreakDoors", "DrownedConversionTime", "InWaterTime", "ConversionTime",
            "ConversionPlayer", "VillagerData", "Xp", "Offers", "Gossips", "Inventory", "FoodLevel",
            "Age", "ForcedAge", "LastRestock", "LastGossipDecay", "RestocksToday", "Brain",
            "SleepingX", "SleepingY", "SleepingZ", "sleeping_pos", "HandItems", "ArmorItems", "equipment",
            "HandDropChances", "ArmorDropChances", "drop_chances", "active_effects", "attributes",
            "HurtByTimestamp", "AbsorptionAmount", "FallFlying"
        };
        if (std::ranges::find(tracked, key) == std::end(tracked) ||
            !server::anvil::village::project(root, e, bundle, writer.item)) return {};
        return server::storage_order(one(root.find(key)), false);
    }
    if (e.fish_family()) {
        constexpr std::string_view fields[]{
            "Rotation", "Health", "HurtTime", "DeathTime", "Fire", "FromBucket", "LeftHanded",
            "NoAI", "NoGravity", "Silent", "Invulnerable", "Glowing", "PersistenceRequired",
            "type", "Variant", "PuffState", "Tags", "attributes"
        };
        if (std::ranges::find(fields, key) == std::end(fields)) return {};
        const auto& f = e.fish();
        // A live wound has an active clock. A surviving fish loaded from a
        // region can instead have the saved counter without live damage.
        if (key == "HurtTime")
            return one(&root.set("HurtTime", Tag::short_(f.restored_hurt ? f.restored_hurt : f.hurt_time)));
        server::anvil::fish::write(root, e, bundle, key == "Tags");
        return one(root.find(key));
    }
    if (e.undead_family()) {
        if (!server::anvil::undead::project(root, e, bundle, writer.item)) return {};
        return server::storage_order(one(root.find(key)), false);
    }
    constexpr std::string_view tracked[]{
        "Rotation", "Health", "HurtTime", "DeathTime", "NoAI", "NoGravity", "PersistenceRequired",
        "LeftHanded", "Lifetime", "Age", "ForcedAge", "InLove", "LoveCause", "variant", "EggLayTime",
        "Color", "Sheared", "active_effects", "Saddle", "Silent", "equipment", "drop_chances", "attributes"
    };
    if (std::ranges::find(tracked, key) == std::end(tracked)) return {};
    if (gameplay::animal_species(e.kind) && (e.animal().variant > contracts::AnimalVariant::cold ||
        (e.kind == EntityKind::chicken && !e.animal().timers.egg_lay_time))) return {};
    if (!server::anvil::livestock::write(root, e, bundle, {{}, writer.item, {}, {}})) return {};
    if (const auto* value = root.find(key); value && key == "active_effects") {
        if (value->items().size() > 1) return {};
        return server::storage_order(one(value), false);
    }
    return one(root.find(key));
}

std::optional<Tag> drop(const Entity& entity, std::string_view key, int protocol, const Projection& writer) {
    const auto& item = entity.item();
    // Older ordinary drops may lack provenance. Owner alone does not
    // establish whether the entity had a Thrower.
    const auto source = entity.item_thrower();
    if (!item.command_summon && !source && (key.empty() || key == "Thrower")) return {};
    auto out = common(entity, protocol);
    rotation(out, item.rotation.yaw, item.rotation.pitch);
    out.set("Fire", Tag::short_(static_cast<std::int16_t>(item.fire)));
    out.set("Invulnerable", Tag::boolean(false));
    out.set("PortalCooldown", Tag::int_(item.portal.cooldown));
    if (item.no_gravity) out.set("NoGravity", Tag::boolean(true));
    out.set("Health", Tag::short_(static_cast<std::int16_t>(item.health)));
    out.set("Age", Tag::short_(static_cast<std::int16_t>(item.age)));
    out.set("PickupDelay", Tag::short_(static_cast<std::int16_t>(item.pickup_delay)));
    if (const auto owner = entity.item_owner()) out.set("Owner", uuid(owner->hi, owner->lo));
    if (source) out.set("Thrower", uuid(source->high, source->low));
    if (key.empty() || key == "Item") {
        auto saved = writer.item(item.stack);
        if (!saved) return {};
        out.set("Item", std::move(*saved));
    }
    return server::storage_order(out, false, false);
}
} // namespace

bool entity_reads_ready(const server::CommandSource& source, const contracts::CommandQueue& commands) {
    return source.entity_reads_ready(commands);
}

std::expected<std::optional<Entity>, server::EntityTargetError> resolve_data_entity(
    std::string_view token, contracts::Vec3 origin, const server::CommandSource& source,
    const contracts::CommandQueue& commands, const protocol::ContentTables& tables) {
    const bool ready = !source.moving && entity_reads_ready(source, commands);
    auto matches = server::match_entity_targets(token, tables, ready ? &source.engine : nullptr,
                                                 source.level, origin);
    if (!matches) return std::unexpected(matches.error());
    if (matches->empty()) return std::nullopt;
    const auto& ref = matches->front();
    auto actor = source.engine.entity(ref.dimension, ref.id);
    if (!actor || actor->uuid != ref.uuid) return std::unexpected(server::EntityTargetError::unavailable);
    return actor;
}

std::optional<Tag> entity_fields(const Entity& entity, std::string_view key,
    const contracts::VersionBundle& bundle, const Projection& writer) {
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772) || entity.returns ||
        entity.uuid == entity::Uuid{} || !entity.matches_kind() || !writer.item || !writer.block) return {};
    // Identity and position do not depend on a complete inventory,
    // rider tree or projectile launch record.
    if (key == "UUID" || key == "Pos" || key == "Motion") {
        auto root = Tag::compound();
        if (key == "UUID") root.set("UUID", uuid(entity.uuid.high, entity.uuid.low));
        else root.set(std::string(key), coordinates(key == "Pos" ? entity.position : entity.velocity));
        return root;
    }
    if (key == "locator_bar_icon" && entity.waypoint_source() && entity.supports_locator(bundle)) {
        auto value = Tag::compound();
        if (entity.locator.read().icon.active()) {
            auto fields = Tag::compound();
            server::anvil::locator::write(fields, entity.locator.read());
            value.set("locator_bar_icon", *fields.find(key));
        }
        return value;
    }
    if (key == "Tags" && !entity.own_tag_slot()) {
        auto value = Tag::compound();
        server::anvil::write_entity_tags(value, entity.labels);
        return value;
    }
    if (entity.kind == EntityKind::item) return drop(entity, key, bundle.protocol, writer);
    if (entity.fish_family() && (!entity.supports_fish(bundle) ||
        !entity.fish().valid(gameplay::fish_species(entity.kind)))) return {};
    if (gameplay::animal_species(entity.kind) || entity.kind == EntityKind::endermite ||
        entity.undead_family() || entity.village_family() || entity.fish_family() || gameplay::equipped_kind(entity.kind))
    {
        auto result = living(entity, key, bundle, writer);
        if (result && key == "attributes" && entity.locator.read().transmit) {
            if (!entity.supports_locator(bundle)) return {};
            auto ranges = entity.locator.read();
            ranges.icon = {};
            server::anvil::locator::write(*result, ranges);
            return server::storage_order(*result, false);
        }
        return result;
    }
    auto root = server::anvil::projectiles::inspect(entity, bundle, writer);
    if (!root || (root->missing_launch && (key.empty() || key == "HasBeenShot" || key == "Fire"))) return {};
    return std::move(root->fields);
}

} // namespace circuit::view
