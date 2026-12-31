// SPDX-License-Identifier: AGPL-3.0-only
// Official recordings of growth and support whose drops come from loot
// tables, under the newest rules with the operator's official jars. Without
// a jar nothing is compared (official_jar).
#include "../oracle/fixture_executor.hpp"
#include "../support/engine_run.hpp"
#include "../support/newest_rules.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/world_generator.hpp"
#include <circuit/evidence/content.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <array>
#include <map>
#include <memory>
#include <sstream>
#include <tuple>
#include <utility>

namespace {
using namespace circuit;
using namespace circuit::test;
namespace fs = std::filesystem;

// Requires that a world passes the checkpoint reader and comes back the same,
// after every fifth tick.
std::function<void(const runtime::Engine&)> saved(std::string bundle_id) {
    return [bundle_id, n = std::make_shared<int>(0)](const runtime::Engine& engine) {
        if (++*n % 5 != 0) return;
        const storage::Checkpoint image{bundle_id, std::string(contracts::portal_rules), 0, engine.dump(), {}};
        const auto back = storage::decode_checkpoint(storage::encode_checkpoint(image));
        require(back.has_value(), back ? "" : "the checkpoint reader refuses the world: " + back.error());
        require(*back == image, "a world comes back from its checkpoint as it was");
    };
}

struct Official {
    std::unique_ptr<server::ServerData> loaded;
    gameplay::WorldGenerator::Handle generator;
    evidence::DataSource packs;
};
// The data of an official jar; nothing without the jar.
std::optional<Official> official(const char* bundle_id, const char* variable) {
    const char* jar = official_jar(variable);
    if (!jar || !*jar) return {};
    auto loaded = server::load_server_data(**contracts::BundleRegistry::find(bundle_id), {jar, {}});
    require(loaded.has_value(), loaded ? "" : loaded.error());
    Official out{std::make_unique<server::ServerData>(std::move(*loaded)), {}, {}};
    out.generator = server::world_generator(**contracts::BundleRegistry::select_for_replay(bundle_id, contracts::portal_rules),
                                            *out.loaded->packs, {}, 0);
    out.packs = [game = out.loaded->game](const contracts::VersionBundle&) { return game; };
    return out;
}

void compare(const char* release, const char* bundle_id, const char* variable) {
    const char* jar = official_jar(variable);
    if (!jar || !*jar) return;
    const auto& bundle = **contracts::BundleRegistry::find(bundle_id);
    const auto loaded = server::load_server_data(bundle, {jar, {}});
    require(loaded.has_value(), loaded ? "" : loaded.error());
    const evidence::DataSource packs = [game = loaded->game](const contracts::VersionBundle&) { return game; };
    std::size_t compared = 0;
    std::string failures;
    for (const auto& entry : sorted_entries({fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/growth" / release})) {
        const auto trace = read_fixture(entry.path());
        if (!rolls_loot(trace)) continue;
        for (const bool reference : {false, true}) {
            const auto r = evidence::evaluate_fixture(
                trace, reference ? newest_executor(oracle::oracle_engine_factory(), packs)
                                 : newest_executor(engine_under_test(), packs, {.after = saved(bundle_id)}));
            if (r.outcome != evidence::FixtureReport::Outcome::passed)
                failures += std::format("\n{} on {}: {}", entry.path().filename().string(), reference ? "the oracle" : "the engine", r.detail);
        }
        ++compared;
    }
    require(failures.empty(), failures);
    require(compared > 0, std::format("no traces for {}", release));
}

CIRCUIT_TEST("blocks lose their support as in the official recordings, with their drops (1.21.8)") {
    compare("1.21.8", "java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8");
}
CIRCUIT_TEST("blocks lose their support as in the official recordings, with their drops (1.21.4)") {
    compare("1.21.4", "java-1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4");
}

// What a recording leaves: every cell it changes as it stands after the last
// tick, in place of the single changes. The official servers write a tree's
// leaves with a passing distance and settle them in block ticks; Circuit
// writes the final one at once.
evidence::Fixture settled(evidence::Fixture f) {
    std::map<std::tuple<int, int, int>, evidence::Observed> last;
    for (const auto& c : f.recorded_changes) last[{c.pos.x, c.pos.y, c.pos.z}].value = c.after;
    f.recorded_changes.clear();
    f.changes = evidence::ChangeMode::none;
    for (const auto& [cell, state] : last)
        f.block_probes.push_back({f.ticks, {std::get<0>(cell), std::get<1>(cell), std::get<2>(cell)}, state, 0});
    return f;
}

// A cell outside the recorded writes has to return to its initial state.
// Use the first write after setup, even when the cell was not air.
struct ExtraCells {
    std::map<contracts::BlockPos, std::uint32_t> initial;

    void observe(const evidence::Fixture& f, const std::vector<contracts::TraceRecord>& records) {
        for (const auto& r : records) {
            if (r.kind != contracts::TraceKind::block_changed || !f.contains(r.pos)) continue;
            initial.try_emplace(r.pos, static_cast<std::uint32_t>(r.a));
        }
    }

    std::vector<contracts::BlockPos> different(const evidence::Fixture& f, const auto& read) {
        for (const auto& p : f.block_probes)
            if (p.tick == f.ticks) initial.erase(p.pos);
        std::vector<contracts::BlockPos> extra;
        for (const auto& [pos, state] : initial)
            if (read(pos) != state) extra.push_back(pos);
        return extra;
    }
};

CIRCUIT_TEST("settled features reject an extra cell but permit a temporary write") {
    evidence::Fixture trace;
    trace.area_max = {5, 5, 5};
    trace.ticks = 2;
    trace.recorded_changes.push_back({1, "commands", {1, 1, 1}, "minecraft:air", "minecraft:stone"});
    trace = settled(std::move(trace));
    const contracts::BlockPos extra{2, 1, 1};
    ExtraCells cells;
    const contracts::TraceRecord change{{}, contracts::TraceKind::block_changed, extra, 7, 9};
    cells.observe(trace, {change});
    require(cells.different(trace, [](auto) { return 9u; }) == std::vector{extra}, "a permanent extra block");
    require(cells.different(trace, [](auto) { return 7u; }).empty(), "the original state was restored");
}

// Open on both releases. The official acacia leaves these cells as air.
// Keep the gap to exactly these leaves and distances. A fix must close it.
bool open_acacia(const ExtraCells& cells, const std::vector<contracts::BlockPos>& extra, const runtime::Engine& engine) {
    static const std::map<contracts::BlockPos, int> open{
        {{16, 4, 14}, 3}, {{16, 4, 15}, 2}, {{16, 4, 16}, 1}, {{16, 4, 17}, 2}, {{16, 4, 18}, 3},
        {{17, 4, 13}, 5}, {{17, 4, 14}, 4}, {{17, 4, 18}, 4}, {{17, 4, 19}, 5},
        {{18, 4, 13}, 4}, {{18, 4, 19}, 4},
        {{19, 4, 13}, 3}, {{19, 4, 19}, 3}, {{19, 5, 14}, 3}, {{19, 5, 18}, 3},
        {{20, 4, 13}, 4}, {{20, 4, 19}, 4},
        {{21, 4, 13}, 5}, {{21, 4, 14}, 4}, {{21, 4, 18}, 4}, {{21, 4, 19}, 5}, {{21, 5, 16}, 3},
        {{22, 4, 14}, 5}, {{22, 4, 15}, 4}, {{22, 4, 16}, 3}, {{22, 4, 17}, 4}, {{22, 4, 18}, 5},
    };
    if (extra.size() != open.size()) return false;
    for (const auto pos : extra) {
        if (!open.contains(pos) || cells.initial.at(pos) != gameplay::blocks::air().raw()) return false;
        const auto leaf = std::format("minecraft:acacia_leaves[distance={},persistent=false,waterlogged=false]", open.at(pos));
        if (gameplay::block_notation(engine.block({}, pos).value()) != leaf) return false;
    }
    return true;
}

void compare_features(const char* release, const char* bundle_id, const char* variable) {
    const auto data = official(bundle_id, variable);
    if (!data) return;
    // As many biomes in both releases list a feature of the type `flower`.
    require(data->loaded->game->flowers.size() == 43, std::format("{} biomes with flowers", data->loaded->game->flowers.size()));
    std::size_t compared = 0;
    std::string failures;
    for (const auto& entry : sorted_entries({fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/growth_features" / release})) {
        auto trace = settled(read_fixture(entry.path()));
        const auto biome = take_biome(trace);
        require(!trace.rng.empty() && !trace.block_probes.empty(), "a recording that draws and changes blocks");
        for (const bool reference : {false, true}) {
            ExtraCells cells;
            bool checked = false;
            const auto save = saved(bundle_id);
            const auto after = [&](const runtime::Engine& engine) {
                if (!reference) save(engine);
                // Engine ticks one and two load the area and apply fixture tick zero.
                if (engine.time() <= 2) return;
                cells.observe(trace, engine.trace());
                if (engine.time() != trace.ticks + 2) return;
                checked = true;
                const auto extra = cells.different(trace, [&](auto pos) { return engine.block({}, pos).value().raw(); });
                if (entry.path().filename() == "tree_acacia.ctrace") {
                    if (open_acacia(cells, extra, engine)) return;
                    if (extra.empty()) failures += "\ntree_acacia.ctrace: not open any more";
                }
                for (const auto pos : extra)
                    failures += std::format("\n{} on {}: additional change at {} {} {} from {} to {}", entry.path().filename().string(),
                                            reference ? "the oracle" : "the engine", pos.x, pos.y, pos.z,
                                            gameplay::block_notation(gameplay::BlockState::decode(cells.initial.at(pos)).value()),
                                            gameplay::block_notation(engine.block({}, pos).value()));
            };
            const auto factory = reference ? oracle::oracle_engine_factory() : engine_under_test();
            const auto r = evidence::evaluate_fixture(trace, newest_executor(factory, data->packs, {biome, data->generator, after}));
            if (r.outcome != evidence::FixtureReport::Outcome::passed)
                failures += std::format("\n{} on {}: {}", entry.path().filename().string(), reference ? "the oracle" : "the engine", r.detail);
            else require(checked, "checked the final tick of " + entry.path().filename().string());
        }
        ++compared;
    }
    require(failures.empty(), failures);
    require(compared > 0, std::format("no traces for {}", release));
}

CIRCUIT_TEST("saplings, fungi and bone meal grow the official features (1.21.8)") {
    compare_features("1.21.8", "java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8");
}

CIRCUIT_TEST("saplings, fungi and bone meal grow the official features (1.21.4)") {
    compare_features("1.21.4", "java-1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4");
}

// The features that `/place feature` made on the official servers, one after
// another from the level's random state: the generator must leave the same
// cells and take exactly as many draws. The distances of leaves, which settle
// later, are not compared here (compare_features does).
void compare_placed(const std::string& release, const char* bundle_id, const char* variable) {
    const auto data = official(bundle_id, variable);
    if (!data) return;
    const auto* mapping = evidence::ContentMapping::for_game_version(release);
    require(mapping, "the names of this release");
    const auto plain = [](std::string state) {
        const auto at = state.find("distance=");
        return at == std::string::npos ? state : state.replace(at, 10, "distance=?");
    };
    std::size_t placed = 0;
    std::string failures;
    for (const auto& entry : sorted_entries({fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/placed_features" / release})) {
        const auto trace = read_fixture(entry.path());
        const auto name = entry.path().filename().string();
        using Cell = std::tuple<int, int, int>;
        std::map<Cell, gameplay::BlockState> world;
        const auto state_of = [&](const std::string& notation) {
            const auto state = mapping->block(notation);
            require(state.has_value(), state ? "" : state.error());
            return *state;
        };
        const auto read = [&](contracts::BlockPos p) {
            const auto it = world.find({p.x, p.y, p.z});
            return it == world.end() ? gameplay::blocks::air() : it->second;
        };
        gameplay::LevelRandom random(0);
        for (const auto& action : trace.actions) {
            if (action.kind == evidence::Action::Kind::set) {
                world[{action.pos.x, action.pos.y, action.pos.z}] = state_of(action.state);
                continue;
            }
            std::istringstream words(action.command);
            std::string place, feature, id;
            contracts::BlockPos at{};
            words >> place >> feature >> id >> at.x >> at.y >> at.z;
            require(words && place == "place" && feature == "feature", "a placed feature");
            auto counted = random;
            const auto draws = std::ranges::find_if(trace.rng, [&](const auto& r) { return r.tick == action.tick; });
            require(draws != trace.rng.end(), "a recorded number of draws");
            for (std::uint64_t i = 0; i < draws->draws; ++i) (void)counted.next_float();
            const gameplay::GenerationWindow window{[](contracts::ChunkPos) { return true; }, read,
                                                    [](contracts::BlockPos) { return std::string_view("minecraft:plains"); }};
            const auto made = data->generator->feature(contracts::DimensionId::overworld, id, at, window, random);
            std::map<Cell, std::string> want;
            for (const auto& change : trace.recorded_changes)
                if (change.tick == action.tick && change.stage == "commands")
                    want[{change.pos.x, change.pos.y, change.pos.z}] = plain(change.after);
            if (made)
                for (const auto& block : made->blocks) world[{block.pos.x, block.pos.y, block.pos.z}] = block.state;
            std::size_t different = 0;
            std::string first;
            const auto differs = [&](Cell cell, const std::string& expected, const std::string& got) {
                if (expected == got || different++) return;
                first = std::format("({},{},{}) {} not {}", std::get<0>(cell), std::get<1>(cell), std::get<2>(cell), got, expected);
            };
            const auto noted = [&](Cell cell) {
                return plain(gameplay::registry::notation(read({std::get<0>(cell), std::get<1>(cell), std::get<2>(cell)}).registry_state()));
            };
            for (const auto& [cell, state] : want) differs(cell, state, noted(cell));
            if (made)
                for (const auto& block : made->blocks) {
                    const Cell cell{block.pos.x, block.pos.y, block.pos.z};
                    if (!want.contains(cell) && !block.state.is_air()) differs(cell, "nothing new", noted(cell));
                }
            if (different || random.state() != counted.state())
                failures += std::format("\n{} tick {}: {} of {} cells differ {}{}", name, action.tick, different, want.size(), first,
                                        random.state() != counted.state() ? "; other draws" : "");
            random = counted;
            for (const auto& change : trace.recorded_changes)
                if (change.tick == action.tick) world[{change.pos.x, change.pos.y, change.pos.z}] = state_of(change.after);
            ++placed;
        }
    }
    require(failures.empty(), failures);
    require(placed >= 60, std::format("{} features placed", placed));
}

CIRCUIT_TEST("placed fungi, cherries and mangroves match the official ones cell by cell and draw by draw (1.21.8)") {
    compare_placed("1.21.8", "java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8");
}
CIRCUIT_TEST("placed fungi, cherries and mangroves match the official ones cell by cell and draw by draw (1.21.4)") {
    compare_placed("1.21.4", "java-1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4");
}

// A scene made here, not recorded: it passes when no tick fails, every fifth
// world passes the checkpoint reader and `seen` accepts the last one.
struct Scene {
    evidence::Fixture f;
    Scene(std::string title, contracts::BlockPos low, contracts::BlockPos high, contracts::Tick ticks, std::uint32_t speed = 0) {
        f.format = 2;
        f.title = std::move(title);
        f.game_version = "1.21.8";
        f.source = contracts::EvidenceSource::circuit_reference;
        f.harness = "-";
        f.mechanisms = {"plants"};
        f.area_min = low;
        f.area_max = high;
        f.ticks = ticks;
        f.random_tick_speed = speed;
    }
    void set(contracts::BlockPos pos, std::string state) {
        evidence::Action action;
        action.kind = evidence::Action::Kind::set;
        action.pos = pos;
        action.state = "minecraft:" + std::move(state);
        f.actions.push_back(std::move(action));
    }
    void meal(contracts::Tick tick, contracts::BlockPos pos) {
        evidence::Action action;
        action.tick = tick;
        action.kind = evidence::Action::Kind::use_with;
        action.pos = pos;
        action.item = "minecraft:bone_meal";
        meals.push_back(std::move(action));
    }
    void run(const Official& data, std::string biome, const std::function<void(const runtime::Engine&)>& seen = {}) {
        // One stone that stays gives the runner something to compare.
        const auto mark = f.area_min;
        set(mark, "bedrock");
        f.block_probes = {{f.ticks, mark, {"minecraft:bedrock"}, 0}};
        std::ranges::stable_sort(meals, {}, &evidence::Action::tick);
        f.actions.insert(f.actions.end(), meals.begin(), meals.end());
        for (const bool reference : {false, true}) {
            const auto r = evidence::evaluate_fixture(
                f, newest_executor(reference ? oracle::oracle_engine_factory() : engine_under_test(), data.packs,
                                   {biome, data.generator, [save = saved("java-1.21.8"), seen](const runtime::Engine& e) {
                                        save(e);
                                        if (seen) seen(e);
                                    }}));
            require(r.outcome == evidence::FixtureReport::Outcome::passed, std::format("{}: {}", f.title, r.detail));
        }
    }
    std::vector<evidence::Action> meals;
};

CIRCUIT_TEST("a nest on a grown birch keeps its bees in the world and its checkpoint") {
    const auto data = official("java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!data) return;
    Scene s("birches beside flowers", {0, 60, 0}, {127, 90, 127}, 40);
    for (int x = 4; x < 128; x += 8)
        for (int z = 4; z < 128; z += 8) {
            for (int dx = -1; dx <= 1; ++dx) s.set({x + dx, 61, z}, "grass_block[snowy=false]");
            s.set({x, 62, z}, "birch_sapling[stage=1]");
            s.set({x + 1, 62, z}, "poppy");
            for (int t = 0; t < 6; ++t) s.meal(static_cast<contracts::Tick>(1 + t * 6 + (x + z) / 8 % 6), {x, 62, z});
        }
    std::size_t nests = 0, bees = 0;
    s.run(*data, "minecraft:plains", [&](const runtime::Engine& e) {
        nests = bees = 0;
        const auto dump = e.dump();
        for (const auto& [pos, entity] : dump.overworld().block_entities) {
            const auto block = e.block(contracts::DimensionId::overworld, pos);
            require(block.has_value(), std::format("a nest at {},{},{} in a loaded column", pos.x, pos.y, pos.z));
            if (gameplay::registry::notation(block->registry_state()).find("bee_nest") == std::string::npos) continue;
            ++nests;
            bees += entity.hive->bees.size();
        }
    });
    require(nests > 0 && bees >= 2 * nests, std::format("{} nests with {} bees", nests, bees));
}

CIRCUIT_TEST("plants grow to the limits of the world without a fault") {
    const auto data = official("java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!data) return;
    constexpr std::array plants{
        std::pair{"grass_block[snowy=false]", "oak_sapling[stage=1]"}, std::pair{"grass_block[snowy=false]", "spruce_sapling[stage=1]"},
        std::pair{"grass_block[snowy=false]", "jungle_sapling[stage=1]"}, std::pair{"grass_block[snowy=false]", "cherry_sapling[stage=1]"},
        std::pair{"grass_block[snowy=false]", "dark_oak_sapling[stage=1]"},
        std::pair{"mud", "mangrove_propagule[age=4,hanging=false,stage=1,waterlogged=false]"},
        std::pair{"rooted_dirt", "azalea"}, std::pair{"mycelium[snowy=false]", "red_mushroom"}, std::pair{"mycelium[snowy=false]", "brown_mushroom"},
        std::pair{"crimson_nylium", "crimson_fungus"}, std::pair{"warped_nylium", "warped_fungus"}, std::pair{"end_stone", "chorus_flower[age=0]"},
        std::pair{"grass_block[snowy=false]", "short_grass"}, std::pair{"sand", "short_dry_grass"}, std::pair{"moss_block", "moss_carpet"},
        std::pair{"stone", "vine[east=false,north=false,south=false,up=true,west=false]"}};
    // The last block of the farthest columns a scene can have: the runner's
    // tickets lie one column around it and reach two further, which must still
    // be inside the border. The tick of a
    // plant there meets loaded columns that do not tick, not the border itself.
    constexpr int edge = (contracts::world_border / 16 - 3) * 16 - 1;
    struct Place { const char* name; int x, y, z; };
    for (const auto& at : {Place{"under the build height", 0, 315, 0}, Place{"at the build height", 0, 318, 0}, Place{"at the bottom", 0, -64, 0},
                           Place{"at the eastern edge", edge - 3, 80, 0}, Place{"at the south-western edge", -edge - 1, 80, edge - 3}}) {
        const int top = std::min(at.y + 6, 319);
        const bool south = at.z > 0;
        Scene s(std::string("plants ") + at.name, south ? contracts::BlockPos{at.x, at.y, at.z - 124} : contracts::BlockPos{at.x, at.y, 0},
                south ? contracts::BlockPos{at.x + 3, top, at.z + 3} : contracts::BlockPos{at.x + 3, top, 127}, 24, 100);
        for (std::size_t i = 0; i < plants.size(); ++i) {
            const int z0 = south ? at.z - static_cast<int>(i) * 8 : static_cast<int>(i) * 8;
            const std::string ground = plants[i].first;
            for (int dx = 0; dx < 4; ++dx)
                for (int dz = 0; dz < 4; ++dz) {
                    if (dx == 0 && dz == 0 && i == (south ? plants.size() - 1 : 0)) continue; // the mark's cell
                    s.set({at.x + dx, at.y, z0 + dz}, ground);
                    s.set({at.x + dx, at.y + 1, z0 + dz}, plants[i].second);
                    s.meal(static_cast<contracts::Tick>(1 + (dx + 4 * dz) % 8), {at.x + dx, at.y + 1, z0 + dz});
                    s.meal(static_cast<contracts::Tick>(9 + (dx + 4 * dz) % 8), {at.x + dx, at.y + 1, z0 + dz});
                    s.meal(static_cast<contracts::Tick>(17 + dz), {at.x + dx, at.y, z0 + dz});
                }
        }
        // What stands there at the end: trees where there is room, and none
        // in the last layer of the world.
        std::map<std::string, std::size_t, std::less<>> grown;
        s.run(*data, "minecraft:warm_ocean", [&](const runtime::Engine& e) {
            grown.clear();
            for (int x = s.f.area_min.x; x <= s.f.area_max.x; ++x)
                for (int y = at.y + 1; y <= std::min(at.y + 12, 319); ++y)
                    for (int z = s.f.area_min.z; z <= s.f.area_max.z; ++z)
                        if (const auto b = e.block(contracts::DimensionId::overworld, {x, y, z}); b && !b->is_air() && !b->is_unloaded())
                            if (const auto state = gameplay::physics::registry_state_of(*b))
                                ++grown[std::string(gameplay::registry::game_name(*gameplay::registry::block_of(*state)))];
        });
        std::string all;
        for (const auto& [name, count] : grown) all += std::format(" {} {}", name, count);
        const auto some = [&](std::string_view name) { require(grown.contains(name), std::format("{} {}; there is{}", name, at.name, all)); };
        const auto none = [&](std::string_view name) { require(!grown.contains(name), std::format("no {} {}; there is{}", name, at.name, all)); };
        constexpr std::array wood{"oak_log", "spruce_log", "jungle_log", "cherry_log", "dark_oak_log", "mangrove_log", "mushroom_stem"};
        // The fungi put a stem even at the build height, which nobody recorded.
        some("crimson_stem");
        some("warped_stem");
        // Close together, not every kind finds its room.
        const auto kinds = std::ranges::count_if(wood, [&](std::string_view name) { return grown.contains(name); });
        if (at.y < 300) require(kinds >= 4, std::format("{} kinds of trees {}; there is{}", kinds, at.name, all));
        else if (at.y >= 318) for (const auto* name : wood) none(name);
        if (at.y < 318) {
            some("chorus_plant");
            some("tall_grass");
        } else {
            none("chorus_plant");
            none("tall_grass");
        }
    }
}
} // namespace
