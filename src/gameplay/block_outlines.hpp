// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

// The outlines of the blocks whose outline is not their collision shape.
// block_outlines_data.cpp is generated.
namespace circuit::gameplay::physics::outlines {
struct Box { std::uint8_t min_x, min_y, min_z, max_x, max_y, max_z; }; // in 1/32 block
struct Shape { std::uint16_t first_box, box_count; float sides, down; }; // how far the place moves it
struct Run { std::uint16_t count, shape; }; // so many states in order have that shape
struct Block { std::string_view name; std::uint16_t first_run, run_count; };
extern const Box boxes[];
extern const Shape shapes[];
extern const Run runs[];
extern const Block blocks[]; // by name
extern const std::size_t block_count;
} // namespace circuit::gameplay::physics::outlines
