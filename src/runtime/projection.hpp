// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/entity/identity_index.hpp>
#include <circuit/runtime/engine.hpp>
#include <array>
#include <vector>

namespace circuit::runtime::detail {

bool visible(contracts::TraceKind kind);
std::optional<gameplay::PlayerInventory> inventory(const gameplay::WorldDump& state, contracts::PlayerKey key);

// The comparisons behind changes_between() and persistence_between(), which
// define both projections on full dumps. The runtime applies them only to
// the records that a tick touched. A checkpoint preserves the bits of a
// floating-point number, while the change feed compares its value.
bool same_entity(const gameplay::Entity& a, const gameplay::Entity& b);
bool same_inventory(const gameplay::PlayerInventory& a, const gameplay::PlayerInventory& b);
bool world_changed(const gameplay::WorldDump& before, const gameplay::WorldDump& after);
bool world_header_changed(const gameplay::WorldDump& before, const gameplay::WorldDump& after);
bool level_changed(const gameplay::LevelDump& before, const gameplay::LevelDump& after);
bool has_level(const gameplay::WorldDump& state, contracts::DimensionId level);

// The result of closing one tick: both projections, the work they took and
// the player references that disappeared from and appeared in the state.
struct Published {
    ChangeFeed feed;
    PersistenceChanges dirty;
    CloseWork work;
    entity::References gone, found;
};

} // namespace circuit::runtime::detail
