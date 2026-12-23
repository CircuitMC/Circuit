// SPDX-License-Identifier: AGPL-3.0-only
#include "egg_data.hpp"
#include "cat_data.hpp"
#include "item_text.hpp"
#include <circuit/gameplay/creature_egg.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>

namespace circuit::server {
namespace {
using gameplay::EntityKind;
using protocol::nbt::TagType;

std::optional<EntityKind> egg_kind(std::string_view name) {
    for (const auto& mob : gameplay::ground_mobs)
        if (name == mob.type || name == mob.type.substr(10)) return mob.kind;
    for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::endermite,
                      EntityKind::zombie, EntityKind::drowned, EntityKind::zombified_piglin, EntityKind::skeleton,
                      EntityKind::husk, EntityKind::wither_skeleton,
                      EntityKind::stray, EntityKind::bogged, EntityKind::cod, EntityKind::salmon,
                      EntityKind::tropical_fish, EntityKind::pufferfish}) {
        const auto id = gameplay::entity_kind_name(kind);
        if (id == name || (id.starts_with("minecraft:") && id.substr(10) == name)) return kind;
    }
    return {};
}

bool creature_field(gameplay::EggData& data, int protocol, std::string_view key, const protocol::nbt::Tag& value) {
    auto& out = data.creature;
    const auto kind = data.kind;
    using enum EntityKind;
    if (kind == cat && cat_data::field(out.cat, key, value)) {
        if (key == "variant") out.cat_variant = true;
        return true;
    }
    if (key == "Health" && value.type() == TagType::float_) {
        out.health = static_cast<float>(value.real());
    } else if ((kind == slime || kind == magma_cube) && key == "Size" && value.type() == TagType::int_) {
        out.slime_size = static_cast<std::uint8_t>(1 + std::clamp<std::int64_t>(value.integer(), 0, 126));
    } else if (kind == creeper && key == "Fuse" && value.type() == TagType::short_) {
        out.fuse = static_cast<std::int16_t>(value.integer());
    } else if (kind == creeper && key == "ExplosionRadius" && value.type() == TagType::byte_) {
        out.radius = static_cast<std::uint8_t>(value.integer());
    } else if (kind == ghast && key == "ExplosionPower" && value.type() == TagType::byte_) {
        out.power = static_cast<std::uint8_t>(value.integer());
    } else if (kind == salmon && key == "type" && value.type() == TagType::string) {
        if (value.text() == "small") out.pattern = 0;
        else if (value.text() == "medium") out.pattern = 1;
        else if (value.text() == "large") out.pattern = 2;
        else return false;
    } else if (kind == tropical_fish && key == "Variant" && value.type() == TagType::int_) {
        const auto code = static_cast<std::int32_t>(value.integer());
        out.pattern = protocol == 772 ? contracts::normalized_tropical_variant(code) : code;
    } else if (kind == pufferfish && key == "PuffState" && value.type() == TagType::int_) {
        if (value.integer() < 0 || value.integer() > 2) return false;
        out.puff = static_cast<std::uint8_t>(value.integer());
    } else {
        if (value.type() != TagType::byte_ || (value.integer() != 0 && value.integer() != 1)) return false;
        const bool flag = value.integer() != 0;
        if (key == "Silent") out.silent = flag;
        else if (key == "Invulnerable") out.invulnerable = flag;
        else if (key == "Glowing") out.glowing = flag;
        else if (key == "LeftHanded") out.left_handed = flag;
        else if (key == "CanJoinRaid" && kind == witch) out.can_join_raid = flag;
        else if (key == "IsBaby") out.baby = flag;
        else if (key == "CanPickUpLoot") out.pick_up = flag;
        else if (key == "CanBreakDoors") out.break_doors = flag;
        else if (key == "sheared" && kind == bogged) out.sheared = flag;
        else if (key == "wasOnGround" && (kind == slime || kind == magma_cube)) out.was_on_ground = flag;
        else if (key == "PlayerCreated" && kind == iron_golem) out.player_created = flag;
        else if (key == "powered" && kind == creeper) out.powered = flag;
        else if (key == "ignited" && kind == creeper) out.ignited = flag;
        else if (key == "FromBucket" && gameplay::fish_species(kind) != contracts::FishSpecies::none)
            out.from_bucket = flag;
        else return false;
    }
    return true;
}

std::optional<contracts::AnimalVariant> egg_variant(std::string_view id) {
    if (id.starts_with("minecraft:")) id.remove_prefix(10);
    if (id == "cold") return contracts::AnimalVariant::cold;
    if (id == "temperate") return contracts::AnimalVariant::temperate;
    if (id == "warm") return contracts::AnimalVariant::warm;
    return {};
}
} // namespace

std::optional<gameplay::EggData> egg_data(const protocol::ComponentCodec& codec,
                                         const protocol::ComponentContext& ctx,
                                         const contracts::ComponentPatch& patch) {
    const auto type = gameplay::EggData::component(codec.protocol());
    if (!type || patch.protocol() != codec.protocol() || codec.type_id("entity_data") != type) return {};
    const auto fields = patch.added();
    const auto field = std::ranges::find(fields, *type, &contracts::ComponentPatch::Added::type);
    if (field == fields.end()) return {};
    const auto tag = codec.to_save(*type, field->value, ctx);
    if (!tag || tag->type() != TagType::compound || codec.from_save(*type, *tag, ctx) != field->value) return {};
    const auto* id = tag->find("id");
    const auto kind = id && id->type() == TagType::string ? egg_kind(id->text()) : std::nullopt;
    if (!kind) return {};
    gameplay::EggData result;
    result.kind = *kind;
    const bool farm = gameplay::animal_species(*kind).has_value();
    const bool extended = gameplay::creature_egg(*kind);
    for (std::size_t i = 0; i < tag->keys().size(); ++i) {
        const auto& key = tag->keys()[i];
        const auto& value = tag->items()[i];
        if (key == "id") continue;
        if (key == "CustomName") {
            const auto name = gameplay::AnimalName::custom_name;
            auto text = item_metadata::text_value(codec, name, value, ctx);
            if (!text) return {};
            result.name = contracts::ComponentPatch::make(codec.protocol(), {{name, std::move(*text)}}, {}, {});
            if (!gameplay::AnimalName::valid_text(result.name)) return {};
        } else if (key == "CustomNameVisible" || key == "PersistenceRequired" || key == "NoAI" || key == "NoGravity") {
            if (value.type() != TagType::byte_ || (value.integer() != 0 && value.integer() != 1)) return {};
            const bool flag = value.integer() != 0;
            if (key == "CustomNameVisible") result.visible = flag;
            if (key == "PersistenceRequired") result.persistent = flag;
            if (key == "NoAI") result.no_ai = flag;
            if (key == "NoGravity") result.no_gravity = flag;
        } else if (farm && key == "Age" && value.type() == TagType::int_) {
            result.age = static_cast<std::int32_t>(value.integer());
        } else if (farm && *kind != EntityKind::sheep && key == "variant" && value.type() == TagType::string) {
            const auto variant = egg_variant(value.text());
            if (!variant) return {};
            // In 769 this field survives on the item but has no effect on the animal.
            if (codec.protocol() == 772) result.variant = variant;
        } else if (*kind == EntityKind::sheep && key == "Color" && value.type() == TagType::byte_) {
            if (value.integer() < 0 || value.integer() > 15) return {};
            result.color = static_cast<std::uint8_t>(value.integer());
        } else if (*kind == EntityKind::chicken && key == "EggLayTime" && value.type() == TagType::int_) {
            result.egg_lay_time = static_cast<std::int32_t>(value.integer());
        } else if (*kind == EntityKind::endermite && key == "Lifetime" && value.type() == TagType::int_) {
            if (value.integer() < 0 || value.integer() >= gameplay::EndermitePayload::expires) return {};
            result.lifetime = static_cast<std::uint16_t>(value.integer());
        } else if (extended) {
            if (!creature_field(result, codec.protocol(), key, value)) return {};
        } else {
            // The stack can still be stored. Never turn an unhandled
            // payload into a different, partially configured animal.
            return {};
        }
    }
    if (extended && !gameplay::valid_creature_egg(result, codec.protocol())) return {};
    return result;
}

} // namespace circuit::server
