// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "../../src/server/block_interpreter.hpp"
#include "../../src/server/density_preset.hpp"
#include "../../src/server/flat_tree.hpp"
#include "../../src/server/pack_reload.hpp"
#include "../../src/server/structure_program.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/jigsaw_socket.hpp"
#include <circuit/runtime/strict.hpp>
#include <chrono>
#include <iostream>

namespace circuit::test {
namespace {
using namespace contracts;
using app::World;
constexpr auto releases = std::array{"java-1.21.4", "java-1.21.8"};

app::Config generated(const char* version, const DensityPack& home, const DensityPack& pack, std::string_view profile) {
    auto settings = app::parse_config("entity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\n"
        "player-rules=v15\nseed=543209\nomit-pristine-columns=true\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n"
        "data-pack=" + pack.root.string() + "\n" + std::string(profile));
    settings.version = version;
    settings.world = home.root / "world";
    return settings;
}

void compare_visit(World& world, const app::Config& config, runtime::EngineOptions options,
                   DimensionId level, ChunkPos where, std::uint32_t ticket) {
    const auto initial = world.engine().dump();
    options.chunk_lifecycle = runtime::ChunkLifecycle::live;
    options.data = world.loaded_data()->game;
    options.block_interpreter = server::command_interpreter(*world.loaded_data());
    const auto& bundle = config.bundle();
    auto strict = runtime::strict_engine_factory()(bundle, config.seed, options, &initial);
    auto oracle = oracle::oracle_engine_factory()(bundle, config.seed, options, &initial);
    const AddTicket visit{ticket, where, 0, TicketType::unknown, 33};
    const auto number = world.commands().admit(visit, level).value();
    world.advance();
    strict->advance({{number, visit, level}});
    oracle->advance({{number, visit, level}});
    const auto actual = strict->dump();
    require(actual == world.engine().dump() && actual == oracle->dump() &&
            strict->trace() == oracle->trace() && strict->changes() == oracle->changes() &&
            strict->persistence() == oracle->persistence(), "same generation, state, trace and changes");
}

CIRCUIT_TEST("pack reload keeps three spatial sources through selection, replay and compact recovery") {
    for (auto version : releases) {
        DensityPack pack, extra, home;
        pack.legacy_dimensions();
        pack.files["data/lab/function/start.mcfunction"] = "time set 123";
        pack.files["data/minecraft/tags/function/load.json"] = R"({"values":["lab:start"]})";
        pack.save();
        extra.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")}, {"data/lab/function/start.mcfunction", "time set 456"}};
        extra.save();
        auto config = generated(version, home, pack, "level-type=lab:hollow\n");
        const auto base = server::pack_names(config.packs);
        config.packs.packs.push_back(extra.root);
        gameplay::WorldDump saved;
        std::string fingerprint;
        {
            World world(config, World::Open::play);
            world.advance();
            const auto original = world.loaded_data();
            auto change = world.prepare_reload(base);
            world.commands().admit(AddTicket{51, {1, 2}, 0, TicketType::unknown, 33}).value();
            world.advance();
            const auto before = world.engine().dump();
            const auto ok = change.get()(world.next_ticket(), {});
            require(ok.has_value(), ok ? "" : ok.error());
            const auto after = world.engine().dump();
            require(after.levels == before.levels && before.time == after.time && after.schedule.count("minecraft:load", true),
                    "column completed under the old stack is retained");
            const auto next = world.loaded_data();
            fingerprint = next->fingerprint();
            require(fingerprint != original->fingerprint(), "selection changed");
            runtime::EngineOptions options;
            options.terrain = server::read_spatial_preset(config.bundle(), *next->packs, "lab:hollow", config.seed, true,
                gameplay::ClimateTies::column, false, world.generator_revision()).value();
            compare_visit(world, config, options, DimensionId::the_nether, {2, 3}, 52);
            require(world.engine().globals().day_time >= 123 && world.engine().globals().day_time < 126, "new load function ran");
            compare_visit(world, config, options, DimensionId::the_end, {3, 4}, 53);
            compare_visit(world, config, options, DimensionId::overworld, {4, 5}, 54);
            saved = world.engine().dump();
        }
        {
            World restored(config, World::Open::existing);
            require(restored.loaded_data()->fingerprint() == fingerprint && restored.engine().dump() == saved,
                    "compact base and the three visits in the log reopen together");
        }
        {
            World world(config, World::Open::play);
            world.advance();
            const auto enabled = world.reload(server::pack_names(config.packs), world.next_ticket());
            require(enabled.has_value(), enabled ? "" : enabled.error());
            saved = world.engine().dump();
            require(saved.schedule.count("minecraft:load", true), "stop before the first new tick");
        }
        World reopened(config, World::Open::existing);
        require(reopened.loaded_data()->fingerprint() != fingerprint && reopened.engine().dump() == saved,
                "selection and due load survive a stop without an intervening tick");
    }
}

CIRCUIT_TEST("pack reload retains flat trees and density layers across a gameplay tag change") {
    for (auto version : releases) for (bool trees : {false, true}) {
        DensityPack pack, home;
        if (trees) pack.forest();
        pack.save();
        auto config = generated(version, home, pack, trees ? R"(level-type=minecraft:flat
generator-settings={"biome":"minecraft:plains","lakes":false,"features":true,"layers":[{"block":"minecraft:dirt","height":80}],"structure_overrides":[]}
)" : "level-type=lab:hollow\n");
        gameplay::WorldDump final;
        {
            World world(config, World::Open::play);
            world.advance();
            pack.files["data/lab/tags/block/play.json"] = R"({"values":["minecraft:dirt"]})";
            pack.save();
            const auto result = world.reload(server::pack_names(config.packs), world.next_ticket());
            require(result.has_value(), result ? "" : result.error());
            const auto& active = *world.loaded_data()->packs;
            require(active.tag("block", "lab:play"), "a new block tag is visible in play");
            runtime::EngineOptions options;
            if (trees) {
                options.flat_layers = {{"minecraft:dirt", 80}};
                options.flat_tree = server::read_flat_tree(active, "minecraft:plains").value();
            } else options.flat_layers = server::read_density_preset(config.bundle(), active, "lab:hollow").value();
            compare_visit(world, config, options, DimensionId::overworld, {3, 4}, 66);
            final = world.engine().dump();
        }
        World restored(config, World::Open::existing);
        require(restored.engine().dump() == final, "the same terrain after replay");
    }
}

CIRCUIT_TEST("pack reload preserves pending jigsaw starts and the compact source identity") {
    for (auto version : releases) {
        DensityPack pack, extra, home;
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        jigsaw::linked(pack, bundle);
        pack.replace(jigsaw::frame, "minecraft:plains", "#lab:sites");
        pack.files["data/lab/tags/worldgen/biome/sites.json"] = R"({"values":["minecraft:plains"]})";
        pack.save();
        auto config = generated(version, home, pack, R"(level-type=minecraft:flat
generate-structures=true
generator-settings={"biome":"minecraft:plains","lakes":false,"features":false,"layers":[{"block":"minecraft:stone","height":128}],"structure_overrides":["lab:frame","lab:beam"]}
)");
        const auto base = server::pack_names(config.packs);
        extra.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")}, {"data/lab/function/run.mcfunction", "time set 246"}};
        extra.save();
        config.packs.packs.push_back(extra.root);
        constexpr ChunkPos origin{2, 1};
        gameplay::WorldDump final;
        {
            World world(config, World::Open::play);
            world.commands().admit(AddTicket{50, {1, 1}, 0, TicketType::unknown, 33}).value();
            world.advance();
            const auto before = world.engine().dump();
            require(before.overworld().pending_structures.contains(origin), "crossing piece has a pending origin");
            extra.files["data/lab/tags/worldgen/biome/sites.json"] = R"({"replace":true,"values":[]})";
            extra.save();
            const auto refused = world.reload(server::pack_names(config.packs), world.next_ticket());
            require(!refused && refused.error().contains("lab:sites") && world.engine().dump() == before,
                    refused ? "accepted a changed structure input" : refused.error());
            const auto ok = world.reload(base, world.next_ticket());
            require(ok.has_value(), ok ? "" : ok.error());
            require(world.engine().dump() == before, "unchanged pending starts and lookup counts");
            runtime::EngineOptions options;
            options.flat_layers = jigsaw::layers;
            options.structure_programs[0] = server::flat_structure_program(bundle, config.seed, *world.loaded_data()->packs,
                jigsaw::plain, 64, jigsaw::sets, jigsaw::layers, world.generator_revision()).value();
            compare_visit(world, config, options, DimensionId::overworld, origin, 51);
            final = world.engine().dump();
            require(!final.overworld().pending_structures.contains(origin), "the retained start finished");
        }
        World reopened(config, World::Open::existing);
        require(reopened.engine().dump() == final, "the log resumed the same start after a compact save");
    }
}

CIRCUIT_TEST("pack reload between survival ticks with the official generator") {
    using Clock = std::chrono::steady_clock;
    for (auto version : releases) {
        const bool modern = std::string_view(version) == "java-1.21.8";
        const auto jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        const auto reports = official_reports(modern ? "CIRCUIT_BIOME_REPORTS_1_21_8" : "CIRCUIT_BIOME_REPORTS_1_21_4");
        if (!jar || !reports) continue;
        DensityPack home, extra;
        extra.files = {{"pack.mcmeta", extra.files.at("pack.mcmeta")}};
        extra.save();
        auto config = app::parse_config("player-rules=survival\nentity-namespace=6514614b-38ea-4024-b27d-e4754881f540\n"
            "seed=20261223\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        config.version = version;
        config.world = home.root / "world";
        config.packs = {jar, {extra.root}, reports};
        gameplay::WorldDump final;
        {
            World world(config, World::Open::play);
            world.commands().admit(AddTicket{41, {}, 0, TicketType::unknown, 33}).value();
            world.advance();
            const auto field = world.biomes();
            require(field && !world.engine().dump().overworld().chunks.empty(), "survival terrain installed");
            const auto measure = [&](const char* name) {
                const auto start = Clock::now();
                auto reading = world.prepare_reload(server::pack_names(config.packs));
                do {
                    world.advance();
                } while (reading.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready);
                auto change = reading.get();
                world.advance();
                const auto last = Clock::now();
                const auto status = change(world.next_ticket(), {});
                change = {};
                const auto switched = Clock::now();
                require(status.has_value(), status ? "" : status.error());
                world.advance();
                const auto first = Clock::now();
                const auto ms = [](auto t) { return std::chrono::duration<double, std::milli>(t).count(); };
                if (std::getenv("CIRCUIT_TEST_TIMES"))
                    std::cout << version << " " << name << " prepare " << ms(last - start) << " ms, switch "
                              << ms(switched - last) << " ms, tick gap " << ms(first - last) << " ms\n";
                require(world.biomes() == field, "the opening terrain was retained");
            };
            measure("unchanged");
            extra.files["data/lab/function/start.mcfunction"] = "time set 321";
            extra.files["data/minecraft/tags/function/load.json"] = R"({"values":["lab:start"]})";
            extra.save();
            measure("load function");
            const auto day = world.engine().globals().day_time;
            require(day >= 321 && day < 324, "new load function on the first tick");
            // Compile independently of the live world's retained program.
            runtime::EngineOptions options;
            options.terrain = server::read_spatial_preset(config.bundle(), *world.loaded_data()->packs, "minecraft:normal",
                config.seed, true, gameplay::ClimateTies::column, true, world.generator_revision()).value();
            for (const auto level : level_order)
                if (const auto* field = options.terrain->select(level))
                    options.structure_programs[static_cast<std::size_t>(level)] = field->structures();
            options.native_plains_habitat = true;
            compare_visit(world, config, options, DimensionId::overworld, {}, 62);
            final = world.engine().dump();
        }
        World restored(config, World::Open::existing);
        require(restored.engine().dump() == final, "survival replays the new load function");
    }
}
} // namespace
} // namespace circuit::test
