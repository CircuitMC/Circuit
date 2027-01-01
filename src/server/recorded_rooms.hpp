// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "feature_program.hpp"
#include "structure_assembly.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

// What the official servers build in each kind of structure piece, learned
// from recorded worlds by tools/worldgen/rooms.py. Coordinates are those of
// the piece: x to the right, z away from its entrance side, y from the bottom
// of its box. A cell that no box covers keeps what is there.
namespace circuit::server::jigsaw {
struct RoomBox {
    std::int8_t x0, y0, z0, x1, y1, z1;
    std::uint8_t state;
};
// Columns that are continued below the box until they meet firm ground.
struct Footing {
    std::int8_t x0, z0, x1, z1;
};
struct RoomPlan {
    std::span<const RoomBox> boxes;
    std::span<const Footing> feet;
};
struct NamedRoom {
    std::string_view kind;
    RoomPlan plan;
};

// The states of a table for the four saved bearings. A state names the
// directions of the piece: +x, -x, +z and -z. Fences and bars stand without
// sides in a table: they join what is beside them once all pieces stand.
class RoomStates {
    std::array<std::vector<features::Slot>, 4> slots_;
    std::vector<std::pair<features::Slot, std::array<features::Slot, 16>>> joined_;
public:
    RoomStates() = default;
    RoomStates(features::Program&, std::span<const std::string_view> states);
    [[nodiscard]] features::Slot at(unsigned bearing, unsigned state) const { return slots_[bearing][state]; }
    // The forms of a fence by the sides south 1, west 2, north 4 and east 8; null for other blocks.
    [[nodiscard]] const std::array<features::Slot, 16>* forms(features::Slot) const;
};

// Writes the part of a piece that lies in the column of the window.
void lay(features::Window&, const Piece&, const RoomPlan&, const RoomStates&, features::Slot support);

// Joins the fences of a piece, after every piece of the column has been laid.
void join(features::Window&, const Piece&, const RoomPlan&, const RoomStates&);

struct RoomTable {
    std::span<const std::string_view> states;
    std::span<const NamedRoom> rooms;
};
RoomTable fortress_rooms();
} // namespace circuit::server::jigsaw
