// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/shifted_shapes.hpp>
#include "block_outlines.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <unordered_map>
#include <vector>

// The shift (the official 1.21.8 server; offset_shapes: 864 items thrown at
// 144 blocks, every coordinate they stopped at): a 48-bit mix m of x and z
// (y does not count) gives m & 15 for x and m >> 8 & 15 for z, each
// (v / 15 - 0.5) * 0.5 with the division in single precision, kept within
// 0.25 for bamboo and 0.125 for pointed dripstone. At 0, 0 both are at their
// lowest, which the registry's boxes hold.
namespace circuit::gameplay::physics {
namespace {
std::uint64_t mix(contracts::BlockPos p) noexcept {
    const auto x = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(p.x) * 3129871U);
    const auto k = static_cast<std::uint64_t>(static_cast<std::int64_t>(x)) ^ (static_cast<std::uint64_t>(static_cast<std::int64_t>(p.z)) * 116129781U);
    return static_cast<std::uint64_t>(std::bit_cast<std::int64_t>(k * k * 42317861U + k * 11U) >> 16);
}

double shift(std::uint64_t v, double most) noexcept {
    const auto part = static_cast<float>(v & 15U) / 15.0F;
    return std::clamp((static_cast<double>(part) - 0.5) * 0.5, -most, most);
}

// The boxes of one state for each of the 256 shifts, x first.
struct Shifted {
    std::array<std::vector<registry::Box>, 256> boxes;
};

using Table = std::unordered_map<std::uint32_t, Shifted>;
Table build(std::string_view release) {
    Table out;
    for (const auto& [name, most] : {std::pair{std::string_view("bamboo"), 0.25}, std::pair{std::string_view("pointed_dripstone"), 0.125}}) {
        const auto block = registry::find_block(release, name);
        if (!block) continue;
        const auto& info = registry::block(*block);
        for (std::uint32_t i = 0; i < info.state_count; ++i) {
            auto& entry = out[info.first_state + i];
            for (std::uint64_t v = 0; v < 256; ++v) {
                const double dx = shift(v, most), dz = shift(v >> 4, most);
                for (auto b : registry::collision_boxes(info.first_state + i, release)) {
                    b.min_x = b.min_x + most + dx;
                    b.max_x = b.max_x + most + dx;
                    b.min_z = b.min_z + most + dz;
                    b.max_z = b.max_z + most + dz;
                    entry.boxes[v].push_back(b);
                }
            }
        }
    }
    return out;
}
} // namespace

std::span<const registry::Box> collision_boxes(BlockState s, contracts::BlockPos pos, const contracts::VersionBundle& bundle) {
    const std::string_view release = bundle.schema.content_release;
    if (s.is(BlockType::other) && bundle.rules->id == contracts::portal_rules) {
        static const Table older = build("1.21.4"), newer = build("1.21.8");
        const auto& table = release == "1.21.4" ? older : newer;
        if (const auto it = table.find(s.registry_state()); it != table.end()) {
            const auto m = mix(pos);
            return it->second.boxes[(m & 15U) | ((m >> 8 & 15U) << 4)];
        }
    }
    return collision_boxes(s, release);
}

std::span<const registry::Box> outline_boxes(BlockState s, contracts::BlockPos pos, const contracts::VersionBundle& bundle, std::vector<registry::Box>& room) {
    room.clear();
    const auto state = s.is_unloaded() ? std::nullopt : registry_state_of(s);
    if (!state) return {};
    // The shape of each registry state; 0 is the collision's.
    static const auto shape_of = [] {
        std::vector<std::uint16_t> out(registry::state_count() + 1);
        for (std::size_t i = 0; i < outlines::block_count; ++i) {
            const auto& known = outlines::blocks[i];
            std::uint32_t states = 0;
            for (int run = 0; run < known.run_count; ++run) states += outlines::runs[known.first_run + run].count;
            for (const auto release : registry::releases()) {
                const auto block = registry::find_block(release, known.name);
                if (!block || registry::block(*block).state_count != states) continue;
                auto at = registry::block(*block).first_state;
                for (int run = 0; run < known.run_count; ++run)
                    for (int n = 0; n < outlines::runs[known.first_run + run].count; ++n) out.at(at++) = outlines::runs[known.first_run + run].shape;
            }
        }
        return out;
    }();
    const auto& shape = outlines::shapes[shape_of[*state]];
    if (&shape == outlines::shapes) {
        // No outline reaches over its own cell, as the collision of fences does.
        for (auto b : collision_boxes(s, pos, bundle))
            if (b.min_y < 1) b.max_y = std::min(b.max_y, 1.), room.push_back(b);
        return room;
    }
    const auto m = mix(pos);
    const double x = shape.sides ? shift(m, shape.sides) : 0, z = shape.sides ? shift(m >> 8, shape.sides) : 0;
    const double y = shape.down ? (static_cast<double>(static_cast<float>(m >> 4 & 15U) / 15.0F) - 1.) * static_cast<double>(shape.down) : 0;
    for (int i = 0; i < shape.box_count; ++i) {
        const auto& b = outlines::boxes[shape.first_box + i];
        room.push_back({b.min_x / 32. + x, b.min_y / 32. + y, b.min_z / 32. + z, b.max_x / 32. + x, b.max_y / 32. + y, b.max_z / 32. + z});
    }
    return room;
}

} // namespace circuit::gameplay::physics
