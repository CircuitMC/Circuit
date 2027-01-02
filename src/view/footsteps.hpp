// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "block_sounds.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <functional>
#include <vector>

// What others hear of a walking body, as official servers send it
// (the recordings behind tests/fixtures/probes/seen/steps-*.jsonl).
namespace circuit::view::footsteps {
// The cells of a body: the one that holds its feet, and the one that carries it.
struct Floor {
    gameplay::BlockState inside, below;
    bool same{}; // both are one cell
    bool wet{};  // the feet are in water
    bool climbing{}; // and off the ground
};
// Reads the cells around a pair of feet.
[[nodiscard]] Floor floor_at(contracts::Vec3 feet, bool grounded, bool wet,
                             const std::function<gameplay::BlockState(contracts::BlockPos)>&);
// A carpet is heard on top of its floor, and some plants instead of it.
[[nodiscard]] std::vector<block_sounds::Heard> steps(const Floor&, std::int32_t protocol);
// The sound of walking on one block; none for air and fluids.
[[nodiscard]] std::optional<block_sounds::Heard> step(gameplay::BlockState, std::int32_t protocol);

// The way of a body, for the ticks in which it is heard.
class Gait {
public:
    Gait(contracts::Vec3 at, bool wet) noexcept : at_(at), wet_(wet) {}
    struct Turn {
        contracts::Vec3 way{};
        bool wet{}, entered{}, due{}; // came into water; a step is due where there is ground or water
        double fallen{}; // landed after this fall, without the last move before the ground
    };
    // One tick of movement.
    Turn advance(contracts::Vec3 at, bool wet) noexcept;
    void stepped(gameplay::EntityKind) noexcept;
    // The fall that ended since the last call, if any.
    double land(const gameplay::Entity&) noexcept;
    [[nodiscard]] double fallen() const noexcept { return fallen_; }
    [[nodiscard]] contracts::Vec3 at() const noexcept { return at_; }

private:
    contracts::Vec3 at_;
    float way_{}, next_{1};
    bool wet_;
    double fallen_{};
    bool grounded_{true};
};
// Whether the feet are under the surface of water.
[[nodiscard]] bool wet(contracts::Vec3 feet, const std::function<gameplay::BlockState(contracts::BlockPos)>&);
// Recorded with tools/probe/topics/seen/splash. Nothing for bodies that fall in unheard.
[[nodiscard]] std::optional<block_sounds::Heard> splash(const gameplay::Entity&, contracts::Vec3 way);
[[nodiscard]] float water_pitch(std::uint64_t seed) noexcept; // around 1, as far as 0.4 off
// Nothing for the kinds that swim unheard.
[[nodiscard]] std::optional<block_sounds::Heard> swim(gameplay::EntityKind, contracts::Vec3 way);
[[nodiscard]] float splash_volume(contracts::Vec3 speed) noexcept;
[[nodiscard]] float swim_volume(contracts::Vec3 speed) noexcept;
// Recorded with tools/probe/topics/seen/landings and wakes. How much dust a fall raises: the older release rounds the
// blocks beyond the safe distance up, the newer one down.
[[nodiscard]] std::int32_t dust(double fallen, double safe, std::int32_t protocol) noexcept;
// Whether a fall hurts by more than two hearts before any protection. The older release leaves out the last move.
[[nodiscard]] bool heavy(double fallen, double last, double safe, double share, std::int32_t protocol) noexcept;
// Whether a creature falls at all; what flies does not.
[[nodiscard]] bool falls(gameplay::EntityKind) noexcept;
// What a fall that hurts sounds like. Nothing for llamas.
[[nodiscard]] std::optional<block_sounds::Heard> fall(gameplay::EntityKind, bool big);
[[nodiscard]] std::optional<block_sounds::Heard> floor_fall(gameplay::BlockState, std::int32_t protocol);
// Horses are heard after any fall of more than a block, unhurt too.
[[nodiscard]] bool hoofed(gameplay::EntityKind) noexcept;
// Whether the way of a body is worth following at all.
[[nodiscard]] bool moving(const gameplay::Entity&) noexcept;
// Recorded with tools/probe/topics/seen/treads and strokes.
[[nodiscard]] bool audible(gameplay::EntityKind) noexcept;
[[nodiscard]] bool hostile(gameplay::EntityKind) noexcept; // the category of its sounds
[[nodiscard]] std::vector<block_sounds::Heard> tread(gameplay::EntityKind, bool young, const Floor&, std::int32_t protocol);
} // namespace circuit::view::footsteps
