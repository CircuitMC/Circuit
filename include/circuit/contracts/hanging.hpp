// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/projectile.hpp>
#include <array>
#include <optional>
#include <string_view>

namespace circuit::contracts {

struct Canvas {
    std::string_view name;
    std::uint8_t width, height;
    bool placeable;
};

// Measurements and placement membership from the 1.21.4/1.21.8
// painting_variant JSON registries and the vanilla placeable tag.
// Stable internal indices use the union of both registries.
inline constexpr Canvas paintings[]{
    {"minecraft:alban",1,1,true},
    {"minecraft:aztec",1,1,true},
    {"minecraft:aztec2",1,1,true},
    {"minecraft:backyard",3,4,true},
    {"minecraft:baroque",2,2,true},
    {"minecraft:bomb",1,1,true},
    {"minecraft:bouquet",3,3,true},
    {"minecraft:burning_skull",4,4,true},
    {"minecraft:bust",2,2,true},
    {"minecraft:cavebird",3,3,true},
    {"minecraft:changing",4,2,true},
    {"minecraft:cotan",3,3,true},
    {"minecraft:courbet",2,1,true},
    {"minecraft:creebet",2,1,true},
    {"minecraft:dennis",3,3,true},
    {"minecraft:donkey_kong",4,3,true},
    {"minecraft:earth",2,2,false},
    {"minecraft:endboss",3,3,true},
    {"minecraft:fern",3,3,true},
    {"minecraft:fighters",4,2,true},
    {"minecraft:finding",4,2,true},
    {"minecraft:fire",2,2,false},
    {"minecraft:graham",1,2,true},
    {"minecraft:humble",2,2,true},
    {"minecraft:kebab",1,1,true},
    {"minecraft:lowmist",4,2,true},
    {"minecraft:match",2,2,true},
    {"minecraft:meditative",1,1,true},
    {"minecraft:orb",4,4,true},
    {"minecraft:owlemons",3,3,true},
    {"minecraft:passage",4,2,true},
    {"minecraft:pigscene",4,4,true},
    {"minecraft:plant",1,1,true},
    {"minecraft:pointer",4,4,true},
    {"minecraft:pond",3,4,true},
    {"minecraft:pool",2,1,true},
    {"minecraft:prairie_ride",1,2,true},
    {"minecraft:sea",2,1,true},
    {"minecraft:skeleton",4,3,true},
    {"minecraft:skull_and_roses",2,2,true},
    {"minecraft:stage",2,2,true},
    {"minecraft:sunflowers",3,3,true},
    {"minecraft:sunset",2,1,true},
    {"minecraft:tides",3,3,true},
    {"minecraft:unpacked",4,4,true},
    {"minecraft:void",2,2,true},
    {"minecraft:wanderer",1,2,true},
    {"minecraft:wasteland",1,1,true},
    {"minecraft:water",2,2,false},
    {"minecraft:wind",2,2,false},
    {"minecraft:wither",2,2,true},
};
static_assert(paintings[14].name == "minecraft:dennis");

inline constexpr std::optional<std::uint8_t> painting_index(std::string_view name, int protocol) {
    for (std::size_t i = 0; i < std::size(paintings); ++i) {
        const auto key = paintings[i].name;
        if ((key == name || key.substr(10) == name) && (i != 14 || protocol == 772))
            return static_cast<std::uint8_t>(i);
    }
    return {};
}

// A painting as a wall object keeps it. Packs add variants behind the
// game's own and change sizes: `size` is width - 1 and, four bits higher,
// height - 1. Zero stands for the size in `paintings`, or for one block.
struct Hung {
    std::uint8_t variant{}, size{};
    bool operator==(const Hung&) const = default;
    [[nodiscard]] constexpr int width() const noexcept { return own() ? paintings[variant].width : (size & 15) + 1; }
    [[nodiscard]] constexpr int height() const noexcept { return own() ? paintings[variant].height : (size >> 4) + 1; }
private:
    [[nodiscard]] constexpr bool own() const noexcept { return !size && variant < std::size(paintings); }
};

struct WallObject {
    BlockPos cell{};
    Direction face{Direction::north};
    ItemStack item{};
    float chance{1.f};
    std::uint8_t variant{}, rotation{}; // a painting keeps Hung::size in `rotation`
    bool invisible{}, fixed{}, silent{}, glowing{}, invulnerable{}, no_gravity{};
    bool operator==(const WallObject&) const = default;
    [[nodiscard]] bool valid(bool art) const noexcept {
        if (!within_border(cell) || cell.y < -4096 || cell.y > 4095 || static_cast<unsigned>(face) > 5) return false;
        if (art)
            return face >= Direction::north && !fixed && !invisible && item == ItemStack{} && chance == 1.f;
        return !variant && rotation < 8 && chance >= 0.f && chance <= 1.f &&
               (item.empty() ? item == ItemStack{} : item.count == 1);
    }
    [[nodiscard]] Hung painting() const noexcept { return {variant, rotation}; }
    void hang(Hung painting) noexcept {
        variant = painting.variant;
        rotation = painting.size;
    }
    [[nodiscard]] Vec3 center(bool art) const noexcept {
        const auto d = offset(face);
        const auto w = art && !(painting().width()%2) ? .5 : 0.;
        const auto h = art && !(painting().height()%2) ? .5 : 0.;
        constexpr double plane = 15./32.;
        return {cell.x+.5-d.dx*plane+d.dz*w,cell.y+.5-d.dy*plane+h,cell.z+.5-d.dz*plane-d.dx*w};
    }
    [[nodiscard]] float yaw() const noexcept {
        return face == Direction::north ? 180.f : face == Direction::west ? 90.f : face == Direction::east ? 270.f : 0.f;
    }
    [[nodiscard]] float pitch() const noexcept {
        return face == Direction::up ? -90.f : face == Direction::down ? 90.f : 0.f;
    }
    [[nodiscard]] std::uint8_t flags() const noexcept {
        return invisible | fixed << 1 | silent << 2 | glowing << 3 | invulnerable << 4 | no_gravity << 5;
    }
    bool flags(std::uint8_t bits) noexcept {
        if (bits >= 64) return false;
        invisible = bits & 1;
        fixed = bits & 2;
        silent = bits & 4;
        glowing = bits & 8;
        invulnerable = bits & 16;
        no_gravity = bits & 32;
        return true;
    }
};

struct HangingSummon {
    WallObject object{};
    std::vector<std::string> tags{};
    bool operator==(const HangingSummon&) const = default;
};
} // namespace circuit::contracts
