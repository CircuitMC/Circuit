// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/protocol/nbt.hpp>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <zlib.h>

namespace circuit::test::avatar {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace fs = std::filesystem;

// The declared extent can extend far beyond the last written cell.
struct StructurePack {
    fs::path root;

    StructurePack() {
        auto path = (fs::temp_directory_path() / "circuit-template-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "temporary external pack");
        root = path;
        save("pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})");
    }
    ~StructurePack() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    void save(const fs::path& path, std::string_view text) const {
        fs::create_directories((root / path).parent_path());
        std::ofstream out(root / path, std::ios::binary);
        out << text;
        out.close();
        require(out.good(), "write pack resource");
    }
    void program(std::string_view name, std::string_view text) const {
        save(std::format("data/probe/function/{}.mcfunction", name), text);
    }
    void model(const VersionBundle& bundle, std::string_view name, int width = 4, bool sparse = false) const {
        const auto position = [](int x, int y, int z) {
            auto list = Tag::list(TagType::int_);
            for (int n : {x,y,z}) list.push(Tag::int_(n));
            return list;
        };
        auto shape = Tag::compound();
        shape.set("DataVersion", Tag::int_(bundle.data_version));
        shape.set("size", position(width, 2, 3));
        auto& palette = shape.set("palette", Tag::list(TagType::compound));
        for (auto id : {"stone", "air", "oak_log", "structure_void"}) {
            auto state = Tag::compound();
            state.set("Name", Tag::string(std::string("minecraft:") + id));
            if (std::string_view(id) == "oak_log")
                state.set("Properties", Tag::compound()).set("axis", Tag::string("x"));
            palette.push(std::move(state));
        }
        auto& cells = shape.set("blocks", Tag::list(TagType::compound));
        const auto put = [&](int x, int y, int z, int state) {
            auto cell = Tag::compound();
            cell.set("pos", position(x, y, z));
            cell.set("state", Tag::int_(state));
            cells.push(std::move(cell));
        };
        put(0, 0, 0, 0);
        if (!sparse) {
            put(1, 0, 0, 1);
            put(3, 0, 0, 3);
            put(3, 1, 2, 2);
        }
        shape.set("entities", Tag::list(TagType::compound));
        protocol::Writer writer;
        protocol::nbt::write_named(writer, "", shape);
        const auto raw = writer.take();
        const auto file = root / std::format("data/probe/structure/{}.nbt", name);
        fs::create_directories(file.parent_path());
        auto* gzip = gzopen(file.c_str(), "wb");
        require(gzip != nullptr, "open template fixture");
        const int bytes = gzwrite(gzip, raw.data(), static_cast<unsigned>(raw.size()));
        require(gzclose(gzip) == Z_OK && std::cmp_equal(bytes, raw.size()), "write complete template");
    }
    std::shared_ptr<const server::ServerData> load(const VersionBundle& bundle) const {
        auto result = server::load_server_data(bundle, {{}, {root}});
        require(result.has_value(), result ? "" : result.error());
        return std::make_shared<const server::ServerData>(std::move(*result));
    }
};

CIRCUIT_TEST("local template admission crosses negative seams and keeps explicit air separate from template gaps") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        StructurePack pack;
        pack.model(bundle, "sub/seam");
        const auto data = pack.load(bundle);
        const auto command = "place template probe:sub/seam -16 3 -16 clockwise_90 front_back 1.0 -8";
        Host h(version, player_rules, nullptr, 1, true, data);
        h.join();
        h.tick();
        h.tick({place({-16,3,-17}, blocks::glass()), place({-16,3,-18}, blocks::glass()), place({-16,3,-19}, blocks::glass())});
        const auto chat = h.packet("system_chat");
        h.selected({});
        const auto first = h.queue.next_admission();
        h.command(command);
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto rows = h.queue.drain();
        require(rows.size() == 3 && h.selected({chat}) == std::vector<Bytes>{h.wire.system_chat(
                    protocol::nbt::colored_text("Queued 3 block writes.", "gray"))}, "one admission and one response");
        const std::array axis{registry::Property{"axis", "z"}};
        const auto oak = registry::find_block(bundle.schema.content_release, "minecraft:oak_log").value();
        const auto log = BlockState::registered(registry::state_of(oak, axis).value());
        constexpr std::array<BlockPos, 3> positions{{{-16,3,-16}, {-16,3,-17}, {-18,4,-19}}};
        const std::array values{blocks::stone(), blocks::air(), log};
        for (std::size_t i = 0; i < rows.size(); ++i) {
            require(rows[i].admission == first+i && rows[i].dimension == level &&
                    contracts::get<SetBlock>(rows[i].body) == SetBlock{positions[i], values[i].raw(), {}, true},
                    "admissions follow source order after the full transform");
        }
        h.sessions.prepare_tick(*h.engine);
        h.engine->advance(rows);
        h.sessions.publish(*h.engine, h.out);
        for (std::size_t i = 0; i < positions.size(); ++i)
            require(h.engine->block(level, positions[i]) == values[i], "normal gameplay applies each admitted state");
        require(h.engine->block(level, {-16,3,-18}) == blocks::glass() &&
                h.engine->block(level, {-16,3,-19}) == blocks::glass(), "omitted and structure void cells are untouched");

        Host closed(version, player_rules, nullptr, 1, false, data);
        closed.join();
        closed.tick();
        closed.selected({});
        const auto id = closed.queue.next_admission();
        closed.command(command);
        closed.command("execute positioned 1 3 1 run place template probe:sub/seam");
        closed.sessions.process(closed.network, closed.out, *closed.engine);
        closed.out.flush();
        require(!closed.queue.size() && closed.queue.next_admission() == id && closed.selected({chat}).empty(),
                "no bypass through the local command or execute paths");
    }
}

CIRCUIT_TEST("template function placement stages clocks and rejects late unloaded, stale and oversized tails") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        StructurePack pack;
        pack.model(bundle, "seam");
        pack.model(bundle, "sparse", 48, true);
        pack.program("inner", "setblock ~ ~ ~ glass\nplace template probe:seam ~ ~ ~\nsetblock ~1 ~ ~ stone");
        pack.program("outer", "time set day\nexecute positioned 2 3 2 run function probe:inner");
        pack.program("late", "function probe:outer\nplace template probe:sparse 15 1 1");
        pack.program("stale", "place template probe:seam 1 2 3\nexecute if block 1 2 3 air run time set noon");
        pack.program("many", "fill 0 1 0 31 32 31 stone\nplace template probe:seam 1 1 1");
        const auto data = pack.load(bundle);
        Host h(version, player_rules);
        h.engine->advance({{1, AddTicket{1, {}, 0, TicketType::unknown, 33}}});
        require(h.engine->block(level, {15,1,1}).has_value() && !h.engine->block(level, {62,1,1}),
                "loaded first cell and unavailable far column");
        CommandQueue queue(6, 2);
        const auto run = [&](std::string_view text, std::int32_t budget = 32768, std::int32_t steps = 4096) {
            const std::map<std::string, std::int32_t> rules{
                {"commandModificationBlockLimit", budget}, {"maxCommandChainLength", steps}};
            return data->functions.execute(text, {{1,1,1}, bundle, data->fingerprint(), rules, *h.engine, 0, 2}, queue);
        };
        const auto sparse = run("function probe:late");
        require(!sparse && sparse.error().contains("loaded") && !run("function probe:stale") &&
                !run("function probe:many") && !run("function probe:outer", 2) && !run("function probe:outer", 3, 6),
                "failed checks never expose a partial function");
        queue = CommandQueue(5, 2);
        const auto full = run("function probe:outer");
        require(!full && full.error().contains("queue") && queue.next_admission() == 2 && !queue.size(),
                "a rejected final write preserves admission and clock state");
        queue = CommandQueue(6, 2);
        // Two calls, one modifier and four lines.
        const auto ok = run("function probe:outer", 3, 7);
        require(ok && ok->steps == 5 && ok->writes == 5 && ok->admissions == 6 && ok->clocks.size() == 1 &&
                ok->clocks.front().admission == 2, (ok ? std::format("{} steps {} writes {} admissions: ", ok->steps, ok->writes, ok->admissions) : "refused: " + ok.error() + " ") + "nested template uses one plan at the exact limits");
        const auto rows = queue.drain();
        require(rows.size() == 6 && contracts::get<SetDayTime>(rows.front().body).time == 1000 &&
                contracts::get<SetBlock>(rows[1].body).pos == BlockPos{2,3,2} &&
                contracts::get<SetBlock>(rows[2].body).pos == BlockPos{2,3,2} &&
                contracts::get<SetBlock>(rows[3].body).pos == BlockPos{3,3,2} &&
                contracts::get<SetBlock>(rows[5].body).pos == BlockPos{3,3,2}, "the clock and repeated cells retain their order");
        require(!run("place template probe:seam"), "a drained unpublished snapshot cannot certify loaded columns");
    }
}

CIRCUIT_TEST("place template validates names, versions and deterministic arguments before any guard may skip it") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto& other = **BundleRegistry::select_for_replay(bundle.protocol == 769 ? "java-1.21.8" : "java-1.21.4", player_rules);
        StructurePack pack;
        pack.model(bundle, "seam");
        pack.model(other, "wrong");
        pack.save("data/probe/structure/bad.nbt", "not gzip");
        pack.program("bad", "setblock 1 2 3 stone\nexecute unless dimension overworld run place template probe:wrong");
        const auto data = pack.load(bundle);
        require(!data->functions.size() && data->functions.notes().size() == 3,
                "bad models disable only their own callers");
        Host h(version, player_rules);
        h.engine->advance({{1, AddTicket{1, {}, 0, TicketType::unknown, 33}}});
        const std::map<std::string, std::int32_t> rules;
        CommandQueue queue(3, 2);
        const auto run = [&](std::string_view text, bool moving = false) {
            return data->functions.execute(text, {{1,1,1}, bundle, data->fingerprint(), rules, *h.engine, 0, 2, moving}, queue);
        };
        for (auto text : {"place template", "place template probe:../seam", "place template probe:missing",
                          "place template probe:wrong", "place template probe:bad", "place template probe:seam 1 2",
                          "place template probe:seam ~ 2 ~1 clockwise_180", "place template probe:seam 1 2 3 none up_down",
                          "place template probe:seam 1 2 3 none none 0.99999999999999999",
                          "place template probe:seam 1 2 3 none none 1 9223372036854775808",
                          "place template probe:seam 1 2 3 none none 1 3 strict",
                          "place template probe:seam ~2147483647 2 3", "place template probe:seam 0 319 0",
                          "execute unless dimension overworld run place template probe:bad", "function probe:bad"})
            require(!run(text) && !queue.size() && queue.next_admission() == 2, text);
        require(!data->functions.execute("place template probe:seam", {{}, other, data->fingerprint(), rules, *h.engine, 0, 2}, queue) &&
                !data->functions.execute("place template probe:seam", {{}, bundle, "wrong", rules, *h.engine, 0, 2}, queue),
                "never reuse a compiled model across versions or changed packs");
        const auto skipped = run("execute unless dimension overworld run place template probe:seam");
        require(skipped && skipped->skipped == 1 && !run("place template probe:seam", true) &&
                !queue.size() && queue.next_admission() == 2, "implicit relative coordinates wait for confirmed movement");
        const auto result = run("execute positioned 7 3 7 if loaded ~ ~ ~ run place template probe:seam ~ ~ ~ 180 left_right", true);
        require(result && result->writes == 3 && contracts::get<SetBlock>(queue.drain().back().body).pos == BlockPos{4,4,9},
                "explicit position fixes the frame before a half turn");
    }
}

CIRCUIT_TEST("local template anchors preserve the branch frame and reject a missing far column before writing") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        StructurePack pack;
        pack.model(bundle, "seam");
        pack.program("stamp", "place template probe:seam ^ ^2 ^3");
        pack.program("bad", "setblock 2 3 4 glass\nplace template probe:seam ^ ^ ^15");
        pack.program("mixed", "setblock 2 3 4 glass\nplace template probe:seam ^ ~ ^1");
        const auto data = pack.load(bundle);
        Host h(version, portal_rules);
        h.engine->advance({{1, AddTicket{1, {}, 0, TicketType::unknown, 33}}});
        const std::map<std::string, std::int32_t> rules;
        const std::array online{server::CommandPlayer{{1, 1}, "alice", {4.5, 2, .5}, 1}};
        const auto tag = data->fingerprint();
        const server::CommandSource source{{4, 2, 0}, bundle, tag, rules, *h.engine, 0, 2, false, level,
                                           nullptr, {true, "alice", online}};
        CommandQueue queue(6, 2);
        const auto run = [&](std::string_view text) { return data->functions.execute(text, source, queue); };
        require(!run("function probe:mixed") && !run("function probe:bad") &&
                !queue.size() && queue.next_admission() == 2, "a template cannot leak earlier writes");
        require(run("execute rotated 90 0 anchored eyes run function probe:stamp").value().writes == 3,
                "inherited heading and eyes");
        const auto rows = queue.drain();
        require(contracts::get<SetBlock>(rows.at(0).body).pos == BlockPos{1, 5, 0} &&
                contracts::get<SetBlock>(rows.at(2).body).pos == BlockPos{4, 6, 2},
                "rotation positions the origin but does not rotate the template");
    }
}
} // namespace
} // namespace circuit::test::avatar
