// SPDX-License-Identifier: AGPL-3.0-only
// What a player's click with a block item puts into the world, against both
// official servers, on the engine under test and on the oracle
// (tests/fixtures/placement/scenes-*.txt).
#include "../oracle/fixture_executor.hpp"
#include "../support/engine_run.hpp"
#include "../support/newest_rules.hpp"
#include "../support/placement_scenes.hpp"

namespace {
using namespace circuit::test;

// A state as the fixture writes it: without the namespace, properties in order.
std::string notation_of(BlockState s) {
    auto text = block_notation(s);
    if (text.starts_with("minecraft:")) text.erase(0, 10);
    const auto open = text.find('[');
    if (open == std::string::npos) return text;
    auto props = scenes::split(text.substr(open + 1, text.size() - open - 2), ',');
    std::ranges::sort(props);
    // The ages of vines and kelp are drawn.
    const auto name = text.substr(0, open);
    if (name == "kelp" || name == "cave_vines") std::erase_if(props, [](const std::string& p) { return p.starts_with("age="); });
    std::string out = name + "[";
    for (std::size_t i = 0; i < props.size(); ++i) out += (i ? "," : "") + props[i];
    return out + "]";
}

void compare(const char* release, std::size_t expected) {
    const auto official = scenes::read(release);
    const auto& bundle = **BundleRegistry::select_for_simulation(std::string("java-") + release);
    constexpr auto surface = DimensionId::overworld;
    std::size_t compared = 0;
    std::string failures;
    for (const bool reference : {false, true}) {
        auto engine = newest_rules(reference ? circuit::oracle::oracle_engine_factory() : engine_under_test())(bundle, 7, {}, nullptr);
        Admissions admit;
        const PlayerKey alice{1, 2};
        engine->advance(admit({ticket(1, {0, 0}, 3), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}}));
        engine->advance(admit({PlayerPresence{alice, {8.5, 100, 11.5}}, PlayerMode{alice, 0}}));
        const auto cells = [&](BlockPos target) {
            std::array<BlockState, 7 * 8 * 6> out;
            std::size_t i = 0;
            for (int dx = -3; dx <= 3; ++dx)
                for (int dy = -3; dy <= 4; ++dy)
                    for (int dz = -3; dz <= 2; ++dz) out[i++] = engine->block(surface, scenes::offset(target, {dx, dy, dz})).value();
            return out;
        };
        bool creative_now = false;
        std::int32_t place_number = 0;
        for (const auto& [name, item] : official.items) {
            const auto id = items::by_name("minecraft:" + name);
            require(id.has_value(), name);
            for (const auto& [key, wanted] : item.outcomes) {
                if (!wanted) continue;
                const auto& scene = official.scenes.at(key.first);
                // Twenty-five places in turn, so that a block tick of an earlier
                // scene (a coral that dies) is over when its place comes again.
                const auto turn = place_number++ % 25;
                const BlockPos target{(turn % 5 - 2) * 16 + 8, 100, (turn / 5 - 2) * 16 + 8};
                std::vector<CommandBody> setup;
                if (turn == 0)
                    for (const auto& e : engine->dump().overworld().entities) setup.push_back(RemoveEntity{e.id});
                if (key.second != creative_now) setup.push_back(PlayerMode{alice, static_cast<std::uint8_t>(key.second)});
                creative_now = key.second;
                for (int dy = 4; dy >= -3; --dy)
                    for (int dx = -3; dx <= 3; ++dx)
                        for (int dz = -3; dz <= 2; ++dz) setup.push_back(place(scenes::offset(target, {dx, dy, dz}), blocks::air()));
                engine->advance(admit(std::move(setup)));
                auto build = scenes::build(scene, item, release, target);
                append(build, scenes::stand(scene, alice, target));
                build.push_back(SetPlayerSlot{alice, 36, {*id, 5, 0}});
                engine->advance(admit(std::move(build)));
                // The recording's commands took ticks too: what cannot stand in
                // the scene is gone, farmland under a block is dirt.
                for (int i = 0; i < 3; ++i) engine->advance({});
                const auto before = cells(target);
                engine->advance(admit(scenes::click(scene, alice, target, key.second)));
                // What the click itself did, as the official server answered
                // it, without the block ticks that follow it.
                std::map<BlockPos, BlockState> after;
                for (const auto& r : engine->trace())
                    if (r.kind == TraceKind::block_changed && r.key.phase == Phase::commands) after[r.pos] = BlockState::decode(static_cast<std::uint32_t>(r.b)).value();
                std::vector<std::pair<BlockPos, std::string>> changed;
                std::size_t i = 0;
                for (int dx = -3; dx <= 3; ++dx)
                    for (int dy = -3; dy <= 4; ++dy)
                        for (int dz = -3; dz <= 2; ++dz, ++i) {
                            const auto found = after.find(scenes::offset(target, {dx, dy, dz}));
                            const auto now = found == after.end() ? before[i] : found->second;
                            if (scene.name == "in bubbles" && BlockPos{dx, dy, dz} == BlockPos{0, 1, 0}) continue; // the column above
                            if (now != before[i] && !(now.is(BlockType::water) && now != blocks::water_source()) &&
                                !notation_of(now).starts_with("bubble_column"))
                                changed.push_back({{dx, dy, dz}, notation_of(now)});
                        }
                // Which walls stand on a pale moss carpet is drawn: they
                // must be the tall ones of the carpet below.
                std::string got;
                for (const auto& [at, state] : changed) {
                    auto text = state;
                    if (text.starts_with("pale_moss_carpet[bottom=true")) {
                        const auto above = std::ranges::find(changed, scenes::offset(at, {0, 1, 0}), &std::pair<BlockPos, std::string>::first);
                        auto wall = above == changed.end() || !above->second.starts_with("pale_moss_carpet") ? std::string() : above->second;
                        for (auto i = text.find("tall"); i != std::string::npos; i = text.find("tall", i)) text.replace(i, 4, "low");
                        auto tall = state;
                        for (auto i = tall.find("low"); i != std::string::npos; i = tall.find("low", i)) tall.replace(i, 3, "none");
                        for (auto i = tall.find("tall"); i != std::string::npos; i = tall.find("tall", i)) tall.replace(i, 4, "low");
                        tall.replace(tall.find("bottom=true"), 11, "bottom=false");
                        if (wall.empty() ? tall.contains("low") : wall != tall) text += "!";
                    } else if (text.starts_with("pale_moss_carpet[bottom=false")) {
                        continue;
                    }
                    got += std::format("{}{} {} {}={}", got.empty() ? "" : ";", at.x, at.y, at.z, text);
                }
                const scenes::Outcome own{int{engine->player(alice).value().slots[36].count}, got};
                ++compared;
                if (own != *wanted)
                    failures += std::format("\n{}{}: {}{}: official {} {}, observed {} {}", reference ? "oracle: " : "", name, scene.name,
                                            key.second ? ", creative" : "", wanted->left, wanted->cells, own.left, own.cells);
            }
        }
    }
    if (!failures.empty()) std::cout << failures << '\n';
    require(failures.empty(), std::format("{} of {} placements differ", std::ranges::count(failures, '\n'), compared));
    std::cout << std::format("java-{}: {} clicks with {} items agree\n", release, compared / 2, official.items.size());
    require(compared == 2 * expected, std::format("{} clicks", compared / 2));
}

CIRCUIT_TEST("a click with a block item does what the official server does (1.21.8)") { compare("1.21.8", 7000); }
CIRCUIT_TEST("a click with a block item does what the official server does (1.21.4)") { compare("1.21.4", 6621); }
} // namespace
