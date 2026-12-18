// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "../support/check.hpp"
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
} // namespace
