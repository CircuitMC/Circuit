// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

TickInput request(SpawnAnimal animal, DimensionId level = DimensionId::overworld) {
    return TickInput{1, {{1, animal, level}}};
}

CIRCUIT_TEST("controlled cows use a separate tag and old animal commands retain their own bytes") {
    SpawnAnimal cow{AnimalSpecies::cow, {-0.5, -60, 1.5}, 0, 600};
    const auto old = request(cow);
    auto bytes = encode_tick_input(old);
    require(bytes.size() == 56 && bytes.at(20) == std::byte{59} && decode_tick_input(bytes) == old,
            "historical animal input");
    cow.controlled_cow = true;
    const auto active = request(cow);
    const auto encoded = encode_tick_input(active);
    bytes[20] = std::byte{69};
    require(encoded == bytes && decode_tick_input(encoded) == active && !decode_tick_input(encoded, {}, true, true, true, false),
            "typed fields match but the activated behavior is explicit");
    for (std::size_t i = 0; i < encoded.size(); ++i)
        require(!decode_tick_input(std::span(encoded).first(i)), "reject every short body");
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        ReplayLog old_world{id, std::string(player_rules), 41, {old}, std::string(bundle.rules->block_registry)};
        auto original = encode_replay(old_world).value();
        old_world.ticks.front() = active;
        require(!supports_extensions(active.commands, player_rules) && !encode_replay(old_world) &&
                !check_replay_rules(old_world, bundle), "version 14 cannot replay a controlled animal");
        original[original.size() - encoded.size() + 20] = std::byte{69};
        require(!decode_replay(original), "a new tag is not valid in a historical log");
        const auto& current = **BundleRegistry::select_for_replay(id, portal_rules);
        const ReplayLog new_world{id, std::string(portal_rules), 41, {active}, std::string(current.rules->block_registry)};
        require(decode_replay(encode_replay(new_world).value()) == new_world, "the v15 codec retains the new input");
        require(!supports_extensions(active.commands, portal_rules) && !check_replay_rules(new_world, current),
                "execution remains unavailable until the simulation can handle a controlled cow");
        require(supports_extensions(old.commands, portal_rules), "the previous cow command keeps its behavior");
    }
}

CIRCUIT_TEST("controlled cow inputs reject foreign species and conflicting counters in both directions") {
    const SpawnAnimal cow{AnimalSpecies::cow, {0.5, -60, 1.5}, 0, 600, {}, true};
    const auto invalid = [](SpawnAnimal body, DimensionId level = DimensionId::overworld) {
        require(!encode_tick_input(request(body, level), {}), "invalid typed writer");
        body.controlled_cow = false;
        auto bytes = encode_tick_input(request(body, level));
        bytes.at(20) = std::byte{69};
        require(!decode_tick_input(bytes), "invalid tagged reader");
    };
    invalid(cow, DimensionId::the_end);
    auto modified = cow;
    modified.species = AnimalSpecies::sheep;
    invalid(modified);
    modified.species = AnimalSpecies::chicken;
    modified.egg_lay_time = 13;
    invalid(modified);
    modified = cow;
    modified.age = -1;
    invalid(modified);
    modified.age = 10;
    invalid(modified);
    modified.in_love = 0;
    require(decode_tick_input(encode_tick_input(request(modified))) == request(modified), "valid adult cooldown");
}
} // namespace
