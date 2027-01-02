// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <vector>

// Travel of everything except items and players. An item keeps its own
// portal record (item_travel). The others share the gateway fields of the
// entity header: `gateway_cell` is the portal block of the last contact and
// `gateway_wait` the cooldown.
namespace circuit::gameplay::detail::travel {

// New contacts remember their kind even if the block is replaced.
// Only older checkpoints need to infer the route from the current block.
enum class Route : std::uint8_t { none, nether, end };

// Kinds that a portal moves. A rider that a portal would not move by itself
// still goes along with what it rides.
[[nodiscard]] bool eligible(const Entity& e, int protocol) noexcept;
[[nodiscard]] std::uint16_t cooldown(EntityKind kind) noexcept;

// Projectiles, falling blocks and crystals leave in the turn in which they
// touch the portal. The others leave at the start of their next turn.
[[nodiscard]] bool leaves_at_once(EntityKind kind) noexcept;

[[nodiscard]] Route route(RuleContext& ctx, const Entity& e);
// Whether the entity changes the level now: before its turn, or after it.
[[nodiscard]] bool departs(RuleContext& ctx, EntityId id, bool after_turn);

// Counts the cooldown of an entity whose turn starts, and resolves a gateway.
void open_turn(RuleContext& ctx, EntityId id);
// Looks for a portal on the way of this turn.
void close_turn(RuleContext& ctx, EntityId id, contracts::Vec3 start);
// Whether the step reaches a portal the entity is about to leave through.
// The rest of its turn does not happen in that case.
[[nodiscard]] bool leaving(RuleContext& ctx, const Entity& e, contracts::Vec3 start, contracts::Vec3 end);

// Creatures it carries, in seat order.
[[nodiscard]] std::vector<EntityId> riders(const Entity& e);
// The seat of rider `from` holds the same body under its new id.
void rename_rider(Entity& e, EntityId from, EntityId to);
// Nobody sits where rider `id` sat. Its own link is not touched.
void forget_rider(Entity& e, EntityId id);
// The body that arrives is a new one with the saved state of the old: it
// has its own id and starts counting its ticks again.
void renew(Entity& e, EntityId id, const contracts::VersionBundle& bundle);
[[nodiscard]] std::vector<contracts::PlayerKey> seated_players(const Entity& e);

[[nodiscard]] float yaw(const Entity& e) noexcept;
[[nodiscard]] float pitch(const Entity& e) noexcept;
void face(Entity& e, float angle);
void turn(Entity& e, float degrees);
// Looks where a command says. False: the kind cannot keep such a direction.
[[nodiscard]] bool look(Entity& e, float yaw, float pitch);
// Living entities and vehicles come out in the middle of a Nether portal.
// The others keep their distance from its plane.
[[nodiscard]] bool centered(const Entity& e) noexcept;
// A waypoint and a partner near the old position mean nothing at the new one.
void forget_way(Entity& e);
void enter_level(Entity& e, contracts::DimensionId to);
void start_cooldown(Entity& e);
// Places a rider on the arrived `lead`. A rider has no cooldown of its own.
void ride_along(const Entity& lead, Entity& rider, float turned);

// A seated player leaves the level with the vehicle. The caller moves the
// presence: out of the old level after `rise`, into the new one with the
// result of `settle`.
void rise(RuleContext& ctx, contracts::PlayerKey key);
[[nodiscard]] Presence settle(RuleContext& ctx, const Entity& lead, contracts::PlayerKey key, float turned);
// Moves the seated players of a vehicle that jumped within its level.
void follow_seats(RuleContext& ctx, const Entity& lead);

} // namespace circuit::gameplay::detail::travel
