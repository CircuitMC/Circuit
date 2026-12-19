// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>
#include <stdexcept>
#include <string>

namespace circuit::view {

// A single unmodified spawn entry. Both the column and the later
// block entity update use the same network compound, without save IDs.
inline protocol::nbt::Tag spawner_data(const contracts::PassiveSpawner& cage) {
    if (!cage.valid()) throw std::logic_error("invalid spawner for display");
    const auto kind = gameplay::animal_kind(cage.species).value();
    const auto* animal = gameplay::entity_descriptor(kind);
    if (!animal) throw std::logic_error("missing spawner species");
    using protocol::nbt::Tag;
    auto nbt = Tag::compound();
    nbt.set("MaxNearbyEntities", Tag::short_(cage.nearby));
    nbt.set("RequiredPlayerRange", Tag::short_(cage.activation_range));
    nbt.set("SpawnCount", Tag::short_(cage.count));
    nbt.set("SpawnData", Tag::compound()).set("entity", Tag::compound())
        .set("id", Tag::string(std::string(animal->wire_type)));
    nbt.set("MaxSpawnDelay", Tag::short_(cage.max_delay));
    nbt.set("SpawnRange", Tag::short_(cage.spawn_range));
    nbt.set("Delay", Tag::short_(cage.delay));
    nbt.set("MinSpawnDelay", Tag::short_(cage.min_delay));
    return nbt;
}

} // namespace circuit::view
