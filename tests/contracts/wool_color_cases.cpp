// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

TickInput summon(const SpawnAnimal& body) {
    return TickInput{1, {{1, body, DimensionId::overworld}}};
}

CIRCUIT_TEST("each nonwhite sheep profile encodes its own color and preserves white history") {
    for (unsigned mode = 0; mode < 3; ++mode) {
        SpawnAnimal body{AnimalSpecies::sheep, {2.5, -60, 4.5}, mode ? 0 : -10, 0};
        body.controlled_livestock = mode == 1;
        body.mobile_livestock = mode == 2;
        auto original = encode_tick_input(summon(body));
        const auto white_tag = mode == 0 ? 59 : mode == 1 ? 74 : 76;
        require(original.size() == 56 && original.at(20) == static_cast<std::byte>(white_tag) &&
                decode_tick_input(original) == summon(body), "unchanged old profile");
        original[20] = std::byte{90};
        original.push_back(static_cast<std::byte>(mode));
        original.push_back(std::byte{});
        for (std::uint8_t color = 1; color < 16; ++color) {
            body.wool_color = color;
            original.back() = static_cast<std::byte>(color);
            const auto request = summon(body);
            require(encode_tick_input(request) == original && decode_tick_input(original) == request,
                    "canonical tag, species, mode and color");
            require(!supports_extensions(request.commands, player_rules) &&
                    !decode_tick_input(original, {}, true, true, true, false), "never in old histories");
            for (auto id : {"java-1.21.4", "java-1.21.8"}) {
                const auto& b = **BundleRegistry::select_for_replay(id, portal_rules);
                ReplayLog log{id, std::string(portal_rules), 41, {request}, std::string(b.rules->block_registry)};
                require(decode_replay(encode_replay(log).value()) == log, "lossless current history");
                log.rules_id = std::string(player_rules);
                require(!encode_replay(log), "reject v14 history");
            }
        }
    }
}

CIRCUIT_TEST("colored sheep reject noncanonical values and every partial input") {
    SpawnAnimal body{AnimalSpecies::sheep, {0.5, -60, 1.5}};
    body.wool_color = 14;
    const auto original = encode_tick_input(summon(body));
    for (std::size_t n = 0; n < original.size(); ++n)
        require(!decode_tick_input(std::span(original).first(n)), "partial record");
    for (const auto bad : {0, 16, 64, 255}) {
        auto bytes = original;
        bytes.back() = static_cast<std::byte>(bad);
        require(!decode_tick_input(bytes), "invalid or redundant color byte");
        if (bad) {
            auto invalid = body;
            invalid.wool_color = static_cast<std::uint8_t>(bad);
            require(!encode_tick_input(summon(invalid), {}), "out of range before narrowing");
        }
    }
    for (const auto index : {22U, 56U}) {
        auto bytes = original;
        bytes.at(index) = index == 22 ? static_cast<std::byte>(AnimalSpecies::cow) : std::byte{3};
        require(!decode_tick_input(bytes), "foreign species or mode");
    }
    for (auto kind : {AnimalSpecies::chicken, AnimalSpecies::pig, AnimalSpecies::cow}) {
        body.species = kind;
        if (kind == AnimalSpecies::chicken) body.egg_lay_time = 5000;
        else body.egg_lay_time.reset();
        require(!encode_tick_input(summon(body), {}), "other species");
    }
}
} // namespace
