// SPDX-License-Identifier: AGPL-3.0-only
#include "egg_data.hpp"
#include "item_text.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>

namespace circuit::server {
namespace {
using gameplay::EntityKind;
using protocol::nbt::TagType;

std::optional<EntityKind> egg_kind(std::string_view name) {
    for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::endermite}) {
        const auto id = gameplay::entity_kind_name(kind);
        if (id == name || (id.starts_with("minecraft:") && id.substr(10) == name)) return kind;
    }
    return {};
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
    const bool farm = *kind != EntityKind::endermite;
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
        } else if (!farm && key == "Lifetime" && value.type() == TagType::int_) {
            if (value.integer() < 0 || value.integer() >= gameplay::EndermitePayload::expires) return {};
            result.lifetime = static_cast<std::uint16_t>(value.integer());
        } else {
            // The stack can still be stored. Never turn an unhandled
            // payload into a different, partially configured animal.
            return {};
        }
    }
    return result;
}

} // namespace circuit::server
