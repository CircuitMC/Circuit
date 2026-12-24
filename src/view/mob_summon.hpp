// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "summon_arguments.hpp"
#include "../server/item_argument.hpp"
#include "../server/item_text.hpp"
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/world_types.hpp>
#include "../server/wire.hpp"
#include "../server/storage_order.hpp"
#include <circuit/contracts/commands.hpp>
#include <cmath>
#include <expected>
#include <set>
#include <type_traits>

namespace circuit::view::mob_summon {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

inline bool labels(const Tag& list, std::vector<std::string>& tags) {
    if (list.type() != TagType::list || list.items().size() > contracts::max_projectile_tags) return false;
    std::set<std::string_view> seen;
    std::vector<std::string> unique;
    for (const auto& entry : list.items()) {
        if (entry.type() != TagType::string) return false;
        if (seen.insert(entry.text()).second) unique.push_back(entry.text());
    }
    if (!contracts::valid_projectile_tags(unique)) return false;
    for (auto index : server::storage_key_order(unique, false)) tags.push_back(std::move(unique[index]));
    return true;
}

inline bool flag(const Tag& input, bool& value) {
    if (input.type() != TagType::byte_ || (input.integer() != 0 && input.integer() != 1)) return false;
    value = input.integer() != 0;
    return true;
}

inline bool number(const Tag& raw, auto& value, double limit) {
    const auto& input = server::storage_element(raw);
    if (input.type() < TagType::byte_ || input.type() > TagType::double_) return false;
    const double n = input.type() >= TagType::float_ ? input.real() : static_cast<double>(input.integer());
    if (!(std::abs(n) <= limit)) return false;
    value = static_cast<std::remove_reference_t<decltype(value)>>(n);
    return true;
}

template<class Actor>
bool attributes(Actor& actor, const Tag& data, auto&& extra) {
    if (data.type() != TagType::compound) return false;
    for (std::size_t i = 0; i < data.keys().size(); ++i) {
        const auto& key = data.keys()[i];
        const auto& v = data.items()[i];
        if (key == "Health") {
            if constexpr (std::is_same_v<Actor, contracts::SpawnGroundMob>) {
                if (contracts::slime_species(actor.species)) {
                    if (!number(v, actor.health, 0x1.fffffep127f)) return false;
                    actor.implicit_health = false;
                } else if (!number(v, actor.health, contracts::ground_max_health(actor.species))) return false;
            } else if (!number(v, actor.health, 20)) return false;
        } else if (key == "Fire") {
            if (v.type() < TagType::byte_ || v.type() > TagType::long_ || v.integer() < 0 || v.integer() > 32767)
                return false;
            actor.fire = static_cast<std::uint16_t>(v.integer());
        } else if (key == "Rotation") {
            if (v.type() != TagType::list || v.items().size() != 2 ||
                !number(v.items()[0], actor.yaw, 360) || !number(v.items()[1], actor.pitch, 90)) return false;
        } else if (key == "Motion") {
            if (v.type() != TagType::list || v.items().size() != 3 ||
                !number(v.items()[0], actor.velocity.x, 64) || !number(v.items()[1], actor.velocity.y, 64) ||
                !number(v.items()[2], actor.velocity.z, 64)) return false;
        } else if (key == "NoAI") {
            if (!flag(v, actor.no_ai)) return false;
        } else if (key == "NoGravity") {
            if (!flag(v, actor.no_gravity)) return false;
        } else if (key == "LeftHanded") {
            if (!flag(v, actor.left_handed)) return false;
        } else if (key == "PersistenceRequired") {
            if (!flag(v, actor.persistent)) return false;
        } else if (!extra(key, v)) return false;
    }
    return true;
}

template<class Actor>
bool named_attributes(Actor& actor, const server::Wire& wire, const Tag& data, auto&& extra) {
    return attributes(actor, data, [&](std::string_view key, const Tag& value) {
        if (key == "Tags") return labels(value, actor.tags);
        if (key == "Silent") return flag(value, actor.silent);
        if (key == "Glowing") return flag(value, actor.glowing);
        if (key == "Invulnerable") return flag(value, actor.invulnerable);
        if (key == "CustomNameVisible") return flag(value, actor.name_visible);
        if (key == "CustomName") {
            constexpr auto name = gameplay::AnimalName::custom_name;
            auto text = server::item_metadata::text_value(wire.components(), name, value, wire.component_context());
            if (!text) return false;
            actor.name = contracts::ComponentPatch::make(wire.protocol(), {{name, std::move(*text)}}, {}, {});
            return gameplay::AnimalName::valid_text(actor.name);
        }
        return extra(key, value);
    });
}

template<class Actor>
std::expected<Actor, std::string_view> parse(
        const contracts::VersionBundle& bundle, const server::Wire& wire, Actor request, contracts::DimensionId level,
        contracts::Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal,
        auto&& fields) {
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules || bundle.protocol != wire.protocol() ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(level)))
        return std::unexpected("commands.summon.failed");
    const auto point = summon_arguments::position(coordinates, source);
    if (!point || (!literal.empty() && coordinates.empty())) return std::unexpected("command.unknown.argument");
    if (!within_border(*point) || !gameplay::entity_level(bundle, bundle.shape(level), point->y))
        return std::unexpected("commands.summon.invalidPosition");
    request.position = *point;
    request.natural = literal.empty();
    if (!request.natural) {
        const auto data = server::storage_literal(literal, bundle.protocol == 772);
        if (!data || !fields(request, wire, *data)) return std::unexpected("command.unknown.argument");
    }
    if (!contracts::supports_extension({0, request, level}, bundle.rules->id, bundle.id))
        return std::unexpected("commands.summon.failed");
    return request;
}

} // namespace circuit::view::mob_summon
