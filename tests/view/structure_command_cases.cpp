// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/density_pack.hpp"
#include "../support/structure_fixture.hpp"
#include "../../src/server/functions.hpp"
#include "../../src/view/command_help.hpp"

namespace circuit::test::avatar {
namespace {
namespace fixture = circuit::test::structure_fixture;
WorldDump bridges(const VersionBundle& bundle) {
    constexpr ChunkPos pos{-1, -1}, distant{-12, -12};
    WorldDump world;
    world.next_entity_id = 1;
    world.entity_namespace = ns;
    auto& overworld = world.level(level);
    overworld.chunks.push_back({.pos = pos, .generation = 1});
    overworld.chunks.front().structures = ColumnStructures::read(bundle, level, pos,
        fixture::bytes(fixture::index(pos, true, {pos}))).value();
    overworld.pending_structures[distant] = PendingStructureColumn::read(bundle, level, distant,
        fixture::bytes(fixture::unfinished(bundle, distant))).value();
    return world;
}

CIRCUIT_TEST("structure search resolves starts, tags and scores without generating a referenced column") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto world = bridges(bundle);
        Host h(version, portal_rules, &world);
        DensityPack pack;
        pack.files["data/lab/worldgen/structure/bridge.json"] = "{}";
        pack.files["data/lab/tags/worldgen/structure/bridges.json"] = R"({"values":["lab:bridge"]})";
        pack.save();
        const auto packs = data::DataPacks::load(bundle, {{}, {pack.root}}, {}).value();
        const server::Functions functions;
        server::Scoreboard board;
        require(board.create("S").has_value(), "score destination");
        const std::array online{server::CommandPlayer{{1, 1}, "Alice", {3.5, 64, 7.5}, 1}};
        const std::map<std::string, std::int32_t> rules;
        server::CommandSource source{{3, 64, 7}, bundle, {}, rules, *h.engine, 0, 1, false, level,
                                     &board, {true, "Alice", online}};
        source.packs = &packs;
        server::CommandSource::ItemError error;
        source.item_error = &error;
        server::StructureAnswer answer;
        const auto before = h.engine->dump();
        const auto store = [&](std::string name) {
            return functions.execute("execute store result score n S store success score ok S run locate structure " +
                                     name, source, h.queue);
        };
        const auto scores = [&](int distance, int ok) {
            auto next = board;
            for (const auto& command : h.queue.drain()) (void)next.apply(contracts::get<ScoreMutation>(command.body));
            require(next.get({"n", "S"}) == distance && next.get({"ok", "S"}) == ok,
                    "store result uses floored horizontal distance and a separate success bit");
        };
        require(!store("lab:bridge") && !h.queue.size(), "nested execute cannot bypass a missing menu");
        source.answer_structure = [&](const auto& value) { answer = value; return true; };
        require(store("#lab:bridges") && answer.label == "#lab:bridges (lab:bridge)" &&
                answer.coordinates == BlockPos{-16, 0, -16} && answer.distance == 29, "nearest start");
        scores(29, 1);
        require(store("lab:empty") && error.key == "commands.locate.structure.not_found", "known invalid start");
        scores(0, 0);
        require(store("lab:missing") && error.key == "commands.locate.structure.invalid", "missing registry entry");
        scores(0, 0);
        source.origin = {-192, 276, -192};
        require(store("lab:bridge") && answer.distance == 0, "unfinished column start, same horizontal origin");
        scores(0, 1);
        source.moving = true;
        require(!store("lab:bridge") && !h.queue.size(), "refuse unsettled coordinates");
        source.moving = false;
        source.sender.allowed = false;
        require(!store("lab:bridge") && !h.queue.size(), "no unauthorized admission");
        source.sender.allowed = true;
        source.answer_structure = [](const auto&) { return false; };
        require(!store("lab:bridge") && !h.queue.size(), "response quota failure never stages score writes");
        require(h.engine->dump() == before, "no generation, visit count change or ticket");
    }
}

CIRCUIT_TEST("structure replies use each protocol's clickable horizontal destination") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto world = bridges(bundle);
        const auto help = view::operator_menu(bundle, 2, true, false, {.locate = true}).help;
        require(view::locate_commands(*help) &&
                !view::locate_commands(*view::operator_menu(bundle, 2, true).help), "separate opt-in menu");
        Host h(version, portal_rules, &world, 1, true, {}, false, 2, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, help);
        h.join();
        h.tick();
        h.selected({});
        h.command("locate structure lab:bridge");
        h.tick();
        auto frames = h.selected({h.packet("system_chat")});
        require(frames.size() == 1, "one private structure result");
        auto packet = protocol::open_packet(frames.front()).value();
        const auto root = protocol::nbt::read_network(packet.fields).value();
        require(!packet.fields.boolean().value() && !packet.fields.remaining() &&
                root.find("translate") && root.find("translate")->text() == "commands.locate.structure.success" &&
                root.find("with") && root.find("with")->items().size() == 3, "translated message");
        const auto& link = root.find("with")->items()[1];
        const auto modern = bundle.protocol == 772;
        const auto* click = link.find(modern ? "click_event" : "clickEvent");
        const auto* value = click ? click->find(modern ? "command" : "value") : nullptr;
        require(value && value->text() == "/tp @s -16 ~ -16" &&
                link.find(modern ? "hover_event" : "hoverEvent"), "protocol-specific click and hover");
    }
}
} // namespace
} // namespace circuit::test::avatar
