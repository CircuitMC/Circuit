// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <functional>
#include <span>
#include <vector>

// Who rides what has no seats of its own, or more riders than its seats: a pig
// on a pig, a chicken in a cart with a player, a spider's jockey. They sit in
// Entity::aboard in order, after the riders in the seats of the kind
// (vehicle_ride, riders, jockey). No rider is in both.
namespace circuit::gameplay::detail::stacks {
using Plan = contracts::Result<std::function<void()>>;

// How high above its feet a body carries others (vehicles/stacks).
[[nodiscard]] double carrying_height(const Entity& carrier);
[[nodiscard]] contracts::Vec3 seat(const Entity& carrier, const Entity& rider);
[[nodiscard]] contracts::Vec3 player_seat(const Entity& carrier);
// Whether the kind carries anyone. Markers and creakings do not.
[[nodiscard]] bool carries(const Entity& carrier);

[[nodiscard]] inline bool aboard(const Entity& carrier, EntityId rider) {
    for (const auto& seat : carrier.aboard.read().seats) if (rider.value && seat.creature == rider) return true;
    return false;
}
[[nodiscard]] inline bool aboard(const Entity& carrier, contracts::PlayerKey rider) {
    for (const auto& seat : carrier.aboard.read().seats) if (seat.player == rider && rider != contracts::PlayerKey{}) return true;
    return false;
}

using Find = std::function<const Entity*(EntityId)>;
// A body and everyone it carries: each carrier before its riders, riders in
// the order in which they sit. Stops with nothing at a rider that is missing.
[[nodiscard]] std::vector<const Entity*> walk(const Entity& root, const Find& find);
// Every player in such a stack. The first is null unless there is exactly one.
struct Passenger {
    contracts::PlayerKey player{};
    const Entity* carrier{}; // what they ride directly (RootVehicle.Attach)
};
[[nodiscard]] Passenger only_player(std::span<const Entity* const> stack);
// The one with whom all of it leaves the world. Nobody has more than
// RiderList::most bodies with them: a larger stack stays.
[[nodiscard]] inline Passenger leaving(std::span<const Entity* const> stack) {
    return stack.size() > RiderList::most ? Passenger{} : only_player(stack);
}
// The lowest body of the stack that `rider` belongs to, and all above it.
[[nodiscard]] std::vector<const Entity*> whole(const Entity& rider, std::span<const Entity> all);

// Seats anything on anything in the same level, as `/ride` and `Passengers`
// do. Both are in the world and the rider rides nothing yet. Refused beyond
// RiderList::most riders of one body and RiderList::deepest levels.
// Whether `low` is `id` or carries it, at any depth. Nobody takes aboard what carries them.
[[nodiscard]] bool beneath(RuleContext&, EntityId low, EntityId id);
[[nodiscard]] Plan mount(RuleContext&, EntityId carrier, EntityId rider);
[[nodiscard]] Plan mount(RuleContext&, EntityId carrier, contracts::PlayerKey rider);
// Where a rider that gets off ends: where it is, put down beside or on top
// of its carrier, or no lower than the feet of a carrier that is gone.
enum class Exit : std::uint8_t { stay, beside, carrier_gone };
// Takes the rider off. Riders of its own stay on it.
void release(RuleContext&, EntityId carrier, EntityId rider, Exit exit);
void release(RuleContext&, EntityId carrier, contracts::PlayerKey rider, Exit exit);
void release_all(RuleContext&, EntityId carrier, Exit exit);
// Brings everyone aboard to the place of the carrier, and those on them.
void sync(RuleContext&, EntityId carrier);
} // namespace circuit::gameplay::detail::stacks
