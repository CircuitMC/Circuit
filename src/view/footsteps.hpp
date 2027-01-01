// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "block_sounds.hpp"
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
} // namespace circuit::view::footsteps
