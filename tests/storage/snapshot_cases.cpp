// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <future>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;

CIRCUIT_TEST("the v15 snapshot keeps the closed tick's structures, darkness and forced tickets") {
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{61, 59};
        initial.next_entity_id = 1;
        initial.day_time = 6000;
        initial.darkness = 7;
        circuit::contracts::editor::Template cell;
        cell.size = {1, 1, 1};
        cell.author = "?";
        cell.palettes = {{blocks::stone().raw()}};
        cell.cells = {{0, 0, 0, 0}};
        require(initial.templates.store("lab:cut", std::make_shared<const decltype(cell)>(cell)), "template");
        auto engine = runtime::server_engine_factory()(bundle, 7, {}, &initial);
        auto dark = runtime::snapshot(*engine);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 0)}));
        const auto cut = engine->dump();
        require(!cut.tickets.empty() && cut.templates.find("lab:cut"), "saved structure and ticket");
        auto saved = runtime::snapshot(*engine);
        engine->advance(admit({RemoveTicket{1}}));
        engine.reset();
        require(dark().darkness == 7, "darkness is part of the captured header");
        const auto encode = [&](WorldDump state) {
            return storage::encode_checkpoint({id, std::string(portal_rules), 7, std::move(state), {}});
        };
        require(encode(saved()) == encode(cut), "the synchronous and deferred v15 states are identical");
    }
}

CIRCUIT_TEST("a snapshot owns every editable heart, hive and statistics group before publication") {
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{61, 59};
        initial.next_entity_id = 1;
        auto& level = initial.level(DimensionId::overworld);
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded, 34, 34});
        const auto add = [&](BlockPos pos, std::string_view name) -> BlockEntity& {
            const auto block = registry::find_block(bundle.schema.content_release, name).value();
            level.blocks.emplace_back(pos, BlockState::registered(registry::block(block).default_state).raw());
            auto& be = level.block_entities.emplace_back(pos, BlockEntity{}).second;
            be.kind = BlockType::other;
            be.order = level.next_block_entity_order++;
            return be;
        };
        add({0, 64, 0}, "creaking_heart").heart.edit().check = 3;
        add({1, 64, 0}, "beehive").hive.edit().bees.emplace_back().ticks = 7;
        auto& player = initial.players.emplace_back();
        player.player = {4, 2};
        require(player.statistics.set(bundle.protocol, StatisticKind::custom, "minecraft:deaths", 0) &&
                player.statistics.set(bundle.protocol, StatisticKind::mined, "minecraft:stone", 11), "two categories");
        auto engine = runtime::server_engine_factory()(bundle, 7, {}, &initial);
        const auto live = engine->dump();
        const auto saved = std::async(std::launch::async, runtime::snapshot(*engine)).get();
        require(live == saved && saved.players.size() == 1 && saved.overworld().block_entities.size() == 2,
                "identical records including an explicit zero");
        const auto& a = live.overworld().block_entities;
        const auto& b = saved.overworld().block_entities;
        require(&*a[0].second.heart != &*b[0].second.heart && &*a[1].second.hive != &*b[1].second.hive,
                "independent block entities");
        for (const auto kind : {StatisticKind::custom, StatisticKind::mined})
            require(&live.players.front().statistics.group(kind) != &saved.players.front().statistics.group(kind),
                    "independent category");
    }
}

CIRCUIT_TEST("a packed snapshot outlives the world and expands to the oracle's bytes") {
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        auto engine = runtime::strict_engine_factory()(bundle, 7, options, nullptr);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, options, nullptr);
        Admissions admit;
        const auto advance = [&](std::vector<CommandBody> commands) {
            const auto input = admit(std::move(commands));
            engine->advance(input);
            oracle->advance(input);
        };
        advance({ticket(1, {}, 1)});
        advance({place({0, -1, 0}, blocks::air()), place({-1, 4, -1}, blocks::stone()),
                 place({2, 0, 3}, blocks::hopper())});
        const auto encode = [&](WorldDump state) {
            return storage::encode_checkpoint({id, std::string(bundle.rules->id), 7, std::move(state), {}});
        };
        const auto before = encode(oracle->dump());
        auto saved = runtime::snapshot(*engine);
        auto concurrent = std::async(std::launch::async, runtime::snapshot(*engine));
        advance({place({-1, 4, -1}, blocks::air()), place({2, 0, 3}, blocks::stone()), RemoveTicket{1}});
        require(encode(engine->dump()) == encode(oracle->dump()), "taking a snapshot changes no turn");
        engine.reset();
        require(encode(saved()) == before && encode(concurrent.get()) == before, "the complete closed tick");
    }
}
} // namespace
