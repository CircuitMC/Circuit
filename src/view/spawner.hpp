// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/trial_data.hpp"
#include <circuit/gameplay/spawner.hpp>
#include <circuit/protocol/nbt.hpp>
#include <stdexcept>
#include <string>

namespace circuit::view {

// The next spawn entry, without the other candidates. Both the column and the later
// block entity update use the same network compound, without save IDs.
inline protocol::nbt::Tag spawner_data(const contracts::PassiveSpawner& cage, const contracts::cage_plan::Record& plan = {}) {
    if (!cage.valid()) throw std::logic_error("invalid spawner for display");
    const auto kind = gameplay::spawner_kind(cage).value();
    const auto* animal = gameplay::entity_descriptor(kind);
    if (!animal) throw std::logic_error("missing spawner species");
    using protocol::nbt::Tag;
    auto nbt = Tag::compound();
    nbt.set("MaxNearbyEntities", Tag::short_(cage.nearby));
    nbt.set("RequiredPlayerRange", Tag::short_(cage.activation_range));
    nbt.set("SpawnCount", Tag::short_(cage.count));
    if (!plan) nbt.set("SpawnData", Tag::compound()).set("entity", Tag::compound())
        .set("id", Tag::string(std::string(animal->wire_type)));
    else if (plan->drawn()) nbt.set("SpawnData", server::spawner_candidate(plan->current));
    nbt.set("MaxSpawnDelay", Tag::short_(cage.max_delay));
    nbt.set("SpawnRange", Tag::short_(cage.spawn_range));
    nbt.set("Delay", Tag::short_(cage.delay));
    nbt.set("MinSpawnDelay", Tag::short_(cage.min_delay));
    return nbt;
}

} // namespace circuit::view
