// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/terrain_noise.hpp"
#include "../support/check.hpp"
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace {
using circuit::auth::Json;
using circuit::server::TerrainNoise;
using circuit::test::require;

auto noise(std::int64_t seed, std::string_view id, std::string_view text) {
    return TerrainNoise::compile(seed, id, Json::parse(text).value());
}

constexpr auto ridge = R"({"firstOctave":-3,"amplitudes":[1]})";
constexpr auto plates = R"({"firstOctave":-6,"amplitudes":[1,0,0.5,0.125]})";
constexpr auto border = R"({"firstOctave":-4,"amplitudes":[0,1,0.25,0,0]})";
constexpr std::int64_t negative_seed = -7294161942382654731LL;

CIRCUIT_TEST("named terrain noise reproduces the independent eight-corner sums with interior and exterior gaps") {
    // Reference vectors use a direct sum of eight weighted projections.
    // The official terrain observations constrain signs at thresholds.
    const auto check = [](const TerrainNoise& n, const std::array<double, 4>& values) {
        const auto exact = [&](double v, int i) { require(std::abs(v - values[i]) <= 1e-12, "noise sample"); };
        exact(n.sample(0., 0., 0.), 0);
        exact(n.sample(-.5, -64., 2.875), 1);
        exact(n.sample(4096., 26., -7.125), 2);
        exact(n.sample(-8237.0625, 251.75, 7315.375), 3);
    };
    check(noise(835017, "lab:ridge", ridge).value(),
          {.024927829967485843, .340604958374765, .31327713394587425, .330545674371436});
    check(noise(negative_seed, "lab:plates", plates).value(),
          {-.25770295152049805, .18837553962014236, -.12901488405847636, .36469076242052656});
    check(noise(-1840961412, "lab:border", border).value(),
          {-.01014202171037978, -.028009763912890784, .04890301779210333, -.1940370242588051});
}

CIRCUIT_TEST("terrain draws do not depend on which side of a column boundary is visited first") {
    const auto a = noise(835017, "lab:ridge", ridge).value();
    const auto b = noise(835017, "lab:ridge", ridge).value();
    // Stone counts from two independently generated worlds. Both
    // releases used the same custom preset and opposite request orders.
    constexpr std::array<std::array<int, 2>, 10> columns{{
        {-1, -1}, {-1, 0}, {0, -1}, {0, 0}, {1, 0}, {255, 0}, {256, 0}, {256, -1}, {-515, 457}, {-514, 457}}};
    std::array<double, columns.size() * 256> samples{};
    int blocks{};
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto [x, z] = columns[i / 256];
        samples[i] = a.sample(16 * x + static_cast<int>(i % 16), 0, 16 * z + static_cast<int>(i / 16 % 16));
        blocks += static_cast<int>(std::ceil((1.5 + samples[i]) * 383. / 3.));
    }
    require(blocks == 488474, "stone count with the vertical ramp");
    for (std::size_t j = samples.size(); j > 0; --j) {
        const auto i = j - 1;
        const auto [x, z] = columns[i / 256];
        require(samples[i] == b.sample(16 * x + static_cast<int>(i % 16), 0, 16 * z + static_cast<int>(i / 16 % 16)),
                "same samples on reverse traversal");
    }
}

CIRCUIT_TEST("noise identity includes the name and seed and zero amplitudes contribute nothing") {
    const auto plain = noise(97, "ridge", ridge).value().sample(10., 4., 11.);
    require(plain == noise(97, "minecraft:ridge", ridge).value().sample(10., 4., 11.), "default namespace");
    require(plain != noise(97, "lab:ridge", ridge).value().sample(10., 4., 11.), "other namespace");
    require(plain != noise(-97, "ridge", ridge).value().sample(10., 4., 11.), "other seed");
    const auto empty = noise(INT64_MIN, "lab:flat", R"({"amplitudes":[0,0,0.0],"firstOctave":-3})").value();
    require(empty.sample(-30'000'000., 319., 29'999'999.) == 0., "empty spectrum");
    const auto negative = noise(97, "ridge", R"({"firstOctave":-3,"amplitudes":[-1]})").value();
    require(negative.sample(10., 4., 11.) == -plain, "signed amplitude");
}

CIRCUIT_TEST("noise resources bound the octave array, names, indices, magnitudes and coordinates") {
    for (auto id : {"", "lab:", ":x", "a:b:c", "minecraft:../p", "/a", "lab:a//b", "lab:x/.", "Upper", "a b"})
        require(!noise(0, id, ridge), "invalid resource name");
    for (auto def : {"null", "0", "{}", R"({"firstOctave":-1.5,"amplitudes":[1]})",
                     R"({"firstOctave":-25,"amplitudes":[1]})", R"({"firstOctave":1,"amplitudes":[1]})",
                     R"({"firstOctave":0,"amplitudes":[]})", R"({"firstOctave":0,"amplitudes":1})",
                     R"({"firstOctave":-3,"amplitudes":[true]})", R"({"firstOctave":-2,"amplitudes":[17]})",
                     R"({"firstOctave":-2,"amplitudes":[1],"other":true})",
                     R"({"firstOctave":0,"amplitudes":[1,1,1,1,1,1,1,1,1,1]})",
                     R"({"firstOctave":-24,"amplitudes":[1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1]})"})
        require(!noise(0, "lab:test", def), "reject unsupported definition");
    const auto field = noise(INT64_MAX, "ridge", ridge).value();
    for (double bad : {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN(), -0x1p46}) {
        bool caught{};
        try { (void)field.sample(0, bad, 0); } catch (const std::invalid_argument&) { caught = true; }
        require(caught, "coordinate outside the supported sampling range");
    }
}
} // namespace
