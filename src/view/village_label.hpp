// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_feedback.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace circuit::view::command_feedback {
inline Tag village_label(const gameplay::Entity& actor, bool modern) {
    const protocol::Uuid id{actor.uuid.high, actor.uuid.low};
    const bool sick = actor.kind == gameplay::EntityKind::zombie_villager;
    const bool trader = actor.kind == gameplay::EntityKind::wandering_trader;
    const auto kind = sick ? "zombie_villager" : trader ? "wandering_trader" : "villager";
    if (!actor.animal_name().empty()) {
        protocol::Reader reader(actor.animal_name().added().front().value);
        const auto name = protocol::nbt::read_network(reader, {.reject_duplicate_keys = true});
        if (name && !reader.remaining()) return entity_label(id, kind, modern, *name);
    }
    if (sick || trader) return entity_name(id, kind, modern);
    const auto job = actor.resident().profile.data.job;
    return entity_name(id, kind, modern, "entity.minecraft.villager." +
                       std::string(contracts::professions[std::to_underlying(job)]));
}
} // namespace circuit::view::command_feedback
