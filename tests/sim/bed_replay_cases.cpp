// SPDX-License-Identifier: AGPL-3.0-only
// Who may go to bed, as both official servers answered (probe
// travel/neighbors): monsters near the pillow, the player's distance, blocks
// above the bed and the hour.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <circuit/runtime/strict.hpp>
#include <cmath>
#include <format>
#include <fstream>
#include <sstream>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
using circuit::auth::Json;
constexpr PlayerKey sleeper{1, 5};
constexpr BlockPos foot{7, -60, 8}, head{8, -60, 8};

struct Bedroom {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Bedroom(const std::string& version) : bundle(**BundleRegistry::select_for_replay("java-" + version, portal_rules)) {
        WorldDump start;
        start.entity_namespace = circuit::entity::Uuid{179, 77};
        start.next_entity_id = 1;
        open(start);
        step({ticket(1, {0, 0}, 3), SetGameRule{"doDaylightCycle", 0}, SetGameRule{"doWeatherCycle", 0},
              SetGameRule{"doMobSpawning", 0}, SetDayTime{18000}});
        std::vector<CommandBody> room;
        for (int x = -2; x <= 30; ++x)
            for (int z = -2; z <= 30; ++z) room.push_back(place({x, -61, z}, blocks::stone()));
        step(std::move(room));
        step({place(foot, half("foot")), place(head, half("head"))});
    }
    static BlockState half(const char* part) { return registry_block("red_bed", {{"facing", "east"}, {"part", part}}); }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
    }
    void step(std::vector<CommandBody> bodies = {}) {
        const auto input = admit(std::move(bodies));
        strict->advance(input);
        oracle->advance(input);
        require(strict->trace() == oracle->trace() && digest(strict->dump()) == digest(oracle->dump()), "both engines agree");
    }
    void guest(const std::string& kind, Vec3 at) {
        auto state = strict->dump();
        const auto named = circuit::gameplay::spawner_kind(kind);
        require(named.has_value(), kind);
        auto& e = state.overworld().entities.emplace_back(*named);
        e.position = at;
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {21, e.id.value};
        open(state);
    }
    // One click on the bed from `at`, as the probe writes the answer. All in
    // one turn, before the creatures could move.
    std::string click(Vec3 at, std::uint8_t mode = 0) {
        step({PlayerPresence{sleeper, at}, PlayerMode{sleeper, mode}, PlayerMove{sleeper, at, 0, 30, true},
              PlayerUse{sleeper, 36, foot, Direction::north, Direction::south, Direction::south, false, true, 3, 3}});
        const auto state = strict->dump();
        const auto& a = state.players.front().avatar.value();
        return std::format("{}{}", a.sleeping_at ? "asleep" : "awake", a.respawn && a.respawn->pos == head ? " bound" : "");
    }
};

std::string answer(const Json& row) {
    const auto& bound = row["bound"]["pos"].items();
    return std::format("{}{}", row["asleep"].as_bool() ? "asleep" : "awake", bound.at(0).as_number() == head.x ? " bound" : "");
}

CIRCUIT_TEST("beds refuse and accept the same players as both official servers") {
    constexpr Vec3 before{7.5, -60, 6.5}, near{11.5, -60, 8.5};
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        std::ifstream file(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/travel/neighbors-" + version + ".jsonl");
        require(bool(file), version);
        int compared = 0;
        std::string wrong, line;
        for (std::getline(file, line); std::getline(file, line);) {
            const auto row = Json::parse(line).value();
            const auto name = row["case"].as_string();
            const auto& value = row["value"];
            std::istringstream words(name);
            std::string word, axis;
            words >> word;
            std::string result, expected;
            Vec3 at = before;
            if (word == "kind" || word == "edge" || word == "small") {
                std::string kind = word == "small" ? "silverfish" : "zombie";
                Vec3 guest = near;
                if (word == "kind") words >> kind;
                else {
                    if (word == "small") words >> word;
                    double d{};
                    words >> axis >> d;
                    guest = {8.5, -60, 8.5};
                    (axis == "x" ? guest.x : axis == "y" ? guest.y : guest.z) += d;
                }
                if (version == "1.21.4" && kind == "happy_ghast") continue;
                Bedroom world(version);
                world.guest(kind, guest);
                result = world.click(at);
                expected = answer(value);
            } else if (word == "standing") {
                Bedroom world(version);
                words >> word >> at.x >> at.y >> at.z;
                for (int y = -60; y < at.y; ++y) world.step({place(block_of({at.x, double(y), at.z}), blocks::stone())});
                result = world.click(at);
                expected = answer(value.items().front());
            } else if (name.ends_with(" over foot") || name.ends_with(" over head")) {
                Bedroom world(version);
                if (word.contains("bed") || word.contains('[')) continue; // needs its other half, or a named state
                world.step({place((name.ends_with("foot") ? foot : head).relative(Direction::up), registry_block(word))});
                result = world.click(at);
                expected = answer(value);
            } else if (word == "clear") {
                int hour{};
                words >> word >> hour;
                Bedroom world(version);
                world.step({SetDayTime{hour}});
                result = world.click(at);
                expected = answer(value);
            } else {
                continue;
            }
            ++compared;
            if (result != expected) wrong += std::format("\n  {} {}: {}, recorded {}", version, name, result, expected);
        }
        require(wrong.empty(), wrong);
        require(compared > 180, std::format("{} cases", compared));
    }
}

CIRCUIT_TEST("a zombified piglin keeps only the player awake at whom it is angry, and nothing a creative player") {
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        Bedroom world(version);
        world.guest("zombified_piglin", {11.5, -60, 8.5});
        auto state = world.strict->dump();
        auto& angry = state.overworld().entities.back().piglin();
        angry.angry_at = PlayerKey{3, 3};
        angry.anger_time = 600;
        world.open(state);
        require(world.click({7.5, -60, 6.5}) == "asleep bound", "somebody else");
        angry.angry_at = sleeper;
        world.open(state);
        require(world.click({7.5, -60, 6.5}) == "awake bound", "the player");
        world.open(state);
        require(world.click({7.5, -60, 6.5}, 1) == "asleep bound", "a creative player");
    }
}
} // namespace
