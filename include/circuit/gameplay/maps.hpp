// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/block.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

// Maps as both official servers keep and show them (client/maps;
// minecraft.wiki "Map" and "Map item format").
namespace circuit::gameplay {

// A map shows 128 by 128 pixels; its scale (0 to 4) makes each pixel
// 1 << scale blocks across.
inline constexpr std::size_t map_side = 128;
inline constexpr std::size_t map_pixels = map_side * map_side;
inline constexpr std::uint8_t max_map_scale = 4;

// A player who held a map, with the number of ticks they explored it (its
// step); forgotten once they no longer carry it, as on both official
// servers, which do not save it.
struct MapHolder {
    contracts::PlayerKey player;
    std::uint32_t step{};
    bool operator==(const MapHolder&) const = default;
};

// Positions, not entity IDs, identify attachments on disk. A frame in
// an unloaded chunk still decorates the map. Names are network text NBT.
struct MapBanner {
    contracts::BlockPos pos{};
    std::uint8_t dye{};
    contracts::Blob label{};
    // A pin keeps the direction sampled when it was added.
    std::uint8_t facing{8};
    bool operator==(const MapBanner&) const = default;
};
struct MapFrame {
    contracts::BlockPos pos{};
    std::int32_t angle{}, entity{};
    std::uint8_t facing{16}; // 16 uses the saved wall angle
    bool operator==(const MapFrame&) const = default;
};
inline constexpr std::size_t map_marker_limit = 256;
inline constexpr std::size_t map_name_limit = 1u << 16;
[[nodiscard]] bool is_banner(BlockState) noexcept;
[[nodiscard]] std::optional<std::uint8_t> banner_dye(std::string_view) noexcept;
[[nodiscard]] std::string_view banner_color(std::uint8_t) noexcept;

// A map's data (data/map_<id>.dat): the center of the area it shows, its
// scale and dimension, whether it is locked, whether it shows the players
// carrying it and also far off it, and its pixels' colors row by row (0:
// unexplored; else a base color times 4 plus its shade). Its holders are not
// saved in map files.
struct MapData {
    std::int32_t id{};
    std::int32_t x_center{}, z_center{};
    std::uint8_t scale{};
    contracts::DimensionId dimension{};
    bool locked{};
    bool tracking_position{true};
    bool unlimited_tracking{};
    std::vector<std::uint8_t> colors = std::vector<std::uint8_t>(map_pixels);
    std::vector<MapHolder> holders; // in the order they first explored it
    std::vector<MapBanner> banners{};
    std::vector<MapFrame> frames{};
    [[nodiscard]] bool valid_markers() const;
    void track_frame(MapFrame frame, bool remove);
    [[nodiscard]] bool room_for_marker() const noexcept { return banners.size() + frames.size() < map_marker_limit; }
    bool operator==(const MapData&) const = default;
};

// The center of the map of a scale whose area holds a coordinate: the areas
// make a grid of 128 << scale blocks with a corner at -64.
[[nodiscard]] std::int32_t map_center(double coordinate, std::uint8_t scale) noexcept;

// A marker on a map as its data packet carries it: the type (0 a player, 6 a
// player off the map), the position in half pixels from the center (-128 to
// 127) and the direction in sixteenths of a turn.
struct MapMarker {
    std::uint8_t type{};
    std::int8_t x{}, z{};
    std::uint8_t direction{};
    contracts::Blob label{};
    bool operator==(const MapMarker&) const = default;
};
inline constexpr std::uint8_t player_marker = 0;
inline constexpr std::uint8_t player_off_map_marker = 6;
inline constexpr std::uint8_t player_off_limits_marker = 7;
inline constexpr std::uint8_t frame_marker = 1;
// Item decoration names use the same marker registry in both protocols.
[[nodiscard]] std::optional<std::uint8_t> decoration_type(std::string_view name) noexcept;
[[nodiscard]] std::optional<MapMarker> positioned_marker(const MapData&, std::uint8_t type,
                                                        double x, double z, float rotation) noexcept;

// The marker of a player at `x`, `z` facing `yaw` on a map of their
// dimension: on the map within 63 pixels of its center; beside it, on its
// edge, while within 320 pixels on both axes. Unlimited tracking
// distinguishes a more distant player with an off-limits marker.
[[nodiscard]] std::optional<MapMarker> player_marker_on(const MapData& map, double x, double z, float yaw) noexcept;

// The data a cartography table makes: a map of the next scale over the area
// around the old one's center (unexplored), and a locked copy.
[[nodiscard]] MapData zoomed_map(const MapData& map);
[[nodiscard]] MapData locked_map(const MapData& map);

// Map colors (minecraft.wiki "Map item format"): base colors 0 to 61, each
// drawn in four shades; 0 (NONE) shows what lies beneath.
inline constexpr std::uint8_t map_none = 0;
inline constexpr std::uint8_t map_stone = 11;
[[nodiscard]] std::uint8_t ceiling_heading(std::int64_t day_time) noexcept;
// Color of a filled Nether map pixel, including its shade. The supplied
// coordinates are the north-west block of the sampled square.
[[nodiscard]] std::uint8_t ceiling_pixel(std::int32_t x, std::int32_t z) noexcept;
inline constexpr std::uint8_t map_water = 12;

// How a held map draws a block state (tests/fixtures/maps/colors-*.txt, as
// both official servers draw every state): its base color, and whether it
// holds water (the depth of water under a surface counts it).
struct MapLook {
    std::uint8_t color{};
    bool water{};
    bool operator==(const MapLook&) const = default;
};
// The looks of every state of a release: a block's color, by one property
// for some (logs by their axis, beds by their part, wheat by its age). A
// state that holds water draws WATER unless its top bears a block whole (top
// slabs and trapdoors, copper grates); barriers always do, and rails,
// ladders, iron bars, chains and glass panes never.
class MapLooks {
public:
    explicit MapLooks(std::string_view release);
    [[nodiscard]] MapLook of(BlockState s) const;
    // A registry state's (registry::state_of), for checks against the observations.
    [[nodiscard]] MapLook of_registry(std::uint32_t state) const;

private:
    std::vector<MapLook> registry_;                       // by registry state
    std::unordered_map<std::uint32_t, MapLook> modeled_; // by raw state
};
// Built once per release.
const MapLooks& map_looks(std::string_view release);

} // namespace circuit::gameplay
