// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::anvil::living_nbt {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

inline std::optional<contracts::Vec3> coordinates(const Tag* tag) {
    if (!tag || tag->type() != TagType::list || tag->element() != TagType::double_ || tag->items().size() != 3) return {};
    const auto& p = tag->items();
    const contracts::Vec3 point{p[0].real(), p[1].real(), p[2].real()};
    return contracts::finite(point) ? std::optional{point} : std::nullopt;
}

// Recurse only to the depth and width of the expected record. Compound
// key order is immaterial, but list order and all numeric tag types matter.
inline bool same(const Tag& value, const Tag& expected) {
    if (value.type() != expected.type() || value.items().size() != expected.items().size()) return false;
    if (expected.type() == TagType::compound) {
        for (std::size_t i = 0; i < expected.keys().size(); ++i) {
            const auto* field = value.find(expected.keys()[i]);
            if (!field || !same(*field, expected.items()[i])) return false;
        }
        return true;
    }
    if (expected.type() == TagType::list) {
        if (value.element() != expected.element()) return false;
        for (std::size_t i = 0; i < expected.items().size(); ++i)
            if (!same(value.items()[i], expected.items()[i])) return false;
        return true;
    }
    return value == expected;
}

inline void empty_slots(Tag& out, std::string_view part, int count, float chance) {
    auto slots = Tag::list(TagType::compound);
    auto chances = Tag::list(TagType::float_);
    for (int i = 0; i < count; ++i) {
        slots.push(Tag::compound());
        chances.push(Tag::float_(chance));
    }
    out.set(std::string(part) + "Items", std::move(slots));
    out.set(std::string(part) + "DropChances", std::move(chances));
}

enum class AttributeOrder { movement_first, follow_first };

inline Tag attributes(const std::optional<double>& bonus_value, std::optional<double> movement,
                      double follow_range, AttributeOrder order) {
    auto fields = Tag::list(TagType::end);
    const auto speed = [&] {
        auto entry = Tag::compound();
        entry.set("id", Tag::string("minecraft:movement_speed"));
        entry.set("base", Tag::double_(*movement));
        fields.push(std::move(entry));
    };
    if (movement && order == AttributeOrder::movement_first) speed();
    if (bonus_value) {
        auto bonus = Tag::compound();
        bonus.set("id", Tag::string("minecraft:random_spawn_bonus"));
        bonus.set("operation", Tag::string("add_multiplied_base"));
        bonus.set("amount", Tag::double_(*bonus_value));
        auto modifiers = Tag::list(TagType::compound);
        modifiers.push(std::move(bonus));
        auto range = Tag::compound();
        range.set("id", Tag::string("minecraft:follow_range"));
        range.set("base", Tag::double_(follow_range));
        range.set("modifiers", std::move(modifiers));
        fields.push(std::move(range));
    }
    if (movement && order == AttributeOrder::follow_first) speed();
    return fields;
}

inline Tag attributes(const std::optional<double>& bonus_value, std::optional<double> movement,
                      double follow_range, int protocol) {
    return attributes(bonus_value, movement, follow_range, protocol == 769 ?
                      AttributeOrder::movement_first : AttributeOrder::follow_first);
}

// Keep syntax and physical bounds common to all species. A companion
// check after parsing verifies optional defaults and exact scalar types.
inline std::optional<gameplay::Entity> frame(const Tag& source, gameplay::EntityKind species, entity::Uuid uuid,
        contracts::EntityId id, contracts::ChunkPos slot, const contracts::VersionBundle& bundle,
        contracts::DimensionId level) {
    using gameplay::Entity;
    const auto pos = coordinates(source.find("Pos")), motion = coordinates(source.find("Motion"));
    if (!pos || !motion || !contracts::within_border(*pos) || !gameplay::entity_level(bundle, bundle.shape(level), pos->y) ||
        contracts::chunk_of(contracts::block_of(*pos)) != slot) return {};
    Entity result{species};
    result.assign_spawn_id(id);
    result.uuid = uuid;
    result.position = *pos;
    result.velocity = *motion;
    // The final comparison checks every field, including mandatory
    // zeroes and the exact tag type of each optional flag.
    const auto number = [&](std::string_view key) {
        const auto* value = source.find(key);
        return value ? value->integer() : 0;
    };
    result.on_ground = number("OnGround") != 0;
    result.air = static_cast<std::int32_t>(number("Air"));
    result.frozen_ticks = static_cast<std::int32_t>(number("TicksFrozen"));
    const auto* fall = source.find(bundle.protocol == 769 ? "FallDistance" : "fall_distance");
    const auto* rotation = source.find("Rotation");
    const auto* health = source.find("Health");
    if (!fall || !rotation || rotation->type() != TagType::list || rotation->element() != TagType::float_ ||
        rotation->items().size() != 2 || !health || health->type() != TagType::float_) return {};
    result.fall_distance = fall->real();
    return result;
}

inline bool matches(const Tag& source, Tag expected, const gameplay::Entity& result,
                    const contracts::VersionBundle& bundle) {
    expected.set("OnGround", Tag::boolean(result.on_ground));
    if (bundle.protocol == 769) expected.set("FallDistance", Tag::float_(static_cast<float>(result.fall_distance)));
    else expected.set("fall_distance", Tag::double_(result.fall_distance));
    // The importer already checked the original id and UUID. Position
    // and motion above require exactly three finite doubles each.
    if (source.keys().size() != expected.keys().size() + 4) return false;
    for (std::size_t i = 0; i < expected.keys().size(); ++i) {
        const auto* field = source.find(expected.keys()[i]);
        if (!field || !same(*field, expected.items()[i])) return false;
    }
    return true;
}

} // namespace circuit::server::anvil::living_nbt
