// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

SpawnAnimal adult() {
    return {.species = AnimalSpecies::cow, .position = {-0.5, -56, 0.5}, .in_love = 600, .mobile_cow = true};
}

CIRCUIT_TEST("normal gravity cattle use a separate tag without changing stationary or controlled histories") {
    auto cow = adult();
    const auto encoded = [](SpawnAnimal body) { return encode_tick_input(TickInput{1, {{1, body}}}); };
    const auto current = encoded(cow);
    require(current.size() == 56 && current.at(20) == std::byte{73} && decode_tick_input(current) == TickInput{1, {{1, cow}}},
            "normal gravity record");
    auto old = current;
    cow.mobile_cow = false;
    old.at(20) = std::byte{59};
    require(encoded(cow) == old && decode_tick_input(old) == TickInput{1, {{1, cow}}}, "stationary payload preserved");
    cow.controlled_cow = true;
    old.at(20) = std::byte{69};
    require(encoded(cow) == old && decode_tick_input(old) == TickInput{1, {{1, cow}}}, "zero speed record preserved");
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        const TickInput one{1, {{1, cow}, {2, adult()}}};
        ReplayLog history{release, std::string(portal_rules), 41, {one}, std::string(bundle.rules->block_registry)};
        auto wire = encode_replay(history).value();
        require(decode_replay(wire) == history, "combination retains both choices");
        const auto offset = 8 + history.bundle_id.size() + 2;
        wire.at(offset + portal_rules.size() - 1) = std::byte{'4'};
        require(!decode_replay(wire), "earlier history must not reinterpret an extended tag");
        history.ticks.front().commands = {{1, adult()}};
        for (auto rules : {player_rules, identity_rules}) {
            history.rules_id = rules;
            require(!encode_replay(history) && !supports_extensions(history.ticks.front().commands, rules),
                    "normal gravity requires a distinct rule domain");
        }
    }
}

CIRCUIT_TEST("the mobile cow tag rejects invalid flags, height fields, counters, species and dimensions") {
    const auto fails = [](auto mutate) {
        auto cow = adult();
        mutate(cow);
        require(!encode_tick_input(TickInput{1, {{1, cow}}}, {}), "invalid body");
    };
    fails([](auto& a) { a.controlled_cow = true; });
    fails([](auto& a) { a.age = -1; });
    fails([](auto& a) { a.age = 1; });
    fails([](auto& a) { a.in_love = -1; });
    fails([](auto& a) { a.egg_lay_time = 10; });
    fails([](auto& a) { a.species = AnimalSpecies::sheep; });
    fails([](auto& a) { a.position.y = std::numeric_limits<double>::quiet_NaN(); });
    fails([](auto& a) { a.position.z = world_border; });
    const TickInput one{1, {{1, adult()}}};
    const auto bytes = encode_tick_input(one);
    for (std::size_t n = 0; n < bytes.size(); ++n)
        require(!decode_tick_input(std::span(bytes).first(n)), "no truncated command");
    for (const auto offset : {21, 22, 47, 51, 55}) {
        auto invalid = bytes;
        invalid.at(offset) = std::byte{3};
        if (offset == 51) invalid.at(54) = std::byte{0xff};
        require(!decode_tick_input(invalid), "invalid mobile record on read");
    }
}

CIRCUIT_TEST("mobile cow histories activate only under the portal rules") {
    const TickInput one{1, {{1, adult()}}};
    require(decode_tick_input(encode_tick_input(one)) == one &&
            supports_extensions(one.commands, portal_rules) && !supports_extensions(one.commands, player_rules),
            "separate activation for normal gravity");
}

CIRCUIT_TEST("controlled sheep and chickens retain their species, timers and replay choices") {
    auto sheep = SpawnAnimal{.species = AnimalSpecies::sheep, .position = {-0.5, -56, 0.5},
                             .in_love = 600, .controlled_livestock = true};
    auto hen = sheep;
    hen.species = AnimalSpecies::chicken;
    hen.egg_lay_time = 6800;
    for (auto body : {sheep, hen}) {
        const auto current = encode_tick_input(TickInput{1, {{1, body}}});
        const bool bird = body.species == AnimalSpecies::chicken;
        require(current.size() == (bird ? 60 : 56) && current.at(20) == std::byte(bird ? 75 : 74), "distinct stable tag");
        require(decode_tick_input(current) == TickInput{1, {{1, body}}}, "complete controlled record");
        for (auto i : {69, 73, bird ? 74 : 75}) {
            auto mixed = current;
            mixed.at(20) = std::byte(i);
            require(!decode_tick_input(mixed), "the tag cannot substitute a different species");
        }
        for (std::size_t n = 0; n < current.size(); ++n)
            require(!decode_tick_input(std::span(current).first(n)), "no incomplete animal");
        auto prior = current;
        prior.at(20) = std::byte{59};
        body.controlled_livestock = false;
        require(encode_tick_input(TickInput{1, {{1, body}}}) == prior &&
                decode_tick_input(prior) == TickInput{1, {{1, body}}}, "stationary bytes preserved");
    }
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        const TickInput one{1, {{1, sheep}, {2, adult()}, {3, hen}}};
        ReplayLog history{release, std::string(portal_rules), 41, {one}, std::string(bundle.rules->block_registry)};
        const auto wire = encode_replay(history).value();
        require(decode_replay(wire) == history, "mixed history");
        for (const auto& body : {sheep, hen}) {
            history.ticks.front().commands = {{1, body}};
            auto changed = encode_replay(history).value();
            changed.at(8 + history.bundle_id.size() + 2 + portal_rules.size() - 1) = std::byte{'4'};
            require(!decode_replay(changed), "a controlled animal cannot enter a v14 history");
            auto old = history;
            old.rules_id = player_rules;
            require(!encode_replay(old), "no downgrade");
        }
    }
}

CIRCUIT_TEST("controlled livestock reject conflicting modes, counters, timers and dimensions") {
    auto sheep = SpawnAnimal{.species = AnimalSpecies::sheep, .position = {-0.5, -56, 0.5},
                             .in_love = 600, .controlled_livestock = true};
    auto hen = sheep;
    hen.species = AnimalSpecies::chicken;
    hen.egg_lay_time = 6800;
    for (auto body : {sheep, hen}) {
        const auto fails = [&](auto change) {
            auto bad = body;
            change(bad);
            require(!encode_tick_input(TickInput{1, {{1, bad}}}, {}), "invalid controlled animal");
        };
        fails([](auto& a) { a.mobile_cow = true; });
        fails([](auto& a) { a.controlled_cow = true; });
        fails([](auto& a) { a.age = 40; });
        fails([](auto& a) { a.age = -1; });
        fails([](auto& a) { a.in_love = -1; });
        fails([](auto& a) { a.species = AnimalSpecies::cow; a.egg_lay_time.reset(); });
        fails([](auto& a) { a.egg_lay_time = a.egg_lay_time ? std::nullopt : std::optional{42}; });
        for (auto dim : {DimensionId::the_end, DimensionId::the_nether})
            require(!encode_tick_input(TickInput{1, {{1, body, dim}}}, {}), "wrong level");
        body.in_love = 0;
        body.age = INT32_MAX;
        if (body.egg_lay_time) body.egg_lay_time = INT32_MIN;
        const TickInput limit{1, {{1, body}}};
        require(decode_tick_input(encode_tick_input(limit)) == limit, "signed timer boundaries");
    }
}

CIRCUIT_TEST("controlled sheep and chickens require v15 for execution") {
    auto a = SpawnAnimal{.species = AnimalSpecies::sheep, .position = {1.5, 3, 0.5}, .controlled_livestock = true};
    for (auto species : {AnimalSpecies::sheep, AnimalSpecies::chicken}) {
        a.species = species;
        if (species == AnimalSpecies::chicken) a.egg_lay_time = 6800;
        const TickInput one{1, {{1, a}}};
        require(supports_extensions(one.commands, portal_rules) && !supports_extensions(one.commands, player_rules),
                "the release history selects the exact rules");
    }
}

CIRCUIT_TEST("mobile sheep and chicken inputs retain the exact species, profile and timer bytes") {
    for (const auto species : {AnimalSpecies::sheep, AnimalSpecies::chicken}) {
        const bool bird = species == AnimalSpecies::chicken;
        SpawnAnimal a{.species = species, .position = {-3.25, -56, 0.5}, .in_love = 600, .mobile_livestock = true};
        if (bird) a.egg_lay_time = 6800;
        const TickInput step{1, {{1, a}}};
        const auto bytes = encode_tick_input(step);
        require(bytes.at(20) == std::byte(bird ? 77 : 76) && decode_tick_input(bytes) == step, "new profile tag");
        for (std::size_t n = 0; n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "no incomplete adult records");
        for (int tag : {69, 73, bird ? 74 : 75, bird ? 76 : 77}) {
            auto wrong = bytes;
            wrong.at(20) = std::byte(tag);
            require(!decode_tick_input(wrong), "species is bound to the input tag");
        }
        for (auto controlled : {false, true}) {
            auto legacy = a;
            legacy.mobile_livestock = false;
            legacy.controlled_livestock = controlled;
            const TickInput old{1, {{1, legacy}}};
            auto unchanged = bytes;
            unchanged.at(20) = std::byte(controlled ? (bird ? 75 : 74) : 59);
            require(encode_tick_input(old) == unchanged && decode_tick_input(unchanged) == old, "prior bytes preserved");
        }
        for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
            const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
            ReplayLog history{game, std::string(portal_rules), 41, {step}, std::string(bundle.rules->block_registry)};
            auto wire = encode_replay(history).value();
            require(decode_replay(wire) == history, "v15 replay");
            wire.at(8 + history.bundle_id.size() + 2 + portal_rules.size() - 1) = std::byte{'4'};
            history.rules_id = player_rules;
            require(!decode_replay(wire) && !encode_replay(history), "no older replay can claim the new profile");
        }
        require(!supports_extensions(step.commands, player_rules), "old simulation must reject before advancement");
        require(supports_extensions(step.commands, portal_rules), "walking flock admitted only under v15");
    }
}

CIRCUIT_TEST("walking livestock rejects ambiguous profiles and foreign timer payloads") {
    for (const auto species : {AnimalSpecies::sheep, AnimalSpecies::chicken}) {
        SpawnAnimal a{.species = species, .position = {1.5, -56, 0.5}, .mobile_livestock = true};
        if (species == AnimalSpecies::chicken) a.egg_lay_time = INT32_MIN;
        const TickInput valid{1, {{1, a}}};
        require(decode_tick_input(encode_tick_input(valid)) == valid, "signed initial egg countdown");
        const auto refuse = [&](auto mutate) {
            auto other = a;
            mutate(other);
            require(!encode_tick_input(TickInput{1, {{1, other}}}, {}), "invalid initial record");
        };
        refuse([](auto& a) { a.controlled_livestock = true; });
        refuse([](auto& a) { a.mobile_cow = true; });
        refuse([](auto& a) { a.controlled_cow = true; });
        refuse([](auto& a) { a.age = -1; });
        refuse([](auto& a) { a.in_love = -1; });
        refuse([](auto& a) { a.age = 100; a.in_love = 600; });
        refuse([](auto& a) { a.species = AnimalSpecies::cow; a.egg_lay_time.reset(); });
        refuse([](auto& a) { a.egg_lay_time = a.egg_lay_time ? std::nullopt : std::optional{23}; });
        for (const auto level : {DimensionId::the_end, DimensionId::the_nether})
            require(!encode_tick_input(TickInput{1, {{1, a, level}}}, {}), "wrong level");
    }
}
CIRCUIT_TEST("pig input reserves one explicit profile byte without widening prior species tags") {
    for (int mode : {0, 1, 2}) {
        SpawnAnimal pig{.species = AnimalSpecies::pig, .position = {-0.5, 64, 1.5}, .in_love = 600,
                        .controlled_livestock = mode == 1, .mobile_livestock = mode == 2};
        TickInput step{1, {{1, pig}}};
        auto bytes = encode_tick_input(step);
        require(bytes.size() == 57 && bytes.at(20) == std::byte{78} && bytes.at(22) == std::byte{4} &&
                bytes.back() == std::byte(mode) && decode_tick_input(bytes) == step, "pig mode round trip");
        for (std::size_t n = 0; n < bytes.size(); ++n)
            require(!decode_tick_input(std::span(bytes).first(n)), "an incomplete mode cannot default to stationary");
        for (int code : {3, 4, 255}) {
            auto bad = bytes;
            bad.back() = std::byte(code);
            require(!decode_tick_input(bad), "unknown mode");
        }
        for (int code : {0, 1, 2, 3, 5, 255}) {
            auto bad = bytes;
            bad.at(22) = std::byte(code);
            require(!decode_tick_input(bad), "unknown or foreign species in tag 78");
        }
        for (int code : {59, 69, 73, 74, 75, 76, 77}) {
            auto bad = bytes;
            bad.pop_back();
            bad.at(20) = std::byte(code);
            require(!decode_tick_input(bad), "a pig cannot use a historical tag");
        }
        for (auto id : {"java-1.21.4", "java-1.21.8"}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
            ReplayLog replay{id, std::string(portal_rules), 41, {step}, std::string(bundle.rules->block_registry)};
            auto wire = encode_replay(replay).value();
            require(decode_replay(wire) == replay, "v15 history");
            wire.at(8 + replay.bundle_id.size() + 2 + portal_rules.size() - 1) = std::byte{'4'};
            replay.rules_id = player_rules;
            require(!decode_replay(wire) && !encode_replay(replay), "old rules cannot admit any pig");
        }
        require(!supports_extensions(step.commands, player_rules), "old rules require rejection before advancement");
        require(supports_extensions(step.commands, portal_rules), "v15 supports this pig profile");
        const auto refuse = [&](auto mutate) {
            auto other = pig;
            mutate(other);
            require(!encode_tick_input(TickInput{1, {{1, other}}}, {}), "invalid initial pig record");
        };
        refuse([](auto& a) { a.controlled_cow = true; });
        refuse([](auto& a) { a.mobile_cow = true; });
        refuse([](auto& a) { a.egg_lay_time = 0; });
        refuse([](auto& a) { a.controlled_livestock = a.mobile_livestock = true; });
        if (mode != 0) {
            refuse([](auto& a) { a.age = -1; });
            refuse([](auto& a) { a.in_love = -1; });
            refuse([](auto& a) { a.age = 600; });
        }
        step.commands[0].dimension = DimensionId::the_end;
        require(!encode_tick_input(step, {}), "all modes require the Overworld");
    }
}


CIRCUIT_TEST("walking spawns cannot inject a saved food target or delay into command history") {
    constexpr PlayerKey who{44, 81};
    for (auto species : {AnimalSpecies::cow, AnimalSpecies::sheep, AnimalSpecies::chicken, AnimalSpecies::pig}) {
        SpawnAnimal a{.species = species, .position = {2.5, 64, 0.5}, .mobile_cow = species == AnimalSpecies::cow,
                      .mobile_livestock = species != AnimalSpecies::cow};
        if (species == AnimalSpecies::chicken) a.egg_lay_time = 6800;
        const TickInput step{1, {{1, PlayerPresence{who, {5.5, 64, .5}}}, {2, a}}};
        const auto ordinary = encode_tick_input(step);
        require(decode_tick_input(ordinary) == step, "player and animal inputs still round trip");
        for (const auto state : {1, 99}) {
            auto forged = ordinary;
            forged.push_back(std::byte(state == 1));
            forged.push_back(std::byte(state == 1 ? 0 : state));
            forged.push_back(std::byte(state == 1 ? 4 : 0));
            require(!decode_tick_input(forged), "pursuit comes from a live hand and body, never a replay suffix");
        }
        for (auto id : {"java-1.21.4", "java-1.21.8"}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
            ReplayLog log{id, std::string(portal_rules), 41, {step}, std::string(bundle.rules->block_registry)};
            const auto wire = encode_replay(log).value();
            require(decode_replay(wire) == log && encode_tick_input(step) == ordinary, "stable v15 inputs");
            log.rules_id = player_rules;
            require(!encode_replay(log), "combining a player with a walking animal cannot bypass the v15 boundary");
        }
    }
}
CIRCUIT_TEST("farm animal variants preserve the old temperate input and select a single 1.21.8 profile") {
    const auto& modern = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    const auto& older = **BundleRegistry::select_for_replay("java-1.21.4", portal_rules);
    for (auto kind : {AnimalSpecies::cow, AnimalSpecies::pig, AnimalSpecies::chicken}) for (int mode : {0, 1, 2}) {
        const bool cow = kind == AnimalSpecies::cow, pig = kind == AnimalSpecies::pig;
        SpawnAnimal body{.species = kind, .position = {4.5, -60, 7.5}, .age = mode ? 0 : -600,
                         .in_love = mode ? 600 : 0, .controlled_cow = cow && mode == 1,
                         .mobile_cow = cow && mode == 2, .controlled_livestock = !cow && mode == 1,
                         .mobile_livestock = !cow && mode == 2};
        if (kind == AnimalSpecies::chicken) body.egg_lay_time = 6901;
        const TickInput old{1, {{1, body}}};
        auto bytes = encode_tick_input(old);
        const auto previous = pig ? 78 : mode == 0 ? 59 : cow ? (mode == 1 ? 69 : 73) : (mode == 1 ? 75 : 77);
        require(bytes.at(20) == static_cast<std::byte>(previous) && decode_tick_input(bytes) == old &&
                supports_extensions(old.commands, portal_rules, older.id), "old stationary, controlled and mobile forms");
        bytes.at(20) = std::byte{96};
        if (!pig) bytes.push_back(static_cast<std::byte>(mode));
        bytes.push_back(std::byte{});
        for (auto value : {AnimalVariant::warm, AnimalVariant::cold}) {
            body.variant = value;
            const TickInput now{1, {{1, body}}};
            bytes.back() = static_cast<std::byte>(value);
            require(encode_tick_input(now) == bytes && decode_tick_input(bytes) == now &&
                    !decode_tick_input(bytes, {}, true, true, true, false), "same common fields, mode then nonzero variant");
            require(supports_extensions(now.commands, portal_rules, modern.id) &&
                    !supports_extensions(now.commands, portal_rules, older.id) &&
                    !supports_extensions(now.commands, player_rules, modern.id) &&
                    !supports_extensions(now.commands, portal_rules), "requires the new release and v15");
            ReplayLog log{std::string(modern.id), std::string(portal_rules), 41, {now},
                          std::string(modern.rules->block_registry)};
            auto full = encode_replay(log).value();
            require(decode_replay(full) == log && check_replay_rules(log, modern).has_value(), "current replay");
            full.at(8 + log.bundle_id.size() - 1) = std::byte{'4'};
            log.bundle_id = older.id;
            log.block_registry_id = older.rules->block_registry;
            require(!decode_replay(full) && !encode_replay(log) && !check_replay_rules(log, older), "no downgrade");
            log.bundle_id = modern.id;
            log.rules_id = player_rules;
            require(!encode_replay(log), "no earlier rule set");
        }
    }
}

CIRCUIT_TEST("farm animal variant inputs reject redundant, foreign and incomplete bytes") {
    SpawnAnimal body{.species = AnimalSpecies::cow, .position = {1.5, -60, 4.5}, .variant = AnimalVariant::warm};
    const auto wire = encode_tick_input(TickInput{1, {{1, body}}});
    require(wire.size() == 58 && wire.at(56) == std::byte{} && wire.back() == std::byte{1}, "stationary warm cow");
    for (std::size_t length = 0; length < wire.size(); ++length)
        require(!decode_tick_input(std::span(wire).first(length)), "no implicit byte on truncation");
    for (unsigned i = 0; i <= 255; ++i) {
        auto edited = wire;
        edited.back() = static_cast<std::byte>(i);
        require(decode_tick_input(edited).has_value() == (i == 1 || i == 2), "variant domain");
        edited = wire;
        edited.at(56) = static_cast<std::byte>(i);
        require(decode_tick_input(edited).has_value() == (i <= 2), "profile domain");
    }
    for (auto kind : {AnimalSpecies::chicken, AnimalSpecies::sheep, AnimalSpecies{}}) {
        auto edited = wire;
        edited.at(22) = static_cast<std::byte>(kind);
        require(!decode_tick_input(edited), "species or timer mismatch");
    }
    const auto refuse = [&](SpawnAnimal bad) {
        require(!encode_tick_input(TickInput{1, {{1, bad}}}, {}), "invalid input before narrowing");
    };
    for (auto i : {3, 255}) {
        auto bad = body;
        bad.variant = static_cast<AnimalVariant>(i);
        refuse(bad);
    }
    body.species = AnimalSpecies::sheep;
    refuse(body);
    body.wool_color = 3;
    refuse(body);
    body.species = AnimalSpecies::pig;
    refuse(body);
}


CIRCUIT_TEST("natural animal summons use a short overworld record with no inferred movement flags") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (auto kind : {AnimalSpecies::cow, AnimalSpecies::pig, AnimalSpecies::chicken}) {
            const SpawnAnimal body{.species = kind, .position = {-4.5, -60, .5}, .natural = true};
            const TickInput now{1, {{1, body}}};
            auto bytes = encode_tick_input(now);
            require(bytes.size() == 47 && bytes[20] == std::byte{98} && bytes[21] == std::byte{} &&
                    bytes[22] == static_cast<std::byte>(kind) && decode_tick_input(bytes) == now &&
                    !decode_tick_input(bytes, {}, true, true, true, false), "one species and three coordinates");
            require(supports_extensions(now.commands, portal_rules, bundle.id) &&
                    !supports_extensions(now.commands, player_rules, bundle.id), "both current catalogue entries");
            ReplayLog log{std::string(bundle.id), std::string(portal_rules), 41, {now},
                          std::string(bundle.rules->block_registry)};
            require(decode_replay(encode_replay(log).value()) == log, "natural spawn intent survives full replay");
            for (auto tag : {59, 69, 73, 75, 77, 78, 90, 96}) {
                auto old = bytes;
                old[20] = static_cast<std::byte>(tag);
                require(!decode_tick_input(old), "an older body cannot omit its explicit timers");
            }
            auto truncated = bytes;
            truncated.pop_back();
            require(!decode_tick_input(truncated), "all three coordinates are required");
            auto corrupt = bytes;
            corrupt[21] = std::byte{1};
            require(!decode_tick_input(corrupt), "the mobile profile needs overworld support");
            corrupt = bytes;
            corrupt[22] = std::byte{3};
            require(!decode_tick_input(corrupt), "sheep need their own color selection");
            for (int i = 0; i < 10; ++i) {
                auto mixed = body;
                switch (i) {
                case 0: mixed.controlled_cow = true; break;
                case 1: mixed.controlled_livestock = true; break;
                case 2: mixed.mobile_cow = true; break;
                case 3: mixed.mobile_livestock = true; break;
                case 4: mixed.age = 1; break;
                case 5: mixed.in_love = 1; break;
                case 6: mixed.egg_lay_time = 6300; break;
                case 7: mixed.variant = AnimalVariant::warm; break;
                case 8: mixed.wool_color = 1; break;
                default: mixed.position.x = std::numeric_limits<double>::infinity(); break;
                }
                log.ticks.front().commands.front().body = mixed;
                require(!valid_player_extension(mixed, DimensionId::overworld) && !encode_replay(log),
                        "the compact form never erases supplied profile fields");
            }
        }
    }
}
} // namespace
