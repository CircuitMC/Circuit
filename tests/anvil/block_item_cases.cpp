// SPDX-License-Identifier: AGPL-3.0-only
// Every block item of both versions put down by a player, saved, loaded and
// broken again, under the newest rules on the runtime and the oracle.
#include "../oracle/oracle_engine.hpp"
#include "../support/placement_scenes.hpp"
#include "column_fixture.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/server/anvil.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <format>
#include <iostream>
#include <set>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;
constexpr auto surface = DimensionId::overworld;
constexpr circuit::entity::Uuid space{41, 17};
constexpr PlayerKey alice{1, 2};

struct Pair {
    const VersionBundle& bundle;
    std::unique_ptr<runtime::Engine> strict, oracle;
    Admissions admit;

    void open(const WorldDump& state) {
        strict = runtime::strict_engine_factory()(bundle, 7, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &state);
        require(strict->dump() == state && oracle->dump() == state, "loading keeps the world");
    }
    void advance(std::vector<CommandBody> bodies = {}) {
        const auto batch = admit(std::move(bodies));
        strict->advance(batch);
        oracle->advance(batch);
    }
    WorldDump state() const {
        auto out = strict->dump();
        require(out == oracle->dump(), "the runtime's world is the oracle's");
        return out;
    }
};

struct Site {
    std::string item;
    BlockPos target;
    BlockState placed{blocks::air()};
};

// The items of the official report, and whether any of its contexts placed
// one, without those that the release lacks.
std::map<std::string, bool> reported(std::string_view release) {
    const auto lines = [](const char* file) {
        std::ifstream in(std::filesystem::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/placement" / file);
        require(in.is_open(), file);
        std::vector<std::vector<std::string>> out;
        for (std::string line; std::getline(in, line);)
            if (!line.empty() && line.front() != '#') out.push_back(scenes::split(line, ' '));
        return out;
    };
    std::map<std::string, bool> out;
    for (const auto& f : lines("placement-1.21.8.txt"))
        out[f[0].substr(10)] = std::ranges::any_of(f | std::views::drop(1), [](const auto& s) { return s != "none" && s != "\""; });
    if (release != "1.21.8")
        for (const auto& f : lines("placement-1.21.4-only.txt"))
            if (f[0] == "absent")
                for (const auto& item : f | std::views::drop(1)) out.erase(item.substr(10));
    return out;
}

scenes::Scene plain(Direction face) {
    scenes::Scene s;
    s.name = "plain";
    s.yaw = 180;
    s.pitch = 10;
    s.face = face;
    s.clicked = BlockPos{}.relative(opposite(face));
    s.cursor = {0.5F, 0.5F, 0.5F};
    s.cells = {{{0, -1, 0}, "grass_block"}};
    if (face != Direction::up) s.cells.push_back({s.clicked, "stone"});
    return s;
}

void round_trip(const char* release) {
    const auto& bundle = **BundleRegistry::select_for_replay(std::string("java-") + release, portal_rules);
    const auto recorded = scenes::read(release);
    const auto report = reported(release);
    WorldDump start;
    start.entity_namespace = space;
    start.next_entity_id = 1;
    Pair world{bundle, {}, {}, {}};
    world.open(start);
    world.advance({ticket(1, {3, 3}, 5), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}, PlayerPresence{alice, {0.5, 90, 0.5}}});
    world.advance({PlayerMode{alice, 1}});

    // Each item gets a site of its own: the first recorded scene that takes
    // it, else a click on a floor, a wall or a ceiling, in this order.
    std::vector<Site> sites;
    std::int32_t next = 0;
    const auto put = [&](const std::string& name, const scenes::Scene& scene, const scenes::Item& item) {
        const BlockPos target{next % 12 * 8 + 4, 80 + next / 144 * 12, next / 12 % 12 * 8 + 4};
        ++next;
        const auto id = items::by_name("minecraft:" + name);
        require(id.has_value(), name);
        auto commands = scenes::build(scene, item, release, target);
        append(commands, scenes::stand(scene, alice, target));
        commands.push_back(SetPlayerSlot{alice, 36, {*id, 5, 0}});
        for (auto& c : scenes::click(scene, alice, target, true)) {
            if (auto* use = get_if<PlayerUse>(&c)) use->barred = false; // an operator, for the blocks that need one
            commands.push_back(std::move(c));
        }
        world.advance(std::move(commands));
        const auto now = world.strict->block(surface, target).value();
        if (now.is_air() || now.is(BlockType::water)) return false;
        sites.push_back({name, target, now});
        return true;
    };
    std::set<std::string> missing;
    for (const auto& [name, item] : recorded.items) {
        const auto taken = std::ranges::find_if(item.outcomes, [](const auto& o) {
            return !o.first.second && o.second && o.second->left == 4 && o.second->cells.starts_with("0 0 0=") && !o.second->cells.contains("=air");
        });
        if (taken == item.outcomes.end()) continue;
        if (!put(name, recorded.scenes.at(taken->first.first), item)) missing.insert(name);
    }
    for (const auto& [name, places] : report) {
        if (recorded.items.contains(name)) continue;
        if (!put(name, plain(Direction::up), {}) && !put(name, plain(Direction::south), {}) && !put(name, plain(Direction::down), {}) && places)
            missing.insert(name);
    }
    for (const auto& name : missing) std::cout << release << " not placed: " << name << '\n';
    require(missing.empty(), std::format("{} items were not placed", missing.size()));
    for (int i = 0; i < 3; ++i) world.advance();

    // The checkpoint is accepted, holds everything, and the world opens again.
    const auto keep = [&](const char* when) {
        const auto state = world.state();
        const storage::Checkpoint image{std::string(bundle.id), std::string(portal_rules), 7, state, {}};
        const auto restored = storage::decode_checkpoint(storage::encode_checkpoint(image));
        require(restored.has_value(), std::format("{}: the checkpoint is accepted", when));
        require(*restored == image, std::format("{}: the checkpoint holds the world", when));
        world.open(restored->state);
        return state;
    };
    const auto placed = keep("placed");
    for (const auto& site : sites)
        if (const auto now = state_at(placed, site.target); now.is_air()) std::cout << release << " did not stay: " << site.item << '\n';

    // So does an Anvil world.
    column_fixture::Directory dir;
    const auto exported = anvil::export_world(placed, bundle, dir.root / "world", {.expected_entity_namespace = space});
    require(exported.has_value(), exported ? std::string() : "export: " + exported.error());
    const auto imported = anvil::import_world(dir.root / "world", bundle, {.entity_namespace = space, .read_flat_biome = true, .read_mob_spawners = true});
    require(imported.has_value(), imported ? std::string() : "import: " + imported.error());
    std::size_t lost = 0;
    for (const auto& [at, raw] : placed.overworld().blocks)
        if (const auto back = state_at(imported->state, at); back.raw() != raw && ++lost <= 20)
            std::cout << std::format("{} at {} {} {}: {} came back as {}\n", release, at.x, at.y, at.z, block_notation(BlockState::decode(raw).value()), block_notation(back));
    require(!lost, std::format("{} blocks changed in the Anvil world", lost));
    const auto& before = placed.overworld().block_entities;
    const auto& after = imported->state.overworld().block_entities;
    std::size_t differ = 0;
    const auto names = [&](const auto& from, const auto& in, const char* what) {
        for (const auto& [at, box] : from)
            if (std::ranges::find(in, at, [](const auto& e) { return e.first; }) == in.end() && ++differ)
                std::cout << std::format("{} block entity {}: {}\n", release, what, block_notation(state_at(placed, at)));
    };
    // A spawner that was given no kind comes back without its empty record,
    // which means the same.
    auto kept = before;
    std::erase_if(kept, [&](const auto& e) { return is_passive_spawner(state_at(placed, e.first)) && !e.second.spawner; });
    require(kept.size() + 1 == before.size(), "one spawner was placed");
    names(kept, after, "lost");
    names(after, kept, "new");
    require(!differ, std::format("{} block entities differ in the Anvil world", differ));

    // Every block goes again, and the world is still one that can be saved.
    std::size_t broken = 0, left = 0;
    for (const auto& site : sites) {
        if (state_at(placed, site.target).is_air()) continue;
        auto commands = scenes::stand(plain(Direction::up), alice, site.target);
        commands.push_back(PlayerBreak{alice, site.target});
        world.advance(std::move(commands));
        const auto now = world.strict->block(surface, site.target).value();
        ++broken;
        if (now.is_air() || now.is(BlockType::water)) continue;
        ++left;
        std::cout << std::format("{} not broken: {} is {}\n", release, site.item, block_notation(now));
    }
    require(!left, std::format("{} blocks were not broken", left));
    for (int i = 0; i < 3; ++i) world.advance();
    const auto cleared = keep("broken");
    std::cout << std::format("{}: {} items placed, {} saved and broken, {} block entities left\n", release, sites.size(), broken,
                             cleared.overworld().block_entities.size());
}

CIRCUIT_TEST("every block item is placed, saved, loaded and broken again (1.21.8)") { round_trip("1.21.8"); }
CIRCUIT_TEST("every block item is placed, saved, loaded and broken again (1.21.4)") { round_trip("1.21.4"); }
} // namespace
