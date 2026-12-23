// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/entity/identity.hpp>

namespace circuit::entity {

// Derived from the canonical snapshot. A logical rekey and a temporary
// unload leave the persistent entity reservation intact.
class IdentityIndex {
public:
    explicit IdentityIndex(const gameplay::WorldDump& state);
    [[nodiscard]] Uuid world_namespace() const { return namespace_; }
    [[nodiscard]] bool entity_occupied(Uuid uuid) const {
        return entities_.contains(uuid) || mob_owners_.contains(uuid);
    }
    // Reserve player references from the tick boundary and commands in
    // admission order. No transient reservation carries into another tick.
    void begin(const gameplay::WorldDump& state);
    [[nodiscard]] bool admit(const contracts::CommandBody& body);
    // Preflight up to 100 linked entities, including all appearances
    // in a single grant or the entire offspring group from a birth.
    // Call birth() in order with no other identity changes in between.
    [[nodiscard]] bool can_birth(contracts::EntityId first, unsigned count) const;
    [[nodiscard]] Uuid birth(contracts::EntityId id);
    void remove(Uuid uuid);

private:
    Uuid namespace_;
    // A projectile retains its shooter after the mob itself disappears.
    // Refresh references with the player set at the same tick boundary.
    std::set<Uuid> entities_, players_, mob_owners_;
};

} // namespace circuit::entity
