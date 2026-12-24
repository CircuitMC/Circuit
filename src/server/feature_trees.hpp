// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "feature_program.hpp"
#include "density_json.hpp"
#include <algorithm>
#include <array>
#include <map>

namespace circuit::server::features::trees {
using contracts::Direction;
using namespace density_json;
constexpr std::array sides{Direction::north, Direction::east, Direction::south, Direction::west};
constexpr std::array<std::string_view, 4> faces{"north", "east", "south", "west"};

inline Site shift(Site p, int x, int y, int z) { return {p.x + x, p.y + y, p.z + z}; }
inline Site up(Site p, int n = 1) { return {p.x, p.y + n, p.z}; }
inline float chance(const Json& data, std::string_view k = "probability") {
    return static_cast<float>(number(data, k, 0, 1));
}
inline int param(const Json& data, std::string_view k, int def, int max = 16) {
    return data.find(k) ? integer(data, k, 0, max) : def;
}
inline void fields(const Json& data, std::size_t count) {
    if (data.kind() != Kind::object || data.members().size() != count) unsupported("tree fields");
}
inline bool soil(std::string_view n) {
    return n == "grass_block" || n == "dirt" || n == "coarse_dirt" || n == "rooted_dirt" ||
           n == "mycelium" || n == "podzol" || n == "mud" || n == "muddy_mangrove_roots" ||
           n == "moss_block" || n == "pale_moss_block";
}
// Sorts cells as the official servers iterate a set of them.
void scatter(std::vector<Site>& cells);
inline bool clear(const Material& m) {
    return m.air || m.leaves || m.name == "water" || (m.replaceable && !m.lava && m.name != "fire" &&
           m.name != "soul_fire" && m.name != "snow") || m.name == "azalea" || m.name == "flowering_azalea";
}

enum class Stem { straight, giant, jungle, dark, fork, fancy, bend, cherry, upwards };
enum class Form { blob, bush, spruce, pine, mega, jungle, dark, acacia, fancy, cherry, spread };
struct Branch {
    Stem kind{};
    int base{}, spread{}, extra{}, bottom{}, low{}, high{};
    float probability{};
    Draw count, length, end;
    Names through;
};
struct Crown {
    Form kind{};
    Draw radius, offset, height;
    int attempts{};
    float wide{}, gap{}, hanging{}, extension{};
};
struct Size {
    int bottom{}, lower{}, middle{}, upper{}, top{}, clipped{};
    int margin(int height, int y) const {
        return y < bottom ? lower : y >= height - top || top < 0 ? upper : middle;
    }
};
struct Tip {
    Site p;
    int adjust{};
    bool wide{};
};
struct Tree;
struct Growth {
    const Tree& tree;
    Window& view;
    Stream& rng;
    Site base;
    int height, radius, depth;
    std::vector<Site> logs{}, leaves{}, roots{};
    std::vector<Tip> tips{};
    Direction side() { return sides[rng.below(4)]; }
    bool free(const Material& m) const { return clear(m) || view.plan.yields.contains(m.name); }
    bool open(Site p) const;
    bool log(Site p, char axis = 'y');
    void earth(Site p);
    bool leaf(Site p);
    void trunk();
    void crown(Tip tip);
    void tip(Site p, int delta = 0, bool wide = false) { tips.push_back({p, delta, wide}); }
};

using Decorator = std::function<void(Growth&)>;
using Root = std::function<bool(Growth&, Site)>;
struct Tree {
    State trunk, foliage, dirt;
    std::map<Slot, std::array<Slot, 2>> axes;
    std::map<Slot, Slot> wet;
    Branch stem;
    Crown cap;
    Size size;
    bool force{}, ignore{};
    Draw lift;
    Root root;
    std::vector<Decorator> decorators;
    bool plant(Window& view, Site p, Stream& random) const;
};

Branch branch(const Compiler&, const Json&);
Crown crown(const Json&);
Root roots(const Compiler&, const Json&);
Decorator decoration(const Compiler&, const Json&, const Mask&, int);
} // namespace circuit::server::features::trees
