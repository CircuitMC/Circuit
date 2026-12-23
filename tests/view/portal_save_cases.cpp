// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "../support/check.hpp"
#include "../support/density_pack.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace {
using namespace circuit::test;
using circuit::app::World;
namespace fs = std::filesystem;

struct Directory {
    fs::path path;
    Directory() {
        auto name = (fs::temp_directory_path() / "circuit-travel-XXXXXX").string();
        require(::mkdtemp(name.data()), "create a temporary world");
        path = name;
    }
    ~Directory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    void damage_latest() const {
        fs::path last;
        for (const auto& f : fs::directory_iterator(path)) {
            const auto name = f.path().filename().string();
            if (name.starts_with("gen-") && f.path().extension() == ".bin") last = std::max(last, f.path());
        }
        require(!last.empty(), "found the latest generation");
        std::ofstream stream(last, std::ios::binary | std::ios::trunc);
        stream << "torn";
        stream.close();
        require(stream.good(), "damage only the disposable latest generation");
    }
};

circuit::app::Config settings(std::string_view game, const Directory& dir) {
    auto c = circuit::app::parse_config("entity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\n"
                                      "player-rules=v15\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n"
                                      "omit-pristine-columns=true\nseed=41\n");
    c.version = game;
    c.world = dir.path;
    return c;
}

constexpr BlockPos p{-1, 64, 0};

WorldDump contact(World& w) {
    w.commands().admit(ticket(1045, {-1, 0}, 0)).value();
    w.advance();
    w.commands().admit(place(p, registry_block("end_portal"))).value();
    w.commands().admit(SpawnItem{{-0.5, 64.5, 0.5}, {}, {items::coal, 2}, 17, 84}).value();
    w.advance();
    const auto state = w.engine().dump();
    const auto& entities = state.overworld().entities;
    require(entities.size() == 1 && entities.front().item().portal.pending, "contact before the next turn");
    return state;
}

CIRCUIT_TEST("portal rules must be explicit and an empty v15 world cannot open under an older player history") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Directory dir;
        auto c = settings(game, dir);
        require(c.bundle().rules->id == portal_rules, "the server requests the travel epoch");
        const auto data = circuit::server::load_server_data(c.bundle(), {}).value();
        { World w(c, data, World::Open::play); }
        c.set("player-rules", "true");
        require(c.bundle().rules->id == player_rules, "no implicit change for player worlds");
        bool refused = false;
        try { World w(c, World::Open::existing); } catch (const std::runtime_error&) { refused = true; }
        require(refused, "the world is protected before any portal appears");
        c.set("player-rules", "v15");
        c.player_rules = false;
        refused = false;
        try { (void)c.bundle(); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "travel requires persistent players");
    }
}

CIRCUIT_TEST("clean stop cancels a pending portal crossing in both generations while recovery preserves the contact") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int cut = 0; cut < 3; ++cut) {
        Directory dir;
        const auto config = settings(game, dir);
        const auto data = circuit::server::load_server_data(config.bundle(), {}).value();
        WorldDump state;
        {
            World w(config, data, World::Open::play);
            state = contact(w);
            // No save, running save, then a normal shutdown with the same clock.
            if (cut >= 1) w.save(1100);
            if (cut == 2) {
                w.save(1100, World::SavePoint::shutdown);
                state.level(DimensionId::overworld).entities.front().item().portal.pending = false;
            }
        }
        for (int attempt = 0; attempt <= (cut == 2 ? 1 : 0); ++attempt) {
            if (attempt) dir.damage_latest();
            World readonly(config, data, World::Open::existing);
            require(readonly.engine().dump() == state, "preserve precisely the intended boundary on a cold reader");
        }
        World live(config, data, World::Open::play);
        live.commands().admit(ticket(1110, {-1, 0}, 0)).value();
        live.commands().admit(place(p, blocks::air())).value();
        live.advance();
        const auto after = live.engine().dump();
        const auto& here = after.overworld().entities;
        const auto& end = after.level(DimensionId::the_end).entities;
        if (cut == 2) {
            require(here.size() == 1 && end.empty() && !here.front().has_item_portal_state(), "no phantom crossing");
        } else {
            require(here.empty() && end.size() == 1 && end.front().uuid == state.overworld().entities.front().uuid &&
                    end.front().item().portal.cooldown == 299, "the recovered contact transfers exactly once");
        }
    }
}

CIRCUIT_TEST("a clean save keeps the End item and its cooldown after a completed crossing") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Directory dir;
        const auto c = settings(game, dir);
        const auto data = circuit::server::load_server_data(c.bundle(), {}).value();
        WorldDump expected;
        {
            World w(c, data, World::Open::play);
            contact(w);
            w.commands().admit(place(p, blocks::air())).value();
            w.advance();
            expected = w.engine().dump();
            require(expected.level(DimensionId::the_end).entities.size() == 1, "arrived in the destination");
            w.save(1100, World::SavePoint::shutdown);
        }
        World recovered(c, data, World::Open::existing);
        require(recovered.engine().dump() == expected, "cooldown and destination survive a clean save");
    }
}
CIRCUIT_TEST("the player rules selector is exact and cannot reinterpret an older save") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Directory dir;
        auto c = settings(game, dir);
        for (auto bad : {"v14", "v15x", "15", "truev15", "V15", ""}) {
            bool refused{};
            try { c.set("player-rules", bad); } catch (const std::invalid_argument&) { refused = true; }
            require(refused && c.bundle().rules->id == portal_rules, "reject invalid values before changing the selection");
        }
        c.set("player-rules", "false");
        require(!c.player_rules && c.bundle().rules->id == identity_rules, "reset to identity rules");
        c.set("player-rules", "true");
        const auto data = circuit::server::load_server_data(c.bundle(), {}).value();
        { World w(c, data, World::Open::play); }
        c.set("player-rules", "v15");
        bool refused{};
        try { World w(c, World::Open::existing); } catch (const std::runtime_error&) { refused = true; }
        require(refused, "v15 cannot adopt a v14 world");
        c.set("player-rules", "true");
        World v14(c, World::Open::existing);
        require(v14.engine().time() == 0, "the first generation remains readable");
        c.set("player-rules", "v15");
        c.entity_namespace.reset();
        refused = false;
        try { (void)c.bundle(); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "v15 still requires a namespace");
    }
}

CIRCUIT_TEST("a v15 Anvil import keeps pending leaf work after replacement and a native restart") {
    namespace anvil = circuit::server::anvil;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Directory dir;
        auto c = settings(game, dir);
        c.world = dir.path / "native";
        const auto& bundle = c.bundle();
        const auto data = circuit::server::load_server_data(bundle, {}).value();
        WorldDump state;
        state.time = 45;
        state.next_entity_id = 1;
        state.entity_namespace = c.entity_namespace;
        auto& level = state.level(DimensionId::overworld);
        const BlockPos here{-3, -17, 40};
        level.chunks.push_back({.pos = chunk_of(here), .saved_at = state.time});
        level.blocks.emplace_back(here, blocks::stone().raw());
        for (const auto* name : {"birch_leaves", "oak_leaves"}) {
            const auto i = level.next_suborder++;
            const auto target = registry_tick_target(registry_block(name));
            level.ticks.push_back({TickList::block, {here, BlockType::other, 50 + i, 0, i, target}});
        }
        canonicalize(state);
        const auto original = dir.path / "original";
        const auto copy = dir.path / "roundtrip";
        const auto saved = anvil::export_world(state, bundle, original, {.seed = 41, .expected_entity_namespace = c.entity_namespace});
        require(saved && saved->scheduled_ticks == 2, "write two pending targets under the stone");
        const auto report = circuit::app::import_from(c, data, original, false);
        require(report.scheduled_ticks == 2 && report.unsupported.empty(), "automatic precise v15 input");
        {
            World w(c, data, World::Open::play);
            require(w.engine().dump().overworld().ticks == state.overworld().ticks, "native import preserves both identities");
            w.save(1100, World::SavePoint::shutdown);
        }
        World recovered(c, World::Open::existing);
        require(recovered.export_to(copy).scheduled_ticks == 2, "both survive the native history");
        const anvil::ImportOptions exact{.entity_namespace = c.entity_namespace, .read_tick_targets = true};
        const auto back = anvil::import_world(copy, bundle, exact);
        require(back && back->state.overworld().ticks == state.overworld().ticks, "same two names after export");
    }
}

CIRCUIT_TEST("the native plains mode is a world creation choice and precedes replay") {
    using namespace circuit::storage;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool enabled : {false, true}) {
        Directory dir;
        auto c = settings(game, dir);
        c.set("experimental-passive-spawning", enabled ? "true" : "false");
        const auto data = circuit::server::load_server_data(c.bundle(), {}).value();
        WorldDump state;
        {
            World live(c, data, World::Open::play);
            live.advance();
            state = live.engine().dump();
        }
        {
            PosixFilesystem files;
            WorldDirectory reader(files, dir.path, game, std::string(portal_rules), c.entity_namespace);
            const auto saved = reader.recover().value().value();
            const auto& meta = saved.checkpoint.extras.at("circuit:server");
            require(meta.at(0) == (enabled ? std::byte{17} : std::byte{4}) &&
                    (!enabled || meta.at(1) == std::byte{4}) && !saved.inputs.empty(),
                    "an empty herd still saves its setting before the WAL");
        }
        c.passive_spawning = !enabled;
        bool refused{};
        try { World wrong(c, data, World::Open::existing); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot change the replay mode");
        c.passive_spawning.reset();
        World reopened(c, data, World::Open::existing);
        require(reopened.engine().dump() == state, "omitting the option restores the original mode");
    }
}

CIRCUIT_TEST("an active plains mode and a blob tree profile cannot wrap each other") {
    using namespace circuit::storage;
    Directory source;
    const auto original = settings("java-1.21.8", source);
    const auto data = circuit::server::load_server_data(original.bundle(), {}).value();
    { World live(original, data, World::Open::play); }
    PosixFilesystem files;
    WorldDirectory reader(files, source.path, original.version, std::string(portal_rules), original.entity_namespace);
    const auto saved = reader.recover().value().value().checkpoint;
    for (bool plains_first : {false, true}) {
        Directory dir;
        auto invalid = saved;
        auto& metadata = invalid.extras.at("circuit:server");
        require(metadata.at(0) == std::byte{4}, "ordinary typed world");
        metadata.insert(metadata.begin(), plains_first ? std::byte{18} : std::byte{17});
        metadata.insert(metadata.begin(), plains_first ? std::byte{17} : std::byte{18});
        const auto c = settings(original.version, dir);
        {
            WorldDirectory writer(files, dir.path, c.version, std::string(portal_rules), c.entity_namespace);
            writer.checkpoint(invalid).value();
        }
        bool refused{};
        try { World wrong(c, data, World::Open::existing); }
        catch (const std::runtime_error& e) {
            const std::string_view reason = e.what();
            refused = reason.find("invalid saved passive spawning mode") != std::string_view::npos ||
                      reason.find("invalid server metadata") != std::string_view::npos ||
                      reason.find("invalid saved seeded tree settings") != std::string_view::npos;
        }
        require(refused, "reject the nested metadata before opening a live world");
    }
}

CIRCUIT_TEST("natural spawning refuses a legacy ruleset, a custom biome and ambiguous options") {
    Directory dir;
    auto c = settings("java-1.21.8", dir);
    c.set("experimental-passive-spawning", "true");
    auto rejects = [](auto action) {
        try { action(); } catch (const std::invalid_argument&) { return true; }
        return false;
    };
    require(rejects([&] { c.set("experimental-passive-spawning", "false"); }), "duplicate");
    c.passive_spawning.reset();
    require(rejects([&] { c.set("experimental-passive-spawning", "sometimes"); }), "unknown value");
    c.passive_spawning = true;
    c.use_v15 = false;
    require(rejects([&] { (void)c.bundle(); }), "pre-v15");
    c.use_v15 = true;
    c.flat_type = true;
    c.flat_layers = {{"minecraft:grass_block", 1}};
    require(c.bundle().rules->id == portal_rules, "explicit grass world");
    c.flat_biome = "minecraft:desert";
    require(rejects([&] { (void)c.bundle(); }), "non-plains habitat");
    require(fs::is_empty(dir.path), "no partial creation");
}

CIRCUIT_TEST("a v15 spawner import is opt-in, retains its inactive clock on restart and exports without activation flags") {
    namespace anvil = circuit::server::anvil;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool extended : {false, true}) {
        Directory dir;
        auto c = settings(game, dir);
        const auto& bundle = c.bundle();
        const auto data = circuit::server::load_server_data(bundle, {}).value();
        const auto source = dir.path / "source";
        const BlockPos here{-2, -59, 6};
        PassiveSpawner profile{AnimalSpecies::cow, 31, 17, 200, 3, 5, 15, 2};
        if (extended) {
            profile.species = {};
            profile.mob = circuit::contracts::SpawnerMob::zombie;
        }
        WorldDump initial;
        initial.entity_namespace = c.entity_namespace;
        initial.next_entity_id = 1;
        initial.time = 45;
        auto& level = initial.level(DimensionId::overworld);
        level.chunks.push_back({.pos = chunk_of(here), .saved_at = initial.time});
        level.blocks.emplace_back(here, registry_block("spawner").raw());
        auto& cage = level.block_entities.emplace_back(here, BlockEntity{}).second;
        cage.kind = BlockType::other;
        cage.spawner = profile;
        level.next_block_entity_order = 1;
        anvil::export_world(initial, bundle, source, {.seed = 41, .expected_entity_namespace = c.entity_namespace}).value();
        c.world = dir.path / "old";
        c.set("player-rules", "true");
        bool refused{};
        try { (void)circuit::app::import_from(c, data, source, false, !extended, extended); }
        catch (const std::exception&) { refused = true; }
        require(refused && !fs::exists(c.world), "no output for an incompatible history");
        c.set("player-rules", "v15");
        if (extended) {
            refused = false;
            try { (void)circuit::app::import_from(c, data, source, false, true); }
            catch (const std::exception&) { refused = true; }
            require(refused && !fs::exists(c.world), "passive-only import leaves no partial destination");
        }
        for (const bool active : {false, true}) {
            c.world = dir.path / (active ? "active" : "inert");
            const auto report = circuit::app::import_from(c, data, source, false, active && !extended, active && extended);
            require(report.block_entities == 1 && report.unsupported.empty(), "one valid spawner");
            const auto check = [&](World& world) {
                const auto dump = world.engine().dump();
                const auto& saved = dump.overworld().block_entities.at(0).second;
                require(active ? saved.spawner == profile : !saved.spawner && !saved.saved.bytes().empty(),
                        "select active state or unchanged opaque data");
            };
            {
                World w(c, data, World::Open::play);
                check(w);
                w.save(1100, World::SavePoint::shutdown);
            }
            World restored(c, World::Open::existing);
            check(restored);
            const auto copy = dir.path / (active ? "active-copy" : "inert-copy");
            restored.export_to(copy);
            const anvil::ImportOptions opts{.entity_namespace = c.entity_namespace, .read_passive_spawners = true,
                                            .read_mob_spawners = extended};
            const auto back = anvil::import_world(copy, bundle, opts);
            require(back && back->state.overworld().block_entities.at(0).second.spawner == profile,
                    "both outputs carry the original configuration");
        }
    }
}

CIRCUIT_TEST("monster spawning validates its setting before replay and preserves it without a server metadata revision") {
    using namespace circuit::storage;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool enabled : {false, true}) {
        Directory dir;
        auto c = settings(game, dir);
        c.set("spawn-monsters", enabled ? "true" : "false");
        const auto data = circuit::server::load_server_data(c.bundle(), {}).value();
        WorldDump state;
        {
            World live(c, data, World::Open::play);
            live.advance();
            state = live.engine().dump();
            require(state.spawn_monsters == enabled, "first open");
        }
        {
            PosixFilesystem files;
            WorldDirectory reader(files, dir.path, game, std::string(portal_rules), c.entity_namespace);
            const auto saved = reader.recover().value().value();
            const auto& meta = saved.checkpoint.extras.at("circuit:server");
            require(meta.at(0) == std::byte{4} && saved.checkpoint.state.spawn_monsters == enabled && !saved.inputs.empty(),
                    "the first checkpoint selects the same mode before replay");
        }
        const auto rejects = [](auto operation) {
            try { operation(); } catch (const std::invalid_argument&) { return true; }
            return false;
        };
        require(rejects([&] { c.set("spawn-monsters", "true"); }), "duplicate even if explicitly disabled");
        c.spawn_monsters = !enabled;
        require(rejects([&] { World wrong(c, data, World::Open::existing); }), "conflict with a saved decision");
        c.spawn_monsters.reset();
        require(rejects([&] { c.set("spawn-monsters", "sometimes"); }), "invalid value");
        {
            World recovered(c, data, World::Open::existing);
            require(recovered.engine().dump() == state, "recovery takes the saved decision");
        }
        c.spawn_monsters = true;
        c.use_v15 = false;
        require(rejects([&] { (void)c.bundle(); }), "earlier rules cannot enable natural hostiles");
    }
}

CIRCUIT_TEST("fish spawning accepts only an explicit v15 launch choice and restores it before replay") {
    const auto rejects = [](auto operation) {
        try { operation(); } catch (const std::invalid_argument&) { return true; }
        return false;
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool enabled : {false, true}) {
        Directory dir;
        auto c = settings(game, dir);
        c.set("spawn-water-ambient", enabled ? "true" : "false");
        const auto data = circuit::server::load_server_data(c.bundle(), {}).value();
        WorldDump state;
        {
            World live(c, data, World::Open::play);
            live.advance();
            state = live.engine().dump();
            require(state.spawn_water_ambient == enabled && !state.spawn_monsters, "independent feature flags");
        }
        require(rejects([&] { c.set("spawn-water-ambient", "false"); }), "duplicate setting");
        c.spawn_water_ambient = !enabled;
        require(rejects([&] { World wrong(c, data, World::Open::existing); }), "conflicting saved mode");
        c.spawn_water_ambient.reset();
        require(rejects([&] { c.set("spawn-water-ambient", "sometimes"); }), "invalid setting");
        {
            World reopened(c, data, World::Open::existing);
            require(reopened.engine().dump() == state, "omission keeps the saved mode and every random draw");
        }
        c.spawn_water_ambient = true;
        c.use_v15 = false;
        require(rejects([&] { (void)c.bundle(); }), "earlier rules cannot enable fish spawning");
    }
}

CIRCUIT_TEST("monster spawning uses an explicit Anvil import decision without reading or writing parent properties") {
    namespace anvil = circuit::server::anvil;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Directory dir;
        auto c = settings(game, dir);
        const auto& bundle = c.bundle();
        const auto data = circuit::server::load_server_data(bundle, {}).value();
        const auto source = dir.path / "source";
        const auto other = dir.path / "server.properties";
        std::ofstream(other) << "spawn-monsters=true\n";
        WorldDump initial;
        initial.entity_namespace = c.entity_namespace;
        initial.next_entity_id = 1;
        initial.time = 19;
        auto& level = initial.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {}, .saved_at = initial.time});
        level.blocks.emplace_back(BlockPos{3, -61, 4}, blocks::stone().raw());
        anvil::export_world(initial, bundle, source, {.seed = 41, .expected_entity_namespace = c.entity_namespace}).value();
        for (bool enabled : {false, true}) {
            c.world = dir.path / (enabled ? "enabled" : "omitted");
            const auto copy = dir.path / (enabled ? "copy-true" : "copy-false");
            if (enabled) {
                c.set("spawn-monsters", "true");
                c.set("spawn-water-ambient", "true");
            }
            const auto reports = [enabled](const auto& report) {
                return std::ranges::any_of(report.notes, [&](const auto& line) {
                    return line.contains(enabled ? "spawn-monsters=true" : "spawn-monsters=false");
                }) && std::ranges::any_of(report.notes, [&](const auto& line) {
                    return line.contains(enabled ? "spawn-water-ambient=true" : "spawn-water-ambient=false");
                });
            };
            const auto report = circuit::app::import_from(c, data, source, false);
            require(reports(report), "the import reports the new world decision");
            c.spawn_monsters.reset();
            c.spawn_water_ambient.reset();
            {
                World live(c, data, World::Open::play);
                const auto state = live.engine().dump();
                require(state.spawn_monsters == enabled && state.spawn_water_ambient == enabled,
                        "explicit decision or default off");
                live.save(1100, World::SavePoint::shutdown);
            }
            World recovered(c, data, World::Open::existing);
            const auto before = recovered.engine().dump();
            require(before.spawn_monsters == enabled && before.spawn_water_ambient == enabled && reports(recovered.export_to(copy)) &&
                    recovered.engine().dump() == before, "the report carries the destination setting");
            const auto back = anvil::import_world(copy, bundle, {.entity_namespace = c.entity_namespace});
            require(back && !back->state.spawn_monsters && !back->state.spawn_water_ambient && !fs::exists(copy / "server.properties"),
                    "the server option does not become Anvil terrain data");
            std::ifstream saved(other);
            std::string line;
            require(std::getline(saved, line) && line == "spawn-monsters=true" && !std::getline(saved, line),
                    "the neighboring file stays intact");
        }
    }
}


CIRCUIT_TEST("spatial population mode survives native recovery without a stored biome grid") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DensityPack pack;
        pack.spatial();
        pack.replace(pack.plains, R"("spawners":{})",
                     R"("spawners":{"creature":[{"type":"minecraft:cow","weight":3,"minCount":2,"maxCount":2}]})");
        pack.save();
        Directory dir;
        auto c = settings(game, dir);
        c.set("data-pack", pack.root.string());
        c.set("level-type", "lab:hollow");
        c.set("experimental-passive-spawning", "true");
        WorldDump state;
        {
            World w(c, World::Open::play);
            require(!w.biomes(), "fixed plains has no independent grid");
            w.commands().admit(ticket(1052, {0, 0}, 0)).value();
            w.advance();
            state = w.engine().dump();
        }
        c.passive_spawning = false;
        bool refused = false;
        try { World conflict(c, World::Open::existing); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot disable the population option on replay");
        c.passive_spawning.reset();
        World w(c, World::Open::existing);
        require(!w.biomes() && w.engine().dump() == state, "recompile populations before log replay");
    }
}
} // namespace
