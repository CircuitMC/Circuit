// SPDX-License-Identifier: AGPL-3.0-only
// Maps' areas and markers as both official servers compute them (client/maps,
// both versions identical; minecraft.wiki "Map").
#include <circuit/gameplay/maps.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <cmath>
#include <algorithm>
#include <set>

namespace circuit::gameplay {

namespace {
constexpr std::string_view banner_dyes[] {
    "white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
    "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black",
};
}

bool is_banner(BlockState state) noexcept {
    return state.is(BlockType::other) && registry::block_entity_type(state.registry_state()) == "banner";
}

std::optional<std::uint8_t> banner_dye(std::string_view color) noexcept {
    const auto it = std::ranges::find(banner_dyes, color);
    if (it == std::end(banner_dyes)) return {};
    return static_cast<std::uint8_t>(it - std::begin(banner_dyes));
}

std::string_view banner_color(std::uint8_t dye) noexcept {
    return dye < std::size(banner_dyes) ? banner_dyes[dye] : std::string_view{};
}

void MapData::track_frame(MapFrame frame, bool remove) {
    auto found = std::ranges::find(frames, frame.pos, &MapFrame::pos);
    if (remove) {
        if (found != frames.end() && found->entity == frame.entity) frames.erase(found);
    } else if (tracking_position) {
        if (found != frames.end()) *found = frame;
        else if (room_for_marker()) frames.push_back(frame);
    }
}

bool MapData::valid_markers() const {
    if (banners.size() > map_marker_limit || frames.size() > map_marker_limit) return false;
    std::set<contracts::BlockPos> seen;
    for (const auto& p : banners) {
        if (p.facing > 15 || banner_color(p.dye).empty() || p.label.bytes().size() > map_name_limit ||
            !contracts::within_border(p.pos) || !seen.insert(p.pos).second) return false;
    }
    seen.clear();
    for (const auto& p : frames) {
        if (!contracts::within_border(p.pos) || !seen.insert(p.pos).second ||
            p.facing > 16 || p.angle < -360 || p.angle > 360 || p.angle % 90 != 0) return false;
    }
    return true;
}

std::int32_t map_center(double coordinate, std::uint8_t scale) noexcept {
    const std::int32_t size = static_cast<std::int32_t>(map_side) << scale;
    const auto cell = static_cast<std::int32_t>(std::floor((coordinate + 64.0) / size));
    return cell * size + size / 2 - 64;
}

// Nether compasses take sixteen headings, changing every ten daylight ticks.
std::uint8_t ceiling_heading(std::int64_t day_time) noexcept {
    const auto t = static_cast<std::uint32_t>(day_time / 10);
    return static_cast<std::uint8_t>((t * (108401u * t + 121u) >> 15) & 15u);
}

// A two-tone periodic pattern, fitted to the axes of a stock map.
// Project each column onto one axis and evaluate its phase modulo 2^21.
// Unsigned products keep the low bits defined across the world border.
std::uint8_t ceiling_pixel(std::int32_t x, std::int32_t z) noexcept {
    const std::uint32_t column = std::uint32_t(x) + std::uint32_t(z) * 231871u;
    const auto phase = column * (1926993u * column + 11u);
    return phase & (1u << 20) ? 45 : 41;
}

std::optional<std::uint8_t> decoration_type(std::string_view name) noexcept {
    constexpr std::string_view ids[]{
        "player", "frame", "red_marker", "blue_marker", "target_x",
        "target_point", "player_off_map", "player_off_limits", "mansion", "monument",
        "banner_white", "banner_orange", "banner_magenta", "banner_light_blue", "banner_yellow",
        "banner_lime", "banner_pink", "banner_gray", "banner_light_gray", "banner_cyan",
        "banner_purple", "banner_blue", "banner_brown", "banner_green", "banner_red",
        "banner_black", "red_x", "village_desert", "village_plains", "village_savanna",
        "village_snowy", "village_taiga", "jungle_temple", "swamp_hut", "trial_chambers",
    };
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    for (std::size_t i = 0; i < std::size(ids); ++i)
        if (ids[i] == name) return static_cast<std::uint8_t>(i);
    return {};
}

std::optional<MapMarker> positioned_marker(const MapData& map, std::uint8_t type,
                                          double x, double z, float yaw) noexcept {
    if (!std::isfinite(x) || !std::isfinite(z) || !std::isfinite(yaw) || map.scale > max_map_scale) return {};
    // Pixels from the center, in single precision; a marker's position is in
    // half pixels: twice the offset plus 0.5, truncated toward zero (0.8 and
    // -0.8 pixels give 2 and -1).
    const auto factor = static_cast<float>(1 << map.scale);
    const float rx = static_cast<float>(x - map.x_center) / factor;
    const float rz = static_cast<float>(z - map.z_center) / factor;
    const auto half = [](float r) { return static_cast<std::int8_t>(static_cast<std::int32_t>(static_cast<double>(r * 2.0f) + 0.5)); };
    if (rx >= -63.0f && rz >= -63.0f && rx <= 63.0f && rz <= 63.0f) {
        // The yaw wrapped to [-180, 180), 8 degrees further from 0, in whole
        // sixteenths of a turn toward 0 (yaws 12, 34 and -12 give 0, 1, 0).
        float wrapped = std::fmod(yaw, 360.0f);
        if (wrapped >= 180.0f) wrapped -= 360.0f;
        if (wrapped < -180.0f) wrapped += 360.0f;
        wrapped += wrapped < 0.0f ? -8.0f : 8.0f;
        const auto direction = static_cast<std::int32_t>(static_cast<double>(wrapped) * 16.0 / 360.0);
        return MapMarker{type, half(rx), half(rz), static_cast<std::uint8_t>(direction & 15)};
    }
    if (type != player_marker) return {};
    const bool near = std::abs(rx) < 320.0f && std::abs(rz) < 320.0f;
    if (near || map.unlimited_tracking) {
        const auto edge = [&](float r) { return r <= -63.0f ? std::int8_t{-128} : r >= 63.0f ? std::int8_t{127} : half(r); };
        return MapMarker{near ? player_off_map_marker : player_off_limits_marker, edge(rx), edge(rz), 0};
    }
    return std::nullopt;
}

std::optional<MapMarker> player_marker_on(const MapData& map, double x, double z, float yaw) noexcept {
    if (!map.tracking_position) return {};
    return positioned_marker(map, player_marker, x, z, yaw);
}

MapData zoomed_map(const MapData& map) {
    MapData out = map;
    out.scale = static_cast<std::uint8_t>(map.scale + 1);
    out.x_center = map_center(map.x_center, out.scale);
    out.z_center = map_center(map.z_center, out.scale);
    out.locked = false;
    out.colors.assign(map_pixels, 0);
    out.banners.clear();
    out.frames.clear();
    out.holders.clear();
    return out;
}

MapData locked_map(const MapData& map) {
    MapData out = map;
    out.locked = true;
    out.frames.clear();
    out.holders.clear();
    return out;
}

} // namespace circuit::gameplay
