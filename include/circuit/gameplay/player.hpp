// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/errors.hpp>
#include <circuit/gameplay/living.hpp>
#include <functional>
#include <optional>
#include <string_view>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/stance.hpp>
#include <circuit/gameplay/survival.hpp>

namespace circuit::contracts { struct VersionBundle; }

namespace circuit::gameplay {
class RuleContext;
struct PlayerInventory;

namespace player {
[[nodiscard]] std::string_view damage_type(Harm) noexcept;
// The same, or the type of a pack while a command deals it.
[[nodiscard]] std::string_view damage_type(const RuleContext&, Harm) noexcept;
// The cause a damage type has when no attacker or projectile comes with it.
[[nodiscard]] std::optional<Harm> harm_of(std::string_view damage_type) noexcept;
// Collision box of the current pose, anchored at the player's feet.
[[nodiscard]] physics::Aabb body(contracts::Vec3 feet, Stance pose = 0) noexcept;
// The tallest pose that fits. Zero means no forced pose, including
// complete obstruction. Client/drown observes 3 for a one-block opening.
[[nodiscard]] std::int32_t forced_pose(contracts::Vec3 feet, const physics::ShapeAt& shapes, float scale = 1);
// The `scale` attribute of a player, from commands and worn items.
[[nodiscard]] float scale(const LivingState&);
[[nodiscard]] Stance stance(const PlayerAvatar&, std::int32_t pose = 0);

// A low ceiling can force a crouch even with the key up. It changes
// the collision box but does not protect a player on a magma block.
struct Pose {
    std::int32_t forced{};
    bool sneaking{};
    float scale{1};
    [[nodiscard]] Stance id() const;
};

// The shell worn at the end of the last tick can refresh breathing
// once more on removal. Body position and immersion are current.
struct TickState {
    Pose pose;
    bool turtle_shell{};
    std::optional<std::uint8_t> guard{}; // this turn only, verified again at impact
    // Keep an accepted move distinct from a later teleport. Its path
    // matters only for this tick's 1.21.8 block contacts.
    struct Movement {
        contracts::DimensionId level;
        contracts::Vec3 from, to;
    };
    std::optional<Movement> movement{};
};
[[nodiscard]] bool wears_turtle_shell(const PlayerInventory&);

// Insert one legal stack into an inventory copy in pickup order. The
// selected slot is a window index (36..44). Returns the remainder and
// never records changes. Invalid inputs leave the copy untouched.
[[nodiscard]] contracts::ItemStack insert(PlayerInventory&, contracts::ItemStack, std::uint8_t selected);

// Indexed by attributes::Attribute, before filtering with attributes::synced.
// Modifier names from enchantments borrow the supplied game data.
using Attributes = std::array<attributes::Instance, attributes::count>;
[[nodiscard]] Attributes attributes(const PlayerInventory&, const GameData* = nullptr);
[[nodiscard]] DigEffects dig_effects(const PlayerInventory&, const GameData* = nullptr);

// Called for an active avatar in the current dimension. The caller updates
// presence after an accepted move and handles the transition to dead (drops,
// removal). Rejected commands leave the avatar, slots and RNG unchanged.
[[nodiscard]] contracts::Result<void> move(RuleContext&, PlayerInventory&, PlayerAvatar&, contracts::Vec3 destination,
                                          float yaw, float pitch, bool on_ground, bool sprinting, Pose pose = {});
// The part of that check which depends on the blocks and the distance alone,
// for a caller that has to foresee it. The command decides.
using RuleValue = std::function<bool(std::string_view)>;
// The longest move of one tick, squared. No game rule lifts it further than
// 32 chunks, the widest view.
inline constexpr double widest_move = 512;
[[nodiscard]] double furthest_move(const contracts::VersionBundle&, const PlayerAvatar&, const RuleValue&);
[[nodiscard]] bool refuses(const PlayerAvatar&, contracts::Vec3 destination, Stance pose, const physics::ShapeAt&,
                           double furthest = 100);
[[nodiscard]] contracts::Result<void> hurt(RuleContext&, PlayerInventory&, PlayerAvatar&, Harm, float amount);
// Duration in ticks, -1 for indefinite, 0 to clear the given effect.
[[nodiscard]] contracts::Result<void> effect(RuleContext&, PlayerInventory&, PlayerAvatar&, std::uint8_t id,
                                            std::int32_t amplifier, std::int32_t duration,
                                            bool hidden = false, bool ambient = false);
// Once per completed use. The inventory command owns the remainder. Only
// effects defined by the item itself are available from its numeric id.
void consume(RuleContext&, PlayerAvatar&, std::uint16_t item);
// Whether the feet are in a block to climb on.
[[nodiscard]] bool on_ladder(RuleContext&, contracts::Vec3 feet);
void tick(RuleContext&, PlayerInventory&, PlayerAvatar&, TickState, bool raining = false);
} // namespace player
} // namespace circuit::gameplay
