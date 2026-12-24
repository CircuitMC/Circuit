// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/entity/identity.hpp>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace circuit::gameplay {
struct BlockEntity;
struct Entity;
struct MapData;
struct PlayerInventory;
struct Presence;
} // namespace circuit::gameplay

namespace circuit::entity {

// The players and the shooting mobs that records of the state refer to,
// with repetitions.
struct References {
    std::vector<Uuid> players, mobs;
    void add(const gameplay::PlayerInventory& inventory);
    void add(const gameplay::MapData& map);
    void add(const gameplay::Presence& presence);
    void add(const gameplay::BlockEntity& block);
    void add(const gameplay::Entity& entity);
    void add(const gameplay::WorldDump& state);
};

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
    // The same, from what the last tick removed from and added to the state.
    void begin(const References& gone, const References& found);
    [[nodiscard]] bool admit(const contracts::CommandBody& body);
    // Preflight up to 100 linked entities, including all appearances
    // in a single grant or the entire offspring group from a birth.
    // Call birth() in order with no other identity changes in between.
    [[nodiscard]] bool can_birth(contracts::EntityId first, unsigned count) const;
    [[nodiscard]] Uuid birth(contracts::EntityId id);
    // A birth with a UUID chosen by its command.
    [[nodiscard]] bool can_claim(Uuid uuid) const {
        return uuid != Uuid{} && !entity_occupied(uuid) && !player_reserved(uuid);
    }
    // Whether a UUID names a player or another entity. Empty when it is unknown.
    [[nodiscard]] std::optional<bool> known_player(Uuid uuid) const {
        if (player_reserved(uuid)) return true;
        return entities_.contains(uuid) ? std::optional(false) : std::nullopt;
    }
    // Whether every owner in the entity's records is known in that role. An
    // unknown one could later join as a player or appear as an entity.
    [[nodiscard]] bool can_refer(const gameplay::Entity& entity) const;
    void claim(Uuid uuid) { entities_.insert(uuid); }
    void remove(Uuid uuid);

private:
    Uuid namespace_;
    [[nodiscard]] bool player_reserved(Uuid uuid) const { return held_.contains(uuid) || admitted_.contains(uuid); }
    std::set<Uuid> entities_, admitted_; // admitted: players of this tick's commands
    // References from the state at the tick's start. A projectile retains
    // its shooter after the mob itself disappears.
    std::map<Uuid, std::size_t> held_, mob_owners_;
};

} // namespace circuit::entity
