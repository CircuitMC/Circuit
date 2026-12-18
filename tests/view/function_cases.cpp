// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../app/world.hpp"
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>

namespace circuit::test::avatar {
namespace {
namespace fs = std::filesystem;

struct FunctionPack {
    fs::path root, pack;

    FunctionPack() {
        auto path = (fs::temp_directory_path() / "circuit-functions-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "create the temporary pack");
        root = path;
        pack = root / "plain";
        write("pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})");
    }
    ~FunctionPack() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    void write(const fs::path& file, std::string_view text) const {
        fs::create_directories((pack / file).parent_path());
        std::ofstream out(pack / file, std::ios::binary);
        out << text;
        out.close();
        require(out.good(), "write a temporary resource");
    }
    void add(std::string_view name, std::string_view body) const {
        write(std::format("data/probe/function/{}.mcfunction", name), body);
    }
    std::shared_ptr<const server::ServerData> load(const char* version, std::string_view rules = player_rules) const {
        const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
        auto result = server::load_server_data(bundle, {{}, {pack}});
        require(result.has_value(), result ? "" : result.error());
        return std::make_shared<const server::ServerData>(std::move(*result));
    }
};

CIRCUIT_TEST("score predicates in tagged functions share the caller and preserve all-or-nothing admission") {
    FunctionPack pack;
    pack.add("nested", "execute positioned 3 4 5 if score @s S matches 5.. unless score #n S >= @s S run setblock ~ ~ ~ glass\n");
    pack.add("root", "execute if score ALICE S = @s S run function probe:nested\n"
                     "execute if score #none S matches 0 run setblock 1 1 1 stone\n");
    pack.add("broken", "setblock 8 8 8 stone\nexecute unless score @s missing matches 0 run time set night\n");
    pack.add("bad", "setblock 8 8 8 glass\nexecute if score @s S matches ..\n");
    pack.write("data/probe/tags/function/chain.json", R"({"values":["probe:root"]})");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto data = pack.load(version, portal_rules);
        require(data->functions.size() == 3 && data->functions.tag_count() == 1, "malformed range rejected at load");
        require(!pack.load(version)->functions.size(), "earlier rule sets reject the new instructions");
        Host h(version, portal_rules, nullptr, 1, true, data);
        h.join();
        h.tick();
        h.command("scoreboard objectives add S dummy");
        h.command("scoreboard players set @s S 5");
        h.command("scoreboard players set #n S -2");
        h.command("function #probe:chain");
        h.tick();
        require(h.engine->block(level, {3, 4, 5}) == blocks::air(), "pending score writes cannot expose an old board");
        const auto first = h.queue.next_admission();
        h.command("function probe:broken");
        h.command("function probe:bad");
        h.sessions.process(h.network, h.out, *h.engine);
        require(!h.queue.size() && h.queue.next_admission() == first, "even a late lookup error reserves no write");
        h.command("function #probe:chain");
        h.tick();
        require(h.engine->block(level, {3, 4, 5}) == blocks::glass() && h.engine->block(level, {1, 1, 1}) == blocks::air() &&
                h.engine->block(level, {8, 8, 8}) == blocks::air(), "resolved identity, inherited context and absent scores");
    }
}

CIRCUIT_TEST("nested score functions plan conditions in command order and publish no speculative scores") {
    FunctionPack pack;
    pack.add("first", "scoreboard objectives add S dummy {\"text\":\"two  words\"}\n"
                      "scoreboard players set @s S 5\n"
                      "execute if score ALICE S matches 5 run scoreboard players add @s S 4\n");
    pack.add("second", "execute unless score @s S matches 9 run setblock 5 3 2 stone\n"
                       "scoreboard players operation X S /= Y S\n"
                       "execute if score X S = Y S run setblock 1 3 2 glass\n"
                       "execute if score @s S matches 9 run scoreboard objectives setdisplay sidebar S\n");
    pack.write("data/probe/tags/function/stage.json", R"({"values":["probe:first","probe:second"]})");
    pack.add("start", "function #probe:stage\n");
    pack.add("bad", "scoreboard players set @s S 42\nexecute unless score X missing matches 3 run time set day\n");
    pack.add("query", "scoreboard players set @s S 42\nscoreboard players get @s S\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(data->functions.size() == 4 && data->functions.tag_count() == 1, "read-only leaf disabled at load");
        Host h(version, portal_rules, nullptr, 1, true, data);
        h.join();
        h.tick();
        h.selected({});
        const auto first = h.queue.next_admission();
        h.command("function probe:start");
        h.command("scoreboard players get @s S");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto chat = h.packet("system_chat");
        const auto delivered = h.selected({chat, h.packet("set_score"), h.packet("set_objective")});
        require(h.queue.size() == 6 && h.queue.next_admission() == first + 6 &&
                h.engine->score_snapshot().empty() && delivered == std::vector<Bytes>{h.wire.system_chat(
                    protocol::nbt::colored_text("Function probe:start queued 6 changes and skipped 1 conditions.", "gray"))},
                "only the admission summary is visible");
        h.tick();
        const auto board = Scoreboard::restore(h.engine->score_snapshot().image()).value();
        require(board.get({"Alice", "S"}) == 9 && board.get({"X", "S"}) == 0 && board.get({"Y", "S"}) == 0 &&
                board.objectives().at("S").display == "two  words" && h.engine->block(level, {5, 3, 2}) == blocks::air() &&
                h.engine->block(level, {1, 3, 2}) == blocks::glass(), "the engine follows the plan including failed division");
        auto result = server::ScoreWire(h.bundle.protocol).snapshot(board);
        result.push_back(h.wire.system_chat(protocol::nbt::text("Alice has 9 [S]")));
        require(h.selected({chat, h.packet("set_objective"), h.packet("set_display_objective"), h.packet("set_score")}) ==
                result, "one display, no per-line replies, then the dependent query");
        h.command("function probe:bad");
        h.command("function probe:query");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(!h.queue.size() && h.selected({chat}).size() == 2 && board.image() == h.engine->score_snapshot().image(),
                "a late lookup failure discards the entire preview");
        h.command("execute if score @s S matches 9 run scoreboard players operation Alice S %= X S");
        h.command("scoreboard players get @s S");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(h.queue.size() == 1 && h.selected({chat}).empty(), "defer the direct scoreboard result");
        h.tick();
        require(h.selected({chat}) == std::vector<Bytes>{
                    h.wire.system_chat(protocol::nbt::colored_text("Cannot divide by zero", "red")),
                    h.wire.system_chat(protocol::nbt::text("Alice has 9 [S]"))}, "failure and read stay ordered");
    }
}

CIRCUIT_TEST("a nested scoreboard batch reserves space for every write or leaves the queue intact") {
    FunctionPack pack;
    pack.add("pair", "scoreboard objectives add A dummy\nscoreboard players set Alice A 1\n");
    pack.add("mixed", "setblock 1 2 3 stone\nfunction probe:pair\ntime set night\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        Host h(version, portal_rules);
        const std::map<std::string, std::int32_t> rules;
        server::Scoreboard board;
        const std::string fingerprint = data->fingerprint();
        server::CommandSource source{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                     &board, {true, "Alice"}};
        const auto run = [&](CommandQueue& queue) {
            return data->functions.execute("function probe:mixed", source, queue);
        };
        CommandQueue small(4, 11);
        small.admit(PlayerSneak{player}).value();
        require(!run(small) && small.next_admission() == 12 && small.size() == 1, "one slot short");
        CommandQueue limit(4, INT64_MAX - 3);
        require(!run(limit) && !limit.size() && limit.next_admission() == INT64_MAX - 3, "counter exhaustion");
        CommandQueue enough(4, 11);
        source.score_reply_available = false;
        require(!run(enough) && !enough.size() && enough.next_admission() == 11, "no room for completion");
        source.score_reply_available = true;
        const auto report = run(enough);
        require(report && report->admissions == 4 && report->last_score == 13 && report->clocks.size() == 1 &&
                report->clocks[0].admission == 14 && board.image() == Scoreboard::Image{}, "exact fit and immutable input");
    }
}

CIRCUIT_TEST("frozen functions release dependent score reads at their own final mutation without duplicate replies") {
    FunctionPack pack;
    pack.add("batch", "scoreboard objectives add S dummy\nscoreboard players add @s S 4\nscoreboard players add @s S 2\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto data = pack.load(version, portal_rules);
        Host h(version, portal_rules, nullptr, 1, true, data);
        h.join();
        h.tick();
        const auto chat = h.packet("system_chat");
        h.selected({});
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto before = h.engine->dump();
        const auto baseline = runtime::strict_engine_factory()(h.bundle, 7, {}, &before);
        for (int i = 0; i < 2; ++i) {
            h.command("function probe:batch");
            h.command("scoreboard players get @s S");
        }
        h.sessions.process(h.network, h.out, *baseline);
        h.out.flush();
        const auto queued = h.wire.system_chat(protocol::nbt::colored_text(
                "Function probe:batch queued 3 changes and skipped 0 conditions.", "gray"));
        require(h.selected({chat}) == std::vector<Bytes>{queued, queued}, "summaries describe only queued work");
        auto pending = h.queue.drain();
        require(pending.size() == 6 && h.engine->score_snapshot().empty(), "no early materialization");
        const auto receipt = h.engine->apply_command_prefix(pending);
        require(receipt.scores.size() == 6 &&
                receipt.scores[3].result == std::unexpected(ScoreError::duplicate_objective),
                "the second invocation still executes after its duplicate objective");
        h.command("execute if score @s S matches 12 run setblock 3 4 5 stone");
        h.sessions.process(h.network, h.out, *baseline);
        h.out.flush();
        require(h.queue.size() == 0 && h.selected({chat}) == std::vector<Bytes>{h.wire.system_chat(
                    protocol::nbt::colored_text("Score writes are pending. Retry after publication.", "red"))},
                "an empty queue cannot hide an unpublished score");
        h.sessions.commit_prefix(pending, receipt);
        h.sessions.publish(*baseline, h.out);
        h.out.flush();
        require(h.engine->time() == before.time &&
                h.selected({chat}) == std::vector<Bytes>{h.wire.system_chat(protocol::nbt::text("Alice has 6 [S]")),
                                                        h.wire.system_chat(protocol::nbt::text("Alice has 12 [S]"))},
                "two independent reads on the frozen clock");
        h.command("execute if score @s S matches 12");
        h.sessions.process(h.network, h.out, *baseline);
        h.sessions.publish(*baseline, h.out);
        h.out.flush();
        require(h.selected({chat}) == std::vector<Bytes>{h.wire.system_chat(protocol::nbt::colored_text("Test passed", "gray"))},
                "published scores are visible even though the world reader is still frozen");
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.selected({chat}).empty() && h.engine->score_updates().size() == 6, "no duplicate on close");
    }
}

CIRCUIT_TEST("local functions expand in caller order and reuse the placement command path") {
    FunctionPack pack;
    pack.add("entry", "  # header\r\n\nsetblock ~1 3 2 stone\r\nfunction probe:dir/child\n"
                      "function probe:dir/child\nfunction tail");
    pack.add("dir/child", "fill ~2 2 ~3 ~ 2 ~3 stone\n");
    pack.write("data/minecraft/function/tail.mcfunction", "setblock 1 3 2 air");
    pack.add("short", "setblock 5 3 2 piston[facing=up]");
    pack.add("version", "setblock 6 3 2 dried_ghast");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) {
            const auto data = pack.load(version, rules);
            Host h(version, rules, nullptr, 1, true, data);
            h.join();
            h.tick();
            const auto chat = h.packet("system_chat");
            h.selected({chat});
            h.command("gamerule maxCommandChainLength 1");
            h.command("function probe:entry");
            h.command("gamerule maxCommandChainLength 65536");
            h.tick();
            require(h.engine->block(level, {0, 2, 3}) == blocks::air(),
                    "an earlier rule change in the same input batch limits the whole chain");
            h.selected({chat});
            const auto first = h.queue.next_admission();
            h.command("function probe:entry");
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const auto admitted = h.queue.drain();
            const auto feedback = h.selected({chat});
            require(feedback == std::vector<Bytes>{h.wire.system_chat(protocol::nbt::colored_text(
                        "Queued 8 block writes for function probe:entry.", "gray"))}, "one admission response");
            require(admitted.size() == 8, "two calls to the same child and one default-namespace tail");
            const auto check = [&](std::size_t index, BlockPos pos, BlockState block) {
                const auto& write = admitted.at(index);
                require(write.admission == first + index && write.dimension == level &&
                        std::get<SetBlock>(write.body) == SetBlock{pos, block.raw(), {}, rules == player_rules},
                        "preserve each write, including repeated positions and the rules-specific history tag");
            };
            check(0, {1, 3, 2}, blocks::stone());
            for (int i = 0; i != 6; ++i) check(i + 1, {i % 3, 2, 3}, blocks::stone());
            check(7, {1, 3, 2}, blocks::air());

            h.command("function probe:entry");
            h.tick();
            require(h.engine->block(level, {1, 3, 2}) == blocks::air() &&
                    h.engine->block(level, {0, 2, 3}) == blocks::stone() &&
                    h.engine->block(level, {2, 2, 3}) == blocks::stone(), "normal tick applies the admitted chain");
            h.command("function probe:short");
            h.command("function probe:version");
            h.sessions.process(h.network, h.out, *h.engine);
            const auto selected = h.queue.drain();
            require(selected.size() == static_cast<std::size_t>(rules == player_rules) + (h.bundle.protocol == 772),
                    "the selected release and command grammar apply at load time");
            if (rules == player_rules)
                require(std::get<SetBlock>(selected.front().body).state == blocks::piston(Direction::up).raw(),
                        "ordinary omitted-property completion");
        }
    }
}

CIRCUIT_TEST("function loading isolates bad dependencies and refuses invalid calls before admission") {
    FunctionPack pack;
    pack.add("good", "setblock 0 1 3 stone");
    pack.add("bad", "function probe:good\nsay not supported");
    pack.add("caller", "function probe:good\nfunction probe:bad");
    pack.add("unknown", "function probe:good\nfunction probe:no_such_child");
    pack.add("macro", "$setblock $(pos) stone");
    pack.add("slash", "/setblock 0 1 3 stone");
    pack.add("invalid", "setblock 0 1 3 piston[unknown=false]");
    pack.add("wide", "fill 0 0 0 32768 0 0 stone");
    pack.add("out", "setblock 0 320 3 stone");
    pack.add("loop", "function probe:other");
    pack.add("other", "function probe:loop");
    pack.add("recur", "function probe:good\nfunction probe:loop");
    pack.add("not_utf8", std::string("# ") + static_cast<char>(0xff));
    pack.add("zero", std::string(1, '\0'));
    pack.add("long", std::string(1025, '#'));
    pack.add("empty", "  # allowed\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        const auto report = server::describe(*data);
        require(data->functions.size() == 2 && report.contains("functions available: 2") &&
                report.contains("function probe:bad disabled (line 2") && report.contains("recursive function chain"),
                "load reports failures and leaves independent programs available");
        Host h(version, player_rules, nullptr, 1, true, data);
        h.join();
        h.tick();
        const auto chat = h.packet("system_chat");
        h.selected({chat});
        const auto first = h.queue.next_admission();
        for (auto id : {"bad", "caller", "unknown", "macro", "slash", "invalid", "wide", "out", "loop", "other", "recur",
                        "not_utf8", "zero", "long", "missing", "../good", "good with data", "GOOd", ""}) {
            h.command(std::string("function probe:") + id);
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            require(h.queue.size() == 0 && h.queue.next_admission() == first && h.selected({chat}).size() == 1, id);
        }
        h.command("function probe:empty");
        h.command("function probe:good");
        h.tick();
        require(h.engine->block(level, {0, 1, 3}) == blocks::stone(), "independent sibling remains executable");

        Host denied(version, player_rules, nullptr, 1, false, data);
        denied.join();
        denied.tick();
        const auto previous = denied.queue.next_admission();
        denied.command("function probe:good");
        denied.sessions.process(denied.network, denied.out, *denied.engine);
        require(!denied.queue.size() && denied.queue.next_admission() == previous, "local commands disabled");
    }
}

CIRCUIT_TEST("function calls bound dependency work, dynamic coordinates, game rules and queue space") {
    FunctionPack pack;
    pack.add("leaf", "setblock 1 3 1 stone");
    pack.add("pair", "function probe:leaf\nfill 0 3 1 ~2 3 1 stone");
    pack.add("spill", "function probe:leaf\nsetblock ~2147483647 3 1 stone");
    pack.add("oversize", "function probe:leaf\nfill 0 3 1 32767 3 1 stone");
    pack.add("depth1", "function probe:leaf");
    for (int i = 2; i <= 32; ++i)
        pack.add(std::format("depth{}", i), std::format("function probe:depth{}", i - 1));
    pack.add("repeat0", "# empty");
    for (int i = 1; i <= 12; ++i)
        pack.add(std::format("repeat{}", i), std::format("function probe:repeat{0}\nfunction probe:repeat{0}", i - 1));
    std::string at_limit;
    for (int i = 0; i < 4096; ++i) at_limit += "function probe:repeat0\n";
    pack.add("exact", at_limit);
    pack.add("excess", at_limit + "function probe:repeat0\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto& wrong = **BundleRegistry::select_for_replay(bundle.protocol == 772 ? "java-1.21.4" : "java-1.21.8",
                                                               player_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(version, identity_rules);
        CommandQueue queue(5, 101);
        queue.admit(SetBlock{{3, 3, 3}, blocks::stone().raw(), {}, true}).value();
        Host observer(version, player_rules);
        const auto invoke = [&](std::string_view name, const VersionBundle& selected, std::string_view fingerprint,
                                const std::map<std::string, std::int32_t>& rules) {
            return data->functions.execute(std::string("function ") + std::string(name),
                {{1, 0, 0}, selected, fingerprint, rules, *observer.engine, 0, {}}, queue);
        };
        const auto run = [&](std::string_view name, const std::map<std::string, std::int32_t>& rules = {}) {
            const auto result = invoke(name, bundle, data->fingerprint(), rules);
            return result ? std::optional{result->writes} : std::nullopt;
        };
        require(!invoke("probe:leaf", wrong, data->fingerprint(), {}) &&
                !invoke("probe:leaf", legacy, data->fingerprint(), {}) &&
                !invoke("probe:leaf", bundle, "wrong", {}), "reject stale programs");
        require(!run("probe:depth32") && !run("probe:repeat12") && !run("probe:excess"), "depth or instruction limit exceeded");
        require(run("probe:repeat11").value() == 0 && run("probe:exact").value() == 0, "bounded repeated calls");
        require(!run("probe:spill") && !run("probe:oversize"), "no partial effects before a dynamic failure");
        require(!run("probe:pair", {{"maxCommandChainLength", 2}}) &&
                !run("probe:pair", {{"commandModificationBlockLimit", 3}}), "check effective limits on each invocation");
        require(!run("probe:pair") && queue.size() == 1 && queue.next_admission() == 102, "five writes need five free slots");
        require(run("probe:depth31").value() == 1 && queue.next_admission() == 103, "depth 32 is allowed");
        const auto writes = queue.drain();
        require(writes.size() == 2 && writes[0].admission == 101 && writes[1].admission == 102 &&
                std::get<SetBlock>(writes[0].body).pos == BlockPos{3, 3, 3}, "failed calls preserve prior work");
        require(run("probe:pair", {{"maxCommandChainLength", 3}, {"commandModificationBlockLimit", 4}}).value() == 5,
                "all three constraints at equality");
        queue = CommandQueue(5, INT64_MAX);
        require(!run("probe:leaf") && !queue.size(), "admission counter does not wrap at the storage boundary");
    }
}

CIRCUIT_TEST("execute predicates check loaded blocks and explicit properties in a local coordinate frame") {
    FunctionPack pack;
    pack.add("entry", "execute positioned ~2 ~1 ~-2 run function probe:put\nsetblock ~ ~ ~ glass");
    pack.add("put", "setblock ~ ~ ~ stone");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true, pack.load(version));
        h.join();
        h.tick();
        h.command("setblock 3 2 2 piston[facing=up]");
        h.tick();
        const auto chat = h.packet("system_chat");
        h.selected({});
        const auto assert_test = [&](std::string_view input, bool value) {
            h.command(input);
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const auto text = protocol::nbt::colored_text(value ? "Test passed" : "Test failed", value ? "gray" : "red");
            require(!h.queue.size() && h.selected({chat}) == std::vector<Bytes>{h.wire.system_chat(text)}, input);
        };
        assert_test("execute if block 3 2 2 piston", true);
        assert_test("execute unless block 3 2 2 piston", false);
        assert_test("execute if block 3 2 2 piston[extended=false]", true);
        assert_test("execute if block 3 2 2 piston[facing=north]", false);
        assert_test("execute unless block 3 2 2 piston[facing=north]", true);
        assert_test("execute positioned 1 1 1 if block ~2 ~1 ~1 minecraft:piston[facing=up]", true);
        h.command("execute positioned -3 2 4 unless block ~ ~ ~ stone run function probe:entry");
        h.tick();
        require(h.engine->block(level, {-1, 3, 2}) == blocks::stone() &&
                h.engine->block(level, {-3, 2, 4}) == blocks::glass(),
                "the positioned origin propagates through the call and returns at the end of the child");
        h.command("execute positioned 3 2 2 if block ~ ~ ~ piston run fill ~1 ~ ~ ~2 ~ ~ stone");
        h.tick();
        require(h.engine->block(level, {4, 2, 2}) == blocks::stone() &&
                h.engine->block(level, {5, 2, 2}) == blocks::stone(), "placed the full selected box");
    }
}

CIRCUIT_TEST("execute validates disabled branches and never treats an unavailable test as false") {
    FunctionPack pack;
    pack.add("invalid", "setblock 0 1 1 stone\nexecute if block 2 2 2 stone run time set  1");
    pack.add("loop", "execute if block 1 2 3 stone run function probe:loop");
    pack.add("missing", "execute unless block 1 2 3 air run function probe:not_here");
    pack.add("skip", "execute if block 1 2 3 stone run setblock 2 2 3 stone\nsetblock 2 2 4 glass");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        require(data->functions.size() == 1 && data->functions.notes().size() == 3, "all branch targets must compile");
        Host h(version, player_rules, nullptr, 1, true, data);
        h.join();
        h.tick();
        const auto first = h.queue.next_admission();
        const auto chat = h.packet("system_chat");
        h.selected({});
        for (auto input : {"execute", "execute run", "execute run execute run setblock 3 2 1 stone",
                           "execute run setblock 3 2 1 stone extra", "execute positioned ~ ~ ~",
                           "execute positioned 1.5 2 1 run setblock 3 2 1 stone",
                           "execute if block 1 1 1 air if block 1 1 1 run time set day",
                           "execute if block 1 1 1 stone run bad",
                           "execute if block 1 1 1 stone run function probe:loop",
                           "execute if block 1 1 1 piston[facing=north,facing=up] run setblock 3 2 1 stone",
                           "execute unless block 1 1 1 stone[facing=up] run setblock 3 2 1 stone",
                           "execute unless block 1 1 1 #test:stone run setblock 3 2 1 stone",
                           "execute unless block 100000 1 1 stone run setblock 3 2 1 stone",
                           "execute unless block 1 -65 1 stone run setblock 3 2 1 stone",
                           "execute run weather thunder 0", "execute run time set  1",
                           "function probe:missing", "function probe:invalid"}) {
            h.command(input);
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const auto packets = h.selected({chat, h.packet("set_time")});
            require(!h.queue.size() && h.queue.next_admission() == first && packets.size() == 1, input);
            protocol::Reader reader(packets.at(0));
            require(reader.varint() == chat, input);
            const auto body = protocol::nbt::read_network(reader).value();
            const auto* color = body.find("color");
            require(color && color->text() == "red", input);
        }
        h.command("function probe:skip");
        h.tick();
        require(h.engine->block(level, {2, 2, 3}) == blocks::air() && h.engine->block(level, {2, 2, 4}) == blocks::glass(),
                "a valid false condition skips just the guarded operation");
        Host restricted(version, player_rules, nullptr, 1, false, data);
        restricted.join();
        restricted.tick();
        restricted.command("execute run function probe:skip");
        restricted.command("execute run time set noon");
        restricted.sessions.process(restricted.network, restricted.out, *restricted.engine);
        require(!restricted.queue.size(), "execute cannot bypass local command authorization");
    }
}

CIRCUIT_TEST("execute refuses stale block reads in the same chain, input batch and deferred tick") {
    FunctionPack pack;
    pack.add("after", "execute unless block 1 3 2 stone run setblock 2 3 2 glass");
    pack.add("before", "time set day\nsetblock 1 3 2 stone\nfunction probe:after");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true, pack.load(version));
        h.join();
        h.tick();
        const auto first = h.queue.next_admission();
        h.selected({});
        const auto retry = [&] {
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const auto rows = h.selected({h.packet("system_chat"), h.packet("set_time")});
            require(rows == std::vector<Bytes>{h.wire.system_chat(protocol::nbt::colored_text(
                        "Block changes may be pending. Retry after a complete tick.", "red"))}, "explicit retry");
        };
        h.command("function probe:before");
        retry();
        require(h.queue.next_admission() == first && !h.queue.size(), "failed nested read reserved no time or block writes");
        h.command("setblock 1 3 2 stone");
        h.command("function probe:after");
        retry();
        require(h.queue.size() == 1 && h.queue.next_admission() == first + 1, "only the earlier command survives");
        const auto deferred = h.queue.drain();
        h.sessions.publish(*h.engine, h.out);
        h.command("execute unless block 1 3 2 stone run setblock 2 3 2 glass");
        retry();
        require(!h.queue.size(), "an empty queue is insufficient while the engine still exposes the previous tick");
        h.engine->advance(deferred);
        h.sessions.publish(*h.engine, h.out);
        h.command("execute if block 1 3 2 stone run setblock 2 3 2 glass");
        h.tick();
        require(h.engine->block(level, {2, 3, 2}) == blocks::glass(), "the next full tick releases the guard");
        h.move(1.5);
        h.command("execute if block ~1 3 2 stone run setblock 3 3 3 glass");
        h.command("execute positioned 1 3 2 if block ~ ~ ~ stone run setblock ~2 ~ ~ stone");
        h.tick();
        require(h.engine->block(level, {3, 3, 3}) == blocks::air() && h.engine->block(level, {3, 3, 2}) == blocks::stone(),
                "absolute context remains usable while the player's position is pending");
    }
}

CIRCUIT_TEST("function clock commands stage updates in order and publish only after complete admission") {
    FunctionPack pack;
    pack.add("clock", "time set day\nexecute run time add 0.5s\nweather rain 1s\nsetblock 2 3 2 stone");
    std::string many;
    for (int i = 0; i != 65; ++i) many += "time set day\n";
    pack.add("too_many", many);
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        Host h(version, player_rules, nullptr, 1, true, data);
        h.join();
        h.tick();
        h.selected({});
        const auto first = h.queue.next_admission();
        h.queue = CommandQueue(3, first);
        const auto clock = h.packet("set_time");
        h.command("function probe:clock");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(!h.queue.size() && h.queue.next_admission() == first && h.selected({clock}).empty(),
                "insufficient room cannot publish pending changes");
        h.queue = CommandQueue(80, first);
        h.command("function probe:too_many");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(!h.queue.size() && h.selected({clock}).empty(), "execution bounds include visible clock updates");
        h.command("execute if block 2 3 2 air run function probe:clock");
        h.command("execute run time add 2");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto writes = h.queue.drain();
        require(writes.size() == 5 && std::get<SetDayTime>(writes[0].body).time == 1000 &&
                std::get<SetDayTime>(writes[1].body).time == 1010 &&
                std::get<SetWeather>(writes[2].body) == SetWeather{WeatherKind::rain, 20} &&
                std::get<SetBlock>(writes[3].body).pos == BlockPos{2, 3, 2} &&
                std::get<SetDayTime>(writes[4].body).time == 1012, "wall-clock independent program order");
        const auto age = h.engine->time();
        const bool running = h.engine->globals().daylight_cycle;
        require(h.selected({clock}) == std::vector<Bytes>{h.wire.set_time(age, 1000, running),
                    h.wire.set_time(age, 1010, running), h.wire.set_time(age, 1012, running)}, "ordinary broadcasts in order");

        Host ordinary(version, player_rules, nullptr, 1, true);
        ordinary.join();
        ordinary.tick();
        ordinary.selected({});
        ordinary.command("time query gametime");
        ordinary.command("execute if block 0 0 0 air run time query gametime");
        ordinary.sessions.process(ordinary.network, ordinary.out, *ordinary.engine);
        ordinary.out.flush();
        const auto feedback = ordinary.selected({ordinary.packet("system_chat")});
        require(feedback.size() == 2 && feedback.front() == feedback.back() && !ordinary.queue.size(),
                "the direct and redirected queries use the same typed reply without a pack");
    }
}

std::unique_ptr<runtime::Engine> function_engine(const VersionBundle& bundle) {
    WorldDump state{};
    state.next_entity_id = 1;
    state.entity_namespace = entity::Uuid{89, 17};
    return runtime::server_engine_factory()(bundle, 7, {}, &state);
}

CIRCUIT_TEST("function tags share the caller's work budget, position and atomic admission boundary") {
    FunctionPack pack;
    pack.add("one", "setblock ~1 ~ ~ stone");
    pack.add("two", "setblock ~2 ~ ~ glass");
    pack.add("read", "execute unless block 1 3 2 stone run setblock 2 3 2 glass");
    pack.add("call", "execute positioned 7 2 -2 run function #probe:pair\nfunction #probe:pair");
    pack.write("data/probe/tags/function/pair.json", R"({"values":["probe:two","probe:one","probe:two"]})");
    pack.write("data/probe/tags/function/stale.json", R"({"values":["#probe:pair","probe:read"]})");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        auto engine = function_engine(bundle);
        CommandQueue queue(4, 101);
        const auto invoke = [&](std::string_view command, std::int32_t limit = 65536) {
            const std::map<std::string, std::int32_t> rules{{"maxCommandChainLength", limit}};
            return data->functions.execute(command, {{1, 0, 0}, bundle, data->fingerprint(), rules, *engine, 0, 101}, queue);
        };
        const auto stale = invoke("function #probe:stale");
        require(!stale && stale.error().contains("Retry after a complete tick"), "no stale read across tag members");
        require(!invoke("function #probe:pair", 3) && !queue.size() && queue.next_admission() == 101,
                "each member counts as a call, in addition to its body");
        const auto pair = invoke("function #probe:pair", 4);
        require(pair && pair->steps == 4 && pair->writes == 2 && pair->function == "#probe:pair", "budget at equality");
        require(!invoke("function probe:call") && queue.size() == 2 && queue.next_admission() == 103,
                "two tag calls overflow the remaining queue space without leaking a prefix");
        const auto original = queue.drain();
        require(original[0].admission == 101 && original[1].admission == 102 &&
                std::get<SetBlock>(original[0].body).pos == BlockPos{3, 0, 0} &&
                std::get<SetBlock>(original[1].body).pos == BlockPos{2, 0, 0}, "first-occurrence order is stable");
        const auto repeated = invoke("function probe:call", 10);
        require(repeated && repeated->steps == 10 && repeated->writes == 4, "each explicit tag call executes again");
        const auto writes = queue.drain();
        require(writes.size() == 4 && std::get<SetBlock>(writes[0].body).pos == BlockPos{9, 2, -2} &&
                std::get<SetBlock>(writes[1].body).pos == BlockPos{8, 2, -2} &&
                std::get<SetBlock>(writes[2].body).pos == BlockPos{3, 0, 0} &&
                std::get<SetBlock>(writes[3].body).pos == BlockPos{2, 0, 0}, "positioned origin is scoped to one tag");
    }
}

CIRCUIT_TEST("function tags isolate invalid members, mixed cycles and expanded work from valid siblings") {
    FunctionPack pack;
    pack.add("ok", "setblock 0 1 3 stone");
    pack.add("reject", "say unsupported");
    pack.add("outer", "function probe:ok\nfunction #probe:mixed");
    pack.add("cycle", "function #probe:loop");
    pack.add("empty", "# comment");
    std::string exact;
    for (int i = 0; i < 4096; ++i) exact += "function probe:empty\n";
    pack.add("exact", exact);
    pack.write("data/probe/tags/function/mixed.json", R"({"values":["probe:ok",{"id":"probe:reject","required":false}]})");
    pack.write("data/probe/tags/function/loop.json", R"({"values":["probe:ok","probe:cycle"]})");
    pack.write("data/probe/tags/function/excess.json", R"({"values":["probe:exact"]})");
    pack.write("data/minecraft/tags/function/good.json", R"({"values":["probe:ok"]})");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        const auto report = server::describe(*data);
        require(report.contains("functions available: 3\n") && report.contains("function tags available: 1\n") &&
                report.contains("function #probe:mixed disabled (member 2 calls a rejected function)") &&
                report.contains("function #probe:loop disabled (recursive function chain)") &&
                report.contains("function #probe:excess disabled (member 1 exceeds the expanded instruction limit)"),
                "diagnostics separate programs from tags and identify a failing member");
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        auto engine = function_engine(bundle);
        CommandQueue queue(4, 201);
        const auto invoke = [&](std::string_view command) {
            return data->functions.execute(command, {{}, bundle, data->fingerprint(), {}, *engine, 0, 201}, queue);
        };
        for (auto command : {"function #probe:mixed", "function probe:outer", "function #probe:loop",
                             "function probe:cycle", "function #probe:excess", "function #probe:absent",
                             "function #", "function ##good", "function #good extra", "function #../good",
                             "execute if block 0 1 2 glass run function #probe:mixed"}) {
            require(!invoke(command) && !queue.size() && queue.next_admission() == 201, command);
        }
        require(invoke("function probe:exact").value().steps == 4096 && invoke("function #good").value().writes == 1,
                "unrelated empty calls and the default namespace still work");
        for (const auto& group : data->tags) require(group.registry != "minecraft:function", "server-only tag registry");
    }
}

CIRCUIT_TEST("function tags can be empty even in a stack without any program sources") {
    FunctionPack pack;
    pack.write("data/probe/tags/function/optional.json", R"({"values":[{"id":"probe:absent","required":false}]})");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        auto engine = function_engine(bundle);
        CommandQueue queue(4, 1);
        const auto empty = data->functions.execute("function #probe:optional",
            {{}, bundle, data->fingerprint(), {}, *engine, 0, 1}, queue);
        require(empty && empty->steps == 0 && !empty->admissions && !queue.size() && !data->functions.size() &&
                server::describe(*data).contains("function tags available: 1\n"), "empty tag is a distinct, valid invocation");
    }
}

CIRCUIT_TEST("local function tags are explicit commands with the caller's authorization and feedback") {
    FunctionPack pack;
    pack.add("run", "setblock 1 3 2 glass");
    pack.add("first", "setblock 1 3 2 stone");
    pack.add("last", "setblock 1 3 2 air");
    pack.add("unused", "setblock 5 3 2 stone");
    pack.write("data/probe/tags/function/part.json", R"({"values":["probe:first","probe:run"]})");
    pack.write("data/probe/tags/function/run.json", R"({"values":["#probe:part","probe:last","probe:first"]})");
    for (auto name : {"tick", "load"})
        pack.write(std::format("data/minecraft/tags/function/{}.json", name), R"({"values":["probe:unused"]})");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        require(data->functions.size() == 4 && data->functions.tag_count() == 4, "program and tag counts are separate");
        Host h(version, player_rules, nullptr, 1, true, data);
        h.join();
        h.tick();
        h.command("function probe:run");
        h.tick();
        require(h.engine->block(level, {1, 3, 2}) == blocks::glass() && h.engine->block(level, {5, 3, 2}) == blocks::air(),
                "the unprefixed call runs the program and there are no automatic load or tick calls");
        const auto chat = h.packet("system_chat");
        h.selected({});
        h.command("function #probe:run");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto batch = h.queue.drain();
        require(h.selected({chat}) == std::vector<Bytes>{h.wire.system_chat(protocol::nbt::colored_text(
                    "Queued 3 block writes for function #probe:run.", "gray"))}, "one reply names the tag");
        require(batch.size() == 3 && std::get<SetBlock>(batch[0].body).state == blocks::stone().raw() &&
                std::get<SetBlock>(batch[1].body).state == blocks::glass().raw() &&
                std::get<SetBlock>(batch[2].body).state == blocks::air().raw(), "nested first-occurrence order");
        h.engine->advance(batch);
        h.sessions.publish(*h.engine, h.out);
        require(h.engine->block(level, {1, 3, 2}) == blocks::air(), "queued writes reach the same tick");
        Host denied(version, player_rules, nullptr, 1, false, data);
        denied.join();
        denied.tick();
        const auto before = denied.queue.next_admission();
        denied.command("function #probe:run");
        denied.command("execute run function #probe:run");
        denied.sessions.process(denied.network, denied.out, *denied.engine);
        require(!denied.queue.size() && denied.queue.next_admission() == before, "denied even through execute");
    }
}

CIRCUIT_TEST("execute chains evaluate each guard at its own position and bound modifier work") {
    using Reply = server::CommandReport::Reply;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        auto engine = function_engine(bundle);
        engine->advance({{1, AddTicket{1, {}, 0, TicketType::unknown, 33}}});
        engine->advance({{2, SetBlock{{1, 2, 1}, blocks::stone().raw(), {}}}});
        require(engine->block(level, {1, 2, 1}) == blocks::stone() &&
                engine->block(level, {2, 2, 1}) == blocks::air(), "two distinct probes in one loaded column");
        server::Functions functions;
        CommandQueue queue(4, 3);
        const auto run = [&](std::string_view text, bool moving = false) {
            return functions.execute(text, {{0, 2, 0}, bundle, "none", {}, *engine, 0, 3, moving}, queue);
        };
        require(run("execute positioned ~1 ~ ~1 if block ~ ~ ~ stone positioned ~1 ~ ~ unless block ~ ~ ~ stone")
                    .value().reply == Reply::passed, "a later position cannot affect an earlier guard");
        require(run("execute if loaded 1 2 1 unless loaded 2 2 1").value().reply == Reply::failed, "negative terminal test");
        require(run("execute if loaded 1 2 1 unless loaded 99999 2 1").value().reply == Reply::passed,
                "missing columns are distinct from loaded air");
        require(!run("execute unless block 99999 2 1 air"), "a missing block is still unknown");
        const auto skipped = run("execute if block 1 2 1 air if block 99999 2 1 air run setblock 0 2 0 stone");
        require(skipped && skipped->reply == Reply::skipped && skipped->skipped == 1 && !queue.size(),
                "a failed earlier condition prevents a later read");
        require(!run("execute if block 1 2 1 air if dimension probe:unknown run time set day") &&
                !run("execute if block 1 2 1 air if loaded 1 2 1 run missing") &&
                !run("execute unless loaded 1 2 1 positioned ~ ~ ~"), "every token still has to compile");
        std::string chain = "execute";
        for (int i = 0; i != 16; ++i) chain += " if dimension overworld";
        require(run(chain).value().reply == Reply::passed && !run(chain + " if dimension overworld"), "modifier bound");
        require(!run("execute positioned 1 ~ 1 if loaded ~ ~ ~", true), "unresolved vertical coordinate");
        const auto positioned = run("execute positioned 1 ~ 1 positioned ~ 2 ~ if block ~ ~ ~ stone run setblock ~1 ~ ~ glass", true);
        require(positioned && positioned->writes == 1 && queue.next_admission() == 4, "resolved all three axes");
        const auto writes = queue.drain();
        require(std::get<SetBlock>(writes.at(0).body).pos == BlockPos{2, 2, 1}, "admitted in the final frame");
    }
}

CIRCUIT_TEST("execute chains stage function tag effects and reject a read after any pending write") {
    FunctionPack pack;
    pack.add("place", "execute positioned ~1 ~ ~ if block ~ ~ ~ air unless dimension the_end run fill ~ ~ ~ ~1 ~ ~ stone");
    pack.add("last", "execute positioned ~ ~1 ~ positioned ~ ~ ~1 run setblock ~ ~ ~ glass");
    pack.add("stale", "time set day\nfunction #probe:pair\nexecute if dimension overworld if loaded 1 2 1 run time set noon");
    pack.add("broken", "setblock 0 2 0 glass\nexecute unless dimension overworld if block ~ 2 ~ air run unsupported");
    pack.write("data/probe/tags/function/pair.json", R"({"values":["probe:place","probe:last"]})");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        require(data->functions.size() == 3 && data->functions.notes().size() == 1, "invalid tail disables the entire program");
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        auto engine = function_engine(bundle);
        engine->advance({{1, AddTicket{1, {}, 0, TicketType::unknown, 33}}});
        const auto& functions = data->functions;
        const auto name = "execute if dimension minecraft:overworld positioned 1 2 1 if loaded ~ ~ ~ run function #probe:pair";
        CommandQueue queue(2, 2);
        const auto invoke = [&](std::string_view input, int limit) {
            const std::map<std::string, std::int32_t> rules{{"maxCommandChainLength", limit}};
            return functions.execute(input, {{}, bundle, data->fingerprint(), rules, *engine, 0, 2}, queue);
        };
        const auto overflow = invoke(name, 4);
        require(!overflow && overflow.error().contains("queue") && !queue.size() && queue.next_admission() == 2,
                "a later tag member does not fit");
        queue = CommandQueue(5, 2);
        const auto stale = invoke("function probe:stale", 20);
        require(!stale && stale.error().contains("Retry") && !invoke("function probe:broken", 20) && !invoke(name, 3) &&
                !queue.size() && queue.next_admission() == 2, "no clock or placement prefix escaped");
        const auto ok = invoke(name, 4);
        require(ok && ok->steps == 4 && ok->writes == 3 && !invoke("execute unless loaded 99999 2 1", 1),
                "a later invocation cannot inspect the previous input snapshot after a queued write");
        const auto writes = queue.drain();
        require(writes.size() == 3 && std::get<SetBlock>(writes[0].body).pos == BlockPos{2, 2, 1} &&
                std::get<SetBlock>(writes[1].body).pos == BlockPos{3, 2, 1} &&
                std::get<SetBlock>(writes[2].body).pos == BlockPos{1, 3, 2}, "sibling frames are independent");
        require(!invoke("execute if loaded 1 2 1", 1), "draining the queue cannot settle pending writes");
    }
}

CIRCUIT_TEST("execute dimension tests and placements stay in the source level") {
    using Reply = server::CommandReport::Reply;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        auto engine = function_engine(bundle);
        engine->advance({{1, AddTicket{1, {}, 0, TicketType::unknown, 33}},
                         {2, AddTicket{2, {4, 0}, 0, TicketType::unknown, 33}, DimensionId::the_nether}});
        server::Functions functions;
        for (auto source : level_order) {
            CommandQueue queue(2, 3);
            const auto run = [&](std::string_view text) {
                return functions.execute(text, {{1, 2, 1}, bundle, "none", {}, *engine, 0, 3, false, source}, queue);
            };
            for (auto target : level_order) {
                const auto statement = std::format("execute if dimension {}", dimension_name(target));
                require(run(statement).value().reply == (target == source ? Reply::passed : Reply::failed),
                        "dimension comparison uses the caller");
            }
            require(run("execute if loaded ~ ~ ~").value().reply == (source == level ? Reply::passed : Reply::failed) &&
                    run("execute if loaded 65 2 1").value().reply ==
                        (source == DimensionId::the_nether ? Reply::passed : Reply::failed), "independent column sets");
            require(run("execute if block ~ ~ ~ air").has_value() == (source == level), "no fallback to overworld air");
            if (source != level) {
                require(!run("execute if loaded 1 -1 1") && !run("execute positioned 1 256 1 run setblock ~ ~ ~ stone") &&
                        !run("execute run time set day"), "reject unrelated clocks and positions outside the source height");
            }
            const auto result = run("execute positioned 1 2 1 positioned ~1 ~ ~ run fill ~ ~ ~ ~1 ~ ~ stone");
            require(result && result->writes == 2, "two writes admitted");
            for (const auto& c : queue.drain()) require(c.dimension == source, "placement in caller's level");
        }
    }
}

CIRCUIT_TEST("local execute chains keep command access and the former repeated-condition input") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool enabled : {false, true}) {
            Host h(version, player_rules, nullptr, 1, enabled);
            h.join();
            h.tick();
            const auto first = h.queue.next_admission();
            const auto clock = h.packet("set_time");
            h.selected({});
            h.command("execute if block 1 1 1 air if block 1 1 1 air run time set day");
            h.command("execute positioned 1 1 1 if loaded ~ ~ ~ unless dimension the_end positioned ~1 ~2 ~ run setblock ~ ~ ~ stone");
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const auto batch = h.queue.drain();
            const auto updates = h.selected({clock});
            if (!enabled) {
                require(batch.empty() && updates.empty() && h.queue.next_admission() == first, "no local command privileges");
                continue;
            }
            require(batch.size() == 2 && updates.size() == 1 && batch[0].admission == first &&
                    std::get<SetDayTime>(batch[0].body).time == 1000 && batch[1].admission == first + 1 &&
                    std::get<SetBlock>(batch[1].body).pos == BlockPos{2, 3, 1}, "conditional time and placement stay ordered");
        }
    }
}

CIRCUIT_TEST("JSON-only packs preserve saved identity and function changes cannot replace a pending log") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        FunctionPack pack;
        pack.write("data/probe/tags/block/test.json", R"({"values":["minecraft:stone"]})");
        auto config = app::parse_config("floor-y=0\nseed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        config.version = version;
        config.world = pack.root / "world";
        config.packs.packs.push_back(pack.pack);
        using World = app::World;
        WorldDump expected;
        {
            World initial(config, World::Open::play);
            const auto data = initial.loaded_data();
            // The pre-function SHA-256 of path NUL text NUL, then the
            // short identity of the named pack in this single-pack stack.
            require(data && data->packs && data->packs->packs().at(0).sha256 ==
                        "2029eca89f39d1b049bb5f4218620abcc85dcdbbe783f66f3f58b85c75915aad" &&
                    data->fingerprint() == "data-f8cafa445ec83743" && !data->functions.size() &&
                    !server::describe(*data).contains("functions available:"), "old pure JSON fingerprint and report");
            initial.advance();
            expected = initial.engine().dump();
        }
        {
            World replay(config, World::Open::existing);
            require(replay.engine().dump() == expected, "unchanged JSON stack replays the pending log");
        }
        pack.add("new", "setblock 1 3 1 stone");
        bool refused = false;
        try {
            World changed(config, World::Open::existing);
        } catch (const std::runtime_error& error) {
            refused = std::string_view(error.what()).contains("original data packs");
        }
        require(refused, "the log cannot be recovered with changed directory contents");
        const auto file = pack.pack / "data/probe/function/new.mcfunction";
        fs::rename(file, pack.root / "disabled");
        {
            World original(config, World::Open::existing);
            require(original.engine().dump() == expected, "rejected change preserves the log");
            original.save(original.next_ticket(), World::SavePoint::shutdown);
        }
        fs::rename(pack.root / "disabled", file);
        World updated(config, World::Open::play);
        require(updated.loaded_data()->functions.size() == 1 &&
                updated.loaded_data()->fingerprint() != "data-f8cafa445ec83743", "a clean checkpoint admits a changed pack");
    }
}
} // namespace
} // namespace circuit::test::avatar
