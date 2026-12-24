// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/gameplay/entity_loader.hpp>
#include <functional>
#include <optional>
#include <string_view>

namespace circuit::server {
// The saved form of an entity that is loaded from `data` alone, without its
// place, UUID and passengers: what `data` leaves out or gives in another type
// has the value that the official servers fill in, and fields they do not
// know are dropped. Nothing for an unknown type.
[[nodiscard]] std::optional<protocol::nbt::Tag> saved_entity(std::string_view type, const protocol::nbt::Tag& data, int protocol);

// What `data get entity` reads. `known` answers for the kinds that have their
// own view. The others are read in their saved form, and whoever rides the
// entity follows as "Passengers". `find` looks an entity up by its id.
using EntityReader = std::function<std::optional<protocol::nbt::Tag>(const gameplay::Entity&, std::string_view field)>;
[[nodiscard]] std::optional<protocol::nbt::Tag> entity_data(
    const gameplay::Entity&, std::string_view field, const contracts::VersionBundle&, const protocol::ComponentContext&,
    const EntityReader& known, const std::function<std::optional<gameplay::Entity>(contracts::EntityId)>& find);

struct ServerData;
// For EngineOptions::load_entity. The data must outlive it.
[[nodiscard]] gameplay::EntityLoader entity_loader(const ServerData&);
} // namespace circuit::server
