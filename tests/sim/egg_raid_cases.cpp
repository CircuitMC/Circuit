// SPDX-License-Identifier: AGPL-3.0-only
// Zombies and their kin trample turtle eggs as on the official servers
// (tests/fixtures/behavior/egg_hunt-*.txt).
#include "../support/placement_scenes.hpp"
#include "species_scene.hpp"
#include <fstream>
#include <map>
#include <sstream>

namespace circuit::test::species {
namespace {
struct Nests {
    std::string name, kind;
    std::vector<std::pair<BlockPos, std::string>> blocks;
    std::vector<BlockPos> nests;
    int gone{-1}, turn{}; // none goes until the turn
};

std::vector<Nests> recorded(std::string_view version) {
    std::ifstream file(std::format("{}/tests/fixtures/behavior/egg_hunt-{}.txt", CIRCUIT_SOURCE_DIR, version.substr(5)));
    require(file.good(), "the recorded nests");
    std::vector<Nests> out;
    for (std::string line; std::getline(file, line);) {
        if (line.starts_with('#')) continue;
        const auto fields = scenes::split(line, '|');
        auto& place = out.emplace_back(fields[0], fields[1]);
        for (const auto& box : scenes::split(fields[2], ';')) {
            if (box.empty()) continue;
            std::array<int, 6> at{};
            std::istringstream in(box);
            for (auto& v : at) in >> v, in.ignore();
            std::string block;
            in >> block;
            for (int y = at[1]; y <= at[4]; ++y)
                for (int z = at[2]; z <= at[5]; ++z)
                    for (int x = at[0]; x <= at[3]; ++x) place.blocks.push_back({{x, y, z}, block});
        }
        for (const auto& nest : scenes::split(fields[3], ' ')) {
            auto& p = place.nests.emplace_back();
            std::istringstream in(nest);
            in >> p.x, in.ignore(), in >> p.y, in.ignore(), in >> p.z;
        }
        const auto end = scenes::split(fields[4], ':');
        if (end[0] != "none") place.gone = std::stoi(end[0]);
        place.turn = std::stoi(end[1]);
    }
    return out;
}

// The nest that goes first and the turn in which it is gone. With `both` the
// oracle takes every turn as well, which takes most of the time.
std::pair<int, int> raid(std::string_view game, const Nests& place, bool griefing = true, bool saved = false, bool both = true) {
    rt::EngineOptions flat;
    flat.overworld_floor_y = 63;
    Scene scene(game, 2, flat);
    constexpr BlockPos home{40, 64, 8};
    const auto at = [&](BlockPos p) { return BlockPos{home.x + p.x, home.y + p.y, home.z + p.z}; };
    const auto& release = scene.bundle.schema.content_release;
    std::vector<CommandBody> build{SetGameRule{"mobGriefing", griefing}};
    // A pit has a floor and walls.
    BlockPos low{}, high{};
    for (const auto& [p, block] : place.blocks) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), 0, std::max(high.z, p.z)};
    }
    if (low.y < 0)
        for (int y = low.y - 1; y < 0; ++y)
            for (int z = low.z - 1; z <= high.z + 1; ++z)
                for (int x = low.x - 1; x <= high.x + 1; ++x) build.push_back(circuit::test::place(at({x, y, z}), blocks::stone()));
    for (const auto& [p, block] : place.blocks) build.push_back(circuit::test::place(at(p), scenes::state_of(release, block)));
    for (const auto p : place.nests) build.push_back(circuit::test::place(at(p), scenes::state_of(release, "turtle_egg[eggs=4]")));
    auto state = scene.step(std::move(build));
    const bool baby = place.kind.starts_with("baby ");
    static const std::map<std::string, EntityKind, std::less<>> kinds{
        {"zombie", EntityKind::zombie}, {"husk", EntityKind::husk}, {"drowned", EntityKind::drowned}, {"zombie_villager", EntityKind::zombie_villager},
        {"zombified_piglin", EntityKind::zombified_piglin}, {"skeleton", EntityKind::skeleton}};
    auto& e = put(state, kinds.at(place.kind.substr(baby ? 5 : 0)), {home.x + .5, 64., home.z + .5});
    e.undead().no_gravity = false;
    if (e.zombie_family()) e.zombie().baby = baby;
    scene.open(state);
    for (int t = 1; t <= place.turn + 4; ++t) {
        WorldDump now;
        if (both) now = scene.step();
        else scene.strict->advance(scene.admit({}));
        for (std::size_t i = 0; i < place.nests.size(); ++i)
            if (scene.strict->block(level, at(place.nests[i])).value().is_air()) return {int(i), t};
        if (saved && t % 25 == 0) scene.save(now);
    }
    return {-1, place.turn};
}

CIRCUIT_TEST("zombies and their kin go to turtle eggs and trample them as recorded") {
    std::string wrong;
    int count{}, bad{};
    for (const auto game : games)
        for (const auto& place : recorded(game)) {
            ++count;
            const auto [nest, turn] = raid(game, place, true, false, count % 8 == 1);
            const bool same = nest == place.gone && turn == place.turn;
            // Open: of two equally long ways around a wall the official zombie
            // takes the other one. On 1.21.4 it is one turn longer for that.
            if (place.name == "covered 8" && std::string_view(game) == "java-1.21.4") {
                require(!same && nest == place.gone && turn == place.turn - 1, "covered 8 changed: take its mark away if it is right now");
                continue;
            }
            if (same) continue;
            ++bad;
            wrong += std::format("\n{} {}: nest {} in turn {} instead of {} in {}", game, place.name, nest, turn, place.gone, place.turn);
        }
    require(!bad, std::format("{} of {}{}", bad, count, wrong));
}

CIRCUIT_TEST("a visit to turtle eggs goes on after a save, and needs mobGriefing") {
    for (const auto game : games) {
        const auto places = recorded(game);
        const auto& place = *std::ranges::find(places, "two nests 0", &Nests::name);
        const auto [nest, turn] = raid(game, place, true, true);
        require(nest == place.gone && turn == place.turn,
                std::format("{}: with a restart every 25 turns nest {} in turn {} instead of {} in {}", game, nest, turn, place.gone, place.turn));
        require(raid(game, place, false).first == -1, "no zombie goes to eggs without the rule");
    }
}
} // namespace
} // namespace circuit::test::species
