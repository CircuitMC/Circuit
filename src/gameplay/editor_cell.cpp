// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/editor_cell.hpp>
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>

namespace circuit::gameplay::editor_cell {
namespace {
using contracts::Direction;
using contracts::editor::Mirror;
using contracts::editor::Mode;
using contracts::editor::Rotation;

constexpr std::array<std::string_view, 4> modes{"save", "load", "corner", "data"};
constexpr std::array<std::string_view, 6> directions{"down", "up", "north", "south", "west", "east"};

struct Blocks {
    std::uint32_t structure{UINT32_MAX}, jigsaw{UINT32_MAX};
    std::uint32_t low{UINT32_MAX}, high{};
    Blocks() {
        for (std::uint32_t i = 0; i < registry::block_count(); ++i) {
            const auto name = registry::game_name(i);
            if (name != "structure_block" && name != "jigsaw") continue;
            (name == "jigsaw" ? jigsaw : structure) = i;
            const auto s = registry::state_of(i, {}).value();
            auto first = s, last = s;
            while (first > 1 && registry::block_of(first - 1) == i) --first;
            while (registry::block_of(last + 1) == i) ++last;
            low = std::min(low, first);
            high = std::max(high, last);
        }
    }
};
const Blocks& blocks() {
    static const Blocks value;
    return value;
}

std::string property(BlockState state, std::string_view key) {
    for (const auto& p : registry::properties(state.registry_state())) if (p.first == key) return p.second;
    throw std::logic_error("editor block without its property");
}

// Quarter turns, clockwise seen from above.
int turns(Rotation r) noexcept { return static_cast<int>(r); }

std::string_view turned_side(std::string_view side, Mirror mirror, Rotation rotation) noexcept {
    constexpr std::array<std::string_view, 4> ring{"north", "east", "south", "west"};
    const auto it = std::ranges::find(ring, side);
    if (it == ring.end()) return side;
    auto i = static_cast<int>(it - ring.begin());
    if ((mirror == Mirror::left_right && i % 2 == 0) || (mirror == Mirror::front_back && i % 2 == 1)) i ^= 2;
    return ring[static_cast<std::size_t>((i + turns(rotation)) % 4)];
}

std::string turned_rail(std::string_view shape, Mirror mirror, Rotation rotation) {
    constexpr std::string_view climb = "ascending_";
    if (shape.starts_with(climb)) return std::string(climb) + std::string(turned_side(shape.substr(climb.size()), mirror, rotation));
    const auto cut = shape.find('_');
    auto a = turned_side(shape.substr(0, cut), mirror, rotation), b = turned_side(shape.substr(cut + 1), mirror, rotation);
    const auto rank = [](std::string_view s) { return s == "north" ? 0 : s == "south" ? 1 : s == "east" ? 2 : 3; };
    // The names have one order: north_south, east_west, south_east, north_west.
    if (rank(a) > rank(b)) std::swap(a, b);
    return std::string(a) + "_" + std::string(b);
}
} // namespace

Kind kind(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return Kind::none;
    const auto& b = blocks();
    const auto raw = state.registry_state();
    if (raw < b.low || raw > b.high) return Kind::none;
    const auto block = registry::block_of(raw);
    return block == b.structure ? Kind::structure : block == b.jigsaw ? Kind::jigsaw : Kind::none;
}

Mode mode(BlockState state) {
    const auto it = std::ranges::find(modes, property(state, "mode"));
    if (it == modes.end()) throw std::logic_error("structure block mode");
    return static_cast<Mode>(it - modes.begin());
}

BlockState with_mode(Mode mode) {
    static const auto states = [] {
        std::array<std::uint32_t, 4> out{};
        for (std::size_t i = 0; i < 4; ++i) {
            const std::array<registry::Property, 1> p{registry::Property{"mode", std::string(modes[i])}};
            out[i] = registry::state_of(blocks().structure, p).value();
        }
        return out;
    }();
    return BlockState::registered(states[static_cast<std::size_t>(mode)]);
}

Direction front(BlockState state) {
    const auto text = property(state, "orientation");
    const auto it = std::ranges::find(directions, std::string_view(text).substr(0, text.find('_')));
    if (it == directions.end()) throw std::logic_error("jigsaw orientation");
    return static_cast<Direction>(it - directions.begin());
}

bool matches(BlockState state, const contracts::editor::Record& record) {
    switch (kind(state)) {
    case Kind::structure: return record.structure() && record.structure()->mode == mode(state);
    case Kind::jigsaw: return record.jigsaw() != nullptr;
    case Kind::none: break;
    }
    return false;
}

contracts::editor::Record initial(BlockState state) {
    switch (kind(state)) {
    case Kind::structure: {
        contracts::editor::Structure s;
        s.mode = mode(state);
        return contracts::editor::Record(std::move(s));
    }
    case Kind::jigsaw: return contracts::editor::Record(contracts::editor::Jigsaw{});
    case Kind::none: break;
    }
    return {};
}

BlockState turned(BlockState state, Mirror mirror, Rotation rotation) {
    if (mirror == Mirror::none && rotation == Rotation::none) return state;
    const auto raw = physics::registry_state_of(state);
    const auto block = raw ? registry::block_of(*raw) : std::nullopt;
    if (!block) return state;
    auto properties = registry::properties(*raw);
    if (properties.empty()) return state;
    const auto name = registry::game_name(*block);
    const bool stairs = name.ends_with("_stairs"), door = name.ends_with("_door");
    const bool fixed_sides = name == "fire" || name == "chorus_plant";
    const auto find = [&](std::string_view key) -> registry::Property* {
        const auto it = std::ranges::find(properties, key, &registry::Property::first);
        return it == properties.end() ? nullptr : &*it;
    };
    if (auto* facing = find("facing")) {
        const bool across = facing->second == "north" || facing->second == "south";
        const bool along = facing->second == "east" || facing->second == "west";
        // Stairs mirrored along their own direction turn round, and then
        // their corners change sides; other mirrors leave them alone.
        const bool flips = (mirror == Mirror::left_right && across) || (mirror == Mirror::front_back && along);
        if (stairs && flips) {
            auto& shape = find("shape")->second;
            if (mirror == Mirror::left_right || std::string_view(shape).starts_with("outer")) {
                if (std::string_view(shape).ends_with("_left")) shape = (shape.substr(0, shape.size() - 4)) + "right";
                else if (std::string_view(shape).ends_with("_right")) shape = (shape.substr(0, shape.size() - 5)) + "left";
            }
        }
        if (door && mirror != Mirror::none) {
            auto& hinge = find("hinge")->second;
            hinge = hinge == "left" ? "right" : "left";
        }
        const bool anvil = name == "anvil" || name == "chipped_anvil" || name == "damaged_anvil";
        facing->second = std::string(turned_side(facing->second, anvil ? Mirror::none : mirror, rotation));
    }
    if (auto* axis = find("axis"); axis && turns(rotation) % 2) {
        if (axis->second == "x") axis->second = "z";
        else if (axis->second == "z") axis->second = "x";
    }
    if (auto* turn = find("rotation")) {
        int k{};
        const std::string text(turn->second);
        std::from_chars(text.data(), text.data() + text.size(), k);
        if (mirror == Mirror::left_right) k = 24 - k;
        else if (mirror == Mirror::front_back) k = 16 - k;
        turn->second = std::to_string((k + 4 * turns(rotation)) % 16);
    }
    if (auto* shape = find("shape"); shape && !stairs) shape->second = turned_rail(shape->second, mirror, rotation);
    if (auto* pose = find("orientation")) {
        const std::string text(pose->second);
        const auto cut = text.find('_');
        pose->second = std::string(turned_side(std::string_view(text).substr(0, cut), mirror, rotation)) + "_" +
            std::string(turned_side(std::string_view(text).substr(cut + 1), mirror, rotation));
    }
    if (!fixed_sides && find("north") && find("south") && find("east") && find("west")) {
        const auto before = properties;
        for (const auto& p : before)
            if (p.first == "north" || p.first == "east" || p.first == "south" || p.first == "west")
                find(turned_side(p.first, mirror, rotation))->second = p.second;
    }
    const auto next = registry::state_of(*block, properties);
    if (!next) throw std::logic_error("no turned state of " + registry::notation(*raw));
    return physics::modeled_state_of(*next).value_or(BlockState::registered(*next));
}

contracts::BlockPos turned(contracts::BlockPos p, Mirror mirror, Rotation rotation) noexcept {
    if (mirror == Mirror::left_right) p.z = -p.z;
    if (mirror == Mirror::front_back) p.x = -p.x;
    for (int i = 0; i < turns(rotation); ++i) p = {-p.z, p.y, p.x};
    return p;
}

contracts::Vec3 turned(contracts::Vec3 p, Mirror mirror, Rotation rotation) noexcept {
    if (mirror == Mirror::left_right) p.z = 1 - p.z;
    if (mirror == Mirror::front_back) p.x = 1 - p.x;
    for (int i = 0; i < turns(rotation); ++i) p = {1 - p.z, p.y, p.x};
    return p;
}

float turned_yaw(float yaw, Mirror mirror, Rotation rotation) noexcept {
    if (mirror == Mirror::left_right) yaw = 180 - yaw;
    if (mirror == Mirror::front_back) yaw = -yaw;
    yaw += 90.0f * static_cast<float>(turns(rotation));
    yaw = std::fmod(yaw, 360.0f);
    return yaw < 0 ? yaw + 360.0f : yaw;
}
} // namespace circuit::gameplay::editor_cell
