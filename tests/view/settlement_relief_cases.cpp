// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/structure_fossil.hpp"
#include <cmath>

namespace circuit::test {
namespace {
namespace survey = server::jigsaw;
using Adapt = survey::Settlement::Relief;
using Samples = std::array<double,32 * 256>;

Samples influence(int ground, Adapt adaptation) {
    survey::Entry element{};
    survey::Piece room{&element,server::TemplateRotation::clockwise_90,{0,ground-1,0},
                       {{-4,ground-1,0},{0,ground+4,4}},{}};
    const survey::Assembly plan{{room},room.box,ground};
    Samples values{};
    survey::settlement_relief({},values,plan,32,adaptation);
    return values;
}

CIRCUIT_TEST("projected foundations use skin and volume falloff above and below an artificial density plane") {
    const auto solid = [](const Samples& data, int x, int y) {
        return data[(y-32)*256+32+x] + 1. - (y+64.)/112. > 0;
    };
    const auto skin = influence(56,Adapt::thin);
    const auto volume = influence(56,Adapt::box);
    require(solid(skin,3,49) && !solid(volume,3,49) && solid(volume,3,50) &&
            !solid(skin,3,55) && !solid(volume,3,55), "a gap under the raised wall only in the box case");
    require(solid(influence(42,Adapt::thin),6,45) && !solid(influence(42,Adapt::box),6,45),
            "a buried chamber cuts above its own roof");
    require(influence(42,Adapt::none) == Samples{}, "an unadapted envelope contributes nothing");
}

CIRCUIT_TEST("a buried piece blends around the ground anchor independent of its roof") {
    const auto mound = influence(48,Adapt::bury);
    const auto at = [&](int x,int y) { return mound[(y-32)*256+2*16+x]; };
    require(at(0,48)==1 && at(3,48)==.5 && at(6,48)==0 &&
            at(0,42)==.5 && at(0,54)==.5 && at(0,60)==0, "elliptic footprint");
    const auto solid = [](const Samples& data, int x, int y) {
        return data[(y-32)*256+32+x] + 1. - (y+64.)/112. > 0;
    };
    const auto raised = influence(56,Adapt::bury);
    require(solid(raised,5,59) && !solid(raised,5,60) &&
            solid(raised,4,62) && !solid(raised,4,63), "outer rim of the calibrated hill");
}

CIRCUIT_TEST("a terrain-matching road contributes only through half-strength junctions on its saved plane") {
    survey::Entry road{};
    road.follows_surface = true;
    survey::Piece piece{&road,server::TemplateRotation::none,{0,44,0},{{0,44,0},{7,52,7}},{}};
    survey::Assembly plan{{piece},piece.box,48};
    Samples slope{},joint{},reference{};
    survey::settlement_relief({},slope,plan,32,Adapt::thin);
    require(slope == Samples{}, "no independent platform under projected roads");
    plan.pieces.front().junctions.push_back({{1,51,4},3,-2});
    survey::settlement_relief({},joint,plan,32,Adapt::box);
    survey::thin_relief({},reference,{{1,46,4},{1,46,4}},32);
    for (std::size_t i = 0; i < reference.size(); ++i)
        require(std::abs(joint[i]*2.-reference[i]) < 1.e-14, "junction at local ground");
}
} // namespace
} // namespace circuit::test
