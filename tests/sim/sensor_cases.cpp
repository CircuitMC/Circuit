// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/vibration.hpp>
#include <fstream>

namespace {
using namespace circuit::test;
using vibration::Stage;
constexpr BlockPos listener{7, 64, 7};
constexpr BlockPos lever{3, 64, 7};

struct Acoustic : dispenser::Rack {
    Acoustic(const char* game, DimensionId level, bool tuned = false, bool wet = false) : Rack(game, level) {
        auto state = block(tuned ? "calibrated_sculk_sensor" : "sculk_sensor");
        if (wet) {
            auto props = registry::properties(state.registry_state());
            for (auto& [key, val] : props) if (key == "waterlogged") val = "true";
            state = BlockState::registered(registry::state_of(*registry::block_of(state.registry_state()), props).value());
        }
        step({place(lever.relative(Direction::down), blocks::stone()), place(lever, blocks::lever()),
              place(listener, state)});
    }
    BlockState block(std::string_view name) const {
        const auto type = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(registry::block(type).default_state);
    }
    vibration::Sensor data(BlockPos p = listener) const {
        const auto be = strict->block_entity(level, p);
        require(be && *be && (*be)->sensor, "listener present");
        return *(*be)->sensor;
    }
    vibration::State read(BlockPos p = listener) const { return vibration::read(strict->block(level, p).value()); }
    auto records(TraceKind kind) const { return of_kind(strict->events(), kind); }
};

CIRCUIT_TEST("sensor selectors persist through travel, activation and cooldown without duplicating a pulse") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto level : level_order) for (bool tuned : {true, false}) {
        Acoustic rig(game, level, tuned);
        const auto saved = rig.step({use_lever(lever)});
        const auto routes = rig.records(TraceKind::vibration_travel);
        const auto record = rig.data();
        require(routes.size() == 1 && routes[0].b == 4 && routes[0].c == 10 &&
                record.pending && record.pending->delay == 3 && !record.last, "lever four blocks away");
        rig.open(saved);
        rig.step({use_lever(lever)});
        rig.step();
        require(rig.read().stage == Stage::inactive && rig.data().pending && rig.data().pending->delay == 1, "a second signal cannot replace travel");
        rig.step();
        require(rig.read().stage == Stage::active && rig.read().power == (tuned ? 12 : 8) &&
                !rig.data().pending && rig.data().last == 10 &&
                rig.records(TraceKind::vibration_travel).empty() &&
                rig.records(TraceKind::sensor_click).size() == 1, "one rising edge");
        rig.open(rig.strict->dump());
        for (int n = 1; n < (tuned ? 10 : 30); ++n) rig.step();
        require(rig.read().stage == Stage::active, "pulse width");
        rig.step();
        require(rig.read().stage == Stage::cooldown && rig.read().power == 0, "cooldown starts");
        for (int n = 1; n < 10; ++n) rig.step();
        require(rig.read().stage == Stage::cooldown, "cooldown width");
        rig.step();
        require(rig.read().stage == Stage::inactive && rig.data().last == 10 &&
                rig.records(TraceKind::sensor_click).size() == 1, "retained frequency and end click");
    }
}

CIRCUIT_TEST("wool blocks the path, the closest source wins and amethyst relays across a column edge") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Acoustic rig(game, DimensionId::overworld);
        constexpr BlockPos screen{5, 64, 7}, near{4, 64, 7}, far{16, 64, 7};
        rig.step({place(screen, rig.block("white_wool")), use_lever(lever)});
        require(!rig.data().pending && rig.records(TraceKind::vibration_travel).empty(), "wool barrier");
        rig.step({place(screen, blocks::air()), place(near.relative(Direction::down), blocks::stone()),
                  place(near, blocks::lever()), place({8, 64, 7}, rig.block("amethyst_block")),
                  place(far, rig.block("sculk_sensor")), use_lever(lever), use_lever(near)});
        auto first = rig.data().pending;
        require(first && first->delay == 2 && first->signal.event == vibration::Event::block_activate, "nearest offer");
        rig.step();
        rig.step();
        require(rig.read().power == 10 && rig.records(TraceKind::vibration_resonance).size() == 1, "resonance");
        const auto other = rig.data(far);
        require(other.pending && !other.pending->delay &&
                other.pending->signal.event == vibration::Event::resonate_10, "secondary offer waits for the next tick");
        rig.open(rig.strict->dump());
        for (int n = 0; n < 8; ++n) rig.step();
        require(rig.read(far).power == 1 && rig.data(far).last == 10, "edge at radius eight");
    }
}

CIRCUIT_TEST("water muffles clicks and a powered rear input filters a calibrated sensor") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Acoustic rig(game, DimensionId::overworld, true, true);
        const auto side = listener.relative(rig.read().input);
        rig.step({place(side, blocks::redstone_block()), use_lever(lever)});
        require(!rig.data().pending && rig.records(TraceKind::vibration_travel).empty(), "mismatched frequency");
        rig.step({place(side, blocks::air()), use_lever(lever)});
        for (int n = 0; n < 3; ++n) rig.step();
        require(rig.read().wet && rig.read().power == 12 && rig.data().last == 9 &&
                rig.records(TraceKind::sensor_click).empty(), "wet activation without a sound");
    }
}

// What an item in a hand does to a block, as a sensor beside it heard it on
// the official server (tests/fixtures/probes/survival/vibrations-*.jsonl).
CIRCUIT_TEST("a sensor hears what an item does to a block as on the official servers") {
    constexpr PlayerKey hand{5, 9};
    constexpr BlockPos target{7, 64, 9}, ear{8, 64, 7};
    constexpr std::array<std::pair<std::string_view, std::string_view>, 13> uses{{
        {"stone", "stone"}, {"flint_and_steel", "stone"}, {"bone_meal", "grass_block"}, {"iron_hoe", "dirt"},
        {"iron_shovel", "grass_block"}, {"iron_axe", "oak_log"}, {"honeycomb", "copper_block"}, {"iron_axe", "waxed_copper_block"},
        {"shears", "pumpkin"}, {"glowstone", "respawn_anchor"}, {"flint_and_steel", "candle"},
        {"flint_and_steel", "campfire[lit=false]"}, {"iron_shovel", "campfire"}}};
    std::string failures;
    for (const auto* release : {"1.21.4", "1.21.8"}) {
        std::map<std::string, int> heard;
        std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/probes/survival/vibrations-" + release + ".jsonl");
        for (std::string line; std::getline(file, line);) {
            constexpr std::string_view head = "{\"case\": \"", middle = "\", \"value\": ";
            const auto end = line.find(middle);
            if (!line.starts_with(head) || end == std::string::npos) continue;
            heard[line.substr(head.size(), end - head.size())] = std::atoi(line.c_str() + end + middle.size());
        }
        require(heard.size() == 143, "every recorded case is read");
        for (const auto& [item, name] : uses) {
            Acoustic rig((std::string("java-") + release).c_str(), DimensionId::overworld);
            auto state = name == "stone" ? blocks::stone() : rig.block(name.substr(0, name.find('[')));
            if (name.ends_with("[lit=false]")) {
                auto props = registry::properties(state.registry_state());
                for (auto& [key, val] : props) if (key == "lit") val = "false";
                state = BlockState::registered(registry::state_of(*registry::block_of(state.registry_state()), props).value());
            }
            std::vector<CommandBody> yard{place(lever, blocks::air()), place(listener, blocks::air()), PlayerPresence{hand, {8.5, 64, 10.5}},
                                          PlayerMode{hand, 0}, place(target, state)};
            for (int x = 5; x <= 10; ++x) for (int z = 6; z <= 11; ++z) yard.push_back(place({x, 63, z}, blocks::stone()));
            yard.push_back(SetPlayerSlot{hand, hotbar_first, {items::by_name(std::string("minecraft:").append(item)).value(), 1}});
            rig.step(std::move(yard));
            rig.step({place(ear, rig.block("sculk_sensor"))});
            require(rig.strict->block(rig.level, target).value() == state, std::string(name) + " stands");
            rig.step();
            PlayerUse use{hand, hotbar_first, target, Direction::up, Direction::north, Direction::north, false, true, 3, 3};
            use.cursor_y = 1;
            rig.step({use});
            for (int n = 0; n < 8; ++n) rig.step();
            const auto want = heard.at(std::string(item) + " on " + std::string(name));
            const auto got = static_cast<int>(rig.data(ear).last);
            if (got != want)
                failures += std::format("\n{}: {} on {}: heard {}, recorded {}; it is {}, above it {}", release, item, name, got, want,
                                        block_notation(rig.strict->block(rig.level, target).value()),
                                        block_notation(rig.strict->block(rig.level, target.relative(Direction::up)).value()));
        }
    }
    require(failures.empty(), failures);
}
} // namespace
