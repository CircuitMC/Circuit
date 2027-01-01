// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/physics.hpp>

namespace circuit::gameplay::detail::boats {
using Plan = contracts::Result<std::function<void()>>;

// The two halves use the boat variant order in contracts/boat.hpp.
inline constexpr std::array<std::uint16_t, 20> hull_items{
    items::oak_boat, items::spruce_boat, items::birch_boat, items::jungle_boat, items::acacia_boat,
    items::cherry_boat, items::dark_oak_boat, items::mangrove_boat, items::pale_oak_boat, items::bamboo_raft,
    items::oak_chest_boat, items::spruce_chest_boat, items::birch_chest_boat, items::jungle_chest_boat,
    items::acacia_chest_boat, items::cherry_chest_boat, items::dark_oak_chest_boat, items::mangrove_chest_boat,
    items::pale_oak_chest_boat, items::bamboo_chest_raft};

[[nodiscard]] constexpr bool item(std::uint16_t id) noexcept {
    for (auto type : hull_items) if (id == type) return true;
    return false;
}
[[nodiscard]] inline std::uint16_t drop_item(const BoatPayload& hull) {
    return hull_items.at(hull.variant + (hull.chest() ? boat_types.size() : 0U));
}

[[nodiscard]] bool from_item(Entity&, const ItemStack&, int protocol);
[[nodiscard]] Plan summon(RuleContext&, const contracts::SummonEntity&);
[[nodiscard]] Plan interact(RuleContext&, const contracts::PlayerBoat&);
[[nodiscard]] std::optional<contracts::Vec3> aim(RuleContext&, contracts::Vec3 eye, float yaw,
                                                 float pitch, double reach);
[[nodiscard]] bool valid_parked(const PlayerInventory&);
// Numbers the bodies of a stack from 1 on, in their order.
void number_stack(std::vector<Entity>&);

// Seats a rider without the reach and pose checks of a click. The hull
// still needs a free seat of a kind it can carry.
[[nodiscard]] Plan seat_user(RuleContext&, EntityId hull, contracts::PlayerKey);
// Whether a hull with `taken` riders has a seat that this creature can take.
[[nodiscard]] bool seats_another(const Entity& hull, const Entity& rider, std::size_t taken);
[[nodiscard]] Plan seat_creature(RuleContext&, EntityId hull, EntityId creature);
// Where something of this shape gets off, its feet at the origin.
[[nodiscard]] contracts::Vec3 exit_place(RuleContext&, const Entity& hull, const physics::Aabb& shape, float yaw);
void leave_seat(RuleContext&, EntityId creature);
void removed(RuleContext&, EntityId);
void detach(RuleContext&, contracts::PlayerKey, bool dismount = false);
void constrain(PlayerAvatar&, float boat_yaw);
void follow(RuleContext&, EntityId passenger);
// Before the column unloads: players get off, and riders of a boat that lies
// over its edge move over the middle, so that the boat and its riders are
// saved and return together.
void gather(RuleContext&, contracts::ChunkPos leaving);
// A creature that others push: vehicles stop at it, take it along or push it
// away. Armor stands and bats are not (kinds_stop_carts, boats_meet).
[[nodiscard]] bool pushable(const Entity&);
// Whether a creature that a vehicle `mover` runs into stops it: any that is
// pushable, but its own passengers.
[[nodiscard]] bool stops(RuleContext&, const Entity& mover, const Entity& creature);
// Whether a passing minecart takes the creature along.
[[nodiscard]] bool rides_rails(const Entity&);
// Takes a creature that a boat met into a free seat of it.
bool pick_up(RuleContext&, EntityId boat, EntityId creature, bool underwater);
// Where a creature sits on its boat, minecart or mount.
[[nodiscard]] contracts::Vec3 seat_of(const Entity& hull, const Entity& rider);
// Whether a creature sits on its vehicle: on its seat, over the middle where
// the column of the seat is not there, or in a boat still on the seat it had
// before the other rider came or left. It moves over in the boat's next turn.
[[nodiscard]] bool seated(const Entity& hull, const Entity& rider);
[[nodiscard]] contracts::Vec3 player_seat(const Entity& hull);
// Reseats everyone after something other than its own turn moved an actor.
void moved(RuleContext&, EntityId);
void passengers(RuleContext&, EntityId, bool underwater, bool land);
// `fast`: whether it moved fast enough to take a creature along.
void rail_seat(RuleContext&, EntityId, bool eject, bool fast);
// An armor stand pushes away the open minecarts whose middle comes near its own.
void stand_among_carts(RuleContext&, EntityId stand);
[[nodiscard]] contracts::Vec3 rail_passenger(const Entity&, EntityKind);
} // namespace circuit::gameplay::detail::boats
