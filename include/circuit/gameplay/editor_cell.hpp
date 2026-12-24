// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/editor_cell.hpp>
#include <circuit/gameplay/block.hpp>
#include <optional>

// Structure blocks and jigsaw blocks as blocks.
namespace circuit::gameplay::editor_cell {

enum class Kind : std::uint8_t { none, structure, jigsaw };

[[nodiscard]] Kind kind(BlockState) noexcept;
// The mode of a structure block.
[[nodiscard]] contracts::editor::Mode mode(BlockState);
// The structure block state with a mode.
[[nodiscard]] BlockState with_mode(contracts::editor::Mode);
// The side of a jigsaw block that joins another one.
[[nodiscard]] contracts::Direction front(BlockState);
// Whether the fields belong to the block and have its mode.
[[nodiscard]] bool matches(BlockState, const contracts::editor::Record&);
// The fields of a block placed without any.
[[nodiscard]] contracts::editor::Record initial(BlockState);

// A block state seen in a mirror and then turned, as a structure does when it
// is placed. Entries of a palette are turned once each.
[[nodiscard]] BlockState turned(BlockState, contracts::editor::Mirror, contracts::editor::Rotation);
// The same for a cell below or beside the corner that stays in place.
[[nodiscard]] contracts::BlockPos turned(contracts::BlockPos, contracts::editor::Mirror, contracts::editor::Rotation) noexcept;
// A point inside the cells: a cell and its points stay together.
[[nodiscard]] contracts::Vec3 turned(contracts::Vec3, contracts::editor::Mirror, contracts::editor::Rotation) noexcept;
[[nodiscard]] float turned_yaw(float, contracts::editor::Mirror, contracts::editor::Rotation) noexcept;

} // namespace circuit::gameplay::editor_cell
