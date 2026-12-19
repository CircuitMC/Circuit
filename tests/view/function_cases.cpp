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
    pack.add("query", "scoreboard players set @s S 42\nscoreboard players get @a S\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(data->functions.size() == 4 && data->functions.tag_count() == 1, "multi-holder query disabled at load");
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

CIRCUIT_TEST("nested score reads see only earlier writes and never enter an admitted command batch") {
    FunctionPack pack;
    pack.add("read", "scoreboard players set @s S 42\nscoreboard players get @s S\n");
    pack.add("missing", "scoreboard players get absent S\n");
    pack.add("many", "function probe:missing\nscoreboard players list\nscoreboard players list @s\n"
                     "scoreboard objectives list\nexecute run function probe:read\n");
    pack.add("late", "scoreboard players set @s S 1\nscoreboard players get @p[name=nobody] S\n");
    pack.add("zeros", "scoreboard players operation X S /= Y S\nscoreboard players get X S\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        Host h(version, portal_rules);
        const auto fingerprint = data->fingerprint();
        const std::map<std::string, std::int32_t> rules;
        Scoreboard board;
        require(board.create("S").has_value() && data->functions.size() == 5, "load query programs");
        const auto original = board.image();
        server::CommandSource src{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                  &board, {true, "Alice"}};
        const auto invoke = [&](std::string_view cmd) { return data->functions.execute(cmd, src, h.queue); };
        h.queue = CommandQueue(0, UINT64_MAX);
        src.score_reply_available = false;
        const auto missing = invoke("function probe:missing");
        require(missing && missing->reads == 1 && missing->last_read && !*missing->last_read &&
                missing->last_read->error() == server::ScoreError::missing_score && !missing->query &&
                !missing->last_score && !h.queue.size() && h.queue.next_admission() == UINT64_MAX,
                "missing score is a non-mutating nested command failure");
        h.queue = CommandQueue(1, 4);
        require(!invoke("function probe:read"), "a preceding write still needs reply space");
        src.score_reply_available = true;
        src.pending_scores = true;
        require(!invoke("function probe:read"), "do not predict across an unpublished write");
        src.pending_scores = false;
        require(!invoke("function probe:late") && !h.queue.size() && h.queue.next_admission() == 4,
                "a later invalid selector prevents earlier writes");
        const auto many = invoke("function probe:many");
        require(many && many->admissions == 1 && many->reads == 5 && many->last_read && *many->last_read == 42 &&
                many->last_score == 4 && !many->query && h.queue.size() == 1 && !invoke("function probe:missing"),
                "the nested query observes its own write and cannot inspect a later queue");
        auto batch = h.queue.drain();
        require(batch.size() == 1 && std::holds_alternative<ScoreMutation>(batch.front().body),
                "only the real write can reach the world log");
        const auto zeros = invoke("function probe:zeros");
        require(zeros && zeros->reads == 1 && zeros->last_read && *zeros->last_read == 0 &&
                h.queue.size() == 1 && h.queue.next_admission() == 6 && board.image() == original,
                "division created the pair in the invocation preview only");
    }
}

CIRCUIT_TEST("execute scoreboard lookups follow earlier writes and share the ordinary ordered read channel") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.selected({});
        const auto chat = h.packet("system_chat");
        const auto first = h.queue.next_admission();
        h.command("scoreboard objectives add S dummy");
        h.command("scoreboard players set @s S 42");
        h.command("execute run scoreboard players get @s S");
        h.command("execute run scoreboard players list @s");
        h.command("scoreboard players add @s S 1");
        h.command("execute run scoreboard players get @s S");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(h.queue.size() == 3 && h.queue.next_admission() == first + 3 && h.selected({chat}).empty(),
                "three reads take no admission and cannot publish old values");
        h.tick();
        const auto replies = h.selected({chat});
        require(replies.size() == 6 && replies[2] == h.wire.system_chat(protocol::nbt::text("Alice has 42 [S]")) &&
                replies[3] == h.wire.system_chat(protocol::nbt::text("1 entries S=42")) &&
                replies[5] == h.wire.system_chat(protocol::nbt::text("Alice has 43 [S]")),
                "the two ordered prefixes remain distinguishable");
        h.tick();
        require(h.selected({chat}).empty(), "republication cannot repeat the read");
    }
}

CIRCUIT_TEST("execute as changes the actor while at changes only the position of a nested call") {
    FunctionPack pack;
    pack.add("leaf", "execute if entity @s[name=bob] run setblock ~ ~ ~ stone\n"
                     "scoreboard players set @s S 5\nscoreboard players add @p S 2\n");
    pack.write("data/probe/tags/function/call.json", R"({"values":["probe:leaf"]})");
    pack.add("outer", "execute as BOB run function #probe:call\n"
                      "execute at bob if entity @s[distance=5] run setblock ~ ~1 ~ glass\n"
                      "execute at bob run scoreboard players add @p S 4\n"
                      "execute if score @s S matches 2 run setblock ~1 ~ ~ stone\n"
                      "execute as @s[name=nobody] run setblock ~2 ~ ~ stone\n");
    pack.add("late", "scoreboard players add @s S 10\nexecute at offline run setblock ~ ~ ~ stone\n");
    pack.add("bad", "execute if entity @s[name=unknown] as @a[limit=0] run setblock 1 2 3 stone\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(data->functions.size() == 3 && !pack.load(version)->functions.size(), "validate even skipped branches");
        Host h(version, portal_rules);
        const auto fingerprint = data->fingerprint();
        const std::map<std::string, std::int32_t> rules;
        Scoreboard board;
        require(board.create("S").has_value(), "known objective");
        const std::array online{server::CommandPlayer{{1, 1}, "Alice", {0.125, 5., 0.375}, 0},
                                server::CommandPlayer{{2, 1}, "bob", {-2.875, 9., 0.375}, 1}};
        server::CommandSource source{{0, 5, 0}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                      &board, {true, "Alice", online}};
        const auto invoke = [&](std::string_view cmd) { return data->functions.execute(cmd, source, h.queue); };
        require(!invoke("function probe:late") && !invoke("function probe:bad") &&
                h.queue.next_admission() == 1 && !h.queue.size(), "a late error cannot admit the prefix");
        const auto report = invoke("function probe:outer");
        const auto writes = h.queue.drain();
        require(report && report->admissions == 6 && report->skipped == 1 && writes.size() == 6 &&
                std::get<SetBlock>(writes[0].body).pos == BlockPos{0, 5, 0} &&
                std::get<SetBlock>(writes[3].body).pos == BlockPos{-3, 10, 0} &&
                std::get<SetBlock>(writes[5].body).pos == BlockPos{1, 5, 0}, "position, negative floor and caller restoration");
        require(std::get<ScoreMutation>(writes[1].body) == ScoreMutation{ScoreMutation::Set{{"bob", "S"}, 5}} &&
                std::get<ScoreMutation>(writes[2].body) == ScoreMutation{ScoreMutation::Add{{"Alice", "S"}, 2}} &&
                std::get<ScoreMutation>(writes[4].body) == ScoreMutation{ScoreMutation::Add{{"bob", "S"}, 4}} &&
                board.size() == 0, "admissions own resolved names and never a selector");
        const auto folded = invoke("execute as bob at @s if entity @s[distance=0] run scoreboard players get @s S");
        require(folded && folded->query && folded->query->holder == "bob", "the next modifier observes the previous one");
    }
}

CIRCUIT_TEST("player conditions cannot invert invalid syntax, uncertain location, missing authorization or a different level") {
    using Reply = server::CommandReport::Reply;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const server::Functions functions;
        const std::map<std::string, std::int32_t> rules;
        std::array online{server::CommandPlayer{{1, 1}, "Alice", {0.5, 2., 0.5}, 1},
                          server::CommandPlayer{{1, 2}, "bob", {0.5, 3., 0.5}, 0}};
        server::CommandSource source{{0, 2, 0}, h.bundle, {}, rules, *h.engine, 0, 1, false, level,
                                      nullptr, {true, "Alice", online}};
        const auto invoke = [&](std::string_view cmd) { return functions.execute(cmd, source, h.queue); };
        require(invoke("execute unless entity @a[name=offline]").value().reply == Reply::passed &&
                invoke("execute if entity @s[name=offline]").value().reply == Reply::failed &&
                invoke("execute as bob unless entity @s[gamemode=creative]").value().reply == Reply::passed &&
                invoke("execute as @p[name=offline] run setblock ~ ~ ~ stone").value().reply == Reply::skipped,
                "an empty selector is a normal non-match");
        online[1].pitch = -45;
        online[1].yaw = 170;
        require(invoke("execute unless entity @a[limit=2]").value().reply == Reply::failed &&
                invoke("execute if entity @n[type=player,x_rotation=-45,y_rotation=170]").value().reply == Reply::passed &&
                invoke("execute as @n[type=player,y=3] at @s if entity @s[distance=0,name=bob]").value().reply ==
                    Reply::passed, "a typed nearest selector changes the actor without forking");
        const auto next = h.queue.next_admission();
        require(!invoke("execute as @n[type=item,limit=2] run setblock 1 2 3 stone") &&
                !invoke("execute at @p[limit=0] run setblock 1 2 3 stone") &&
                !invoke("execute unless entity @e[type=item] run setblock 1 2 3 stone") &&
                h.queue.next_admission() == next, "invalid groups and non-player branches cannot run");
        for (auto line : {"execute unless entity offline run setblock 1 2 3 stone", "execute as Alice",
                          "execute at @a[sort=random] run setblock 1 2 3 stone", "execute at @s run", "execute at",
                          "execute unless entity @e", "execute unless entity @a[limit=0]",
                          "execute positioned 1 2 3 unless entity @s[distance=bad]",
                          "execute if entity @s[name=offline] at @e run setblock 1 2 3 stone"})
            require(!invoke(line), line);
        require(invoke("execute positioned 1 2 3 unless entity @s[distance=1]").value().reply == Reply::passed,
                "an explicit origin is now precise enough for distance tests");
        source.moving = true;
        require(!invoke("execute positioned 1 ~ 3 unless entity @s[distance=1]") &&
                !invoke("execute as bob run setblock ~ ~ ~ stone") &&
                !invoke("execute unless entity @p[name=offline]") &&
                invoke("execute at bob if entity @s[distance=1]").value().reply == Reply::passed,
                "only a new confirmed location supplies an origin");
        source.moving = false;
        require(invoke("execute if entity @a[dy=1,name=bob]").value().reply == Reply::passed &&
                invoke("execute unless entity @a[dy=0,name=bob]").value().reply == Reply::passed,
                "the bottom face alone is not overlap");
        online[1].positioned = false;
        require(!invoke("execute unless entity @a[dx=1]") && !invoke("execute unless entity @a[distance=1]") && !invoke("execute at bob run setblock ~ ~ ~ stone"),
                "unsettled player");
        online[1].positioned = true;
        online[1].position.y = 1e30;
        require(!invoke("execute at bob run setblock ~ ~ ~ stone"), "validate height before flooring");
        online[1].position.y = 3.;
        constexpr auto command = "execute as bob at @s run setblock ~ ~ ~ stone";
        source.level = DimensionId::the_end;
        require(!invoke(command), "never read the overworld roster in another dimension");
        source.level = level;
        source.sender.allowed = false;
        require(!invoke(command), "the target cannot lend authority to the caller");
        Host legacy(version, player_rules);
        const server::CommandSource old{{}, legacy.bundle, {}, rules, *legacy.engine, 0, 1, false, level,
                                        nullptr, {true, "Alice", online}};
        require(!functions.execute(command, old, h.queue) && !h.queue.size() && h.queue.next_admission() == 1,
                "earlier rules cannot admit this syntax");
    }
}

CIRCUIT_TEST("player modifiers resolve each authorized call against the current live roster") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool enabled : {false, true}) {
            Host h(version, portal_rules, nullptr, 1, enabled);
            h.join();
            auto peer = h.network.connect(h.bundle.protocol);
            h.network.admit({peer, {protocol::Uuid{1, 6}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
            h.tick();
            h.command("scoreboard objectives add S dummy");
            h.tick();
            h.command("execute as bob if entity @s[name=bob] run scoreboard players set @s S 8");
            h.tick();
            const auto board = Scoreboard::restore(h.engine->score_snapshot().image()).value();
            require(enabled ? board.get({"bob", "S"}) == 8 && !board.get({"Alice", "S"}) : board.size() == 0,
                    "the selected identity and the user's authorization remain separate");
            h.network.leave(peer->id());
            h.tick();
            h.command("execute as bob run scoreboard players add @s S 2");
            h.command("execute unless entity @a[name=bob] run scoreboard players set @s S 9");
            h.tick();
            const auto after = Scoreboard::restore(h.engine->score_snapshot().image()).value();
            require(enabled ? after.get({"bob", "S"}) == 8 && after.get({"Alice", "S"}) == 9 : after.size() == 0,
                    "a retained score is not an online player and no command falls back to Alice");
        }
    }
}

CIRCUIT_TEST("score selectors in nested tags resolve live names and see every earlier target") {
    FunctionPack pack;
    pack.add("first", "scoreboard players add @a S 2\n");
    pack.add("second", "execute if score @a[name=bob,limit=1] S = @s S run scoreboard players operation @a S += @s S\n"
                       "execute positioned 2 1 1 unless score @s S >= @a[name=bob,limit=1] S run setblock ~ ~ ~ glass\n");
    pack.write("data/probe/tags/function/all.json", R"({"values":["probe:first","probe:second"]})");
    pack.add("chain", "function #probe:all\n");
    pack.add("bad", "scoreboard players operation @a S /= divisor S\n");
    pack.add("bad_source", "scoreboard players operation @s S %= @a S\n");
    pack.add("no_match", "scoreboard players add @a S 1\n"
                         "execute unless score @p[name=nobody] S matches 0 run time set noon\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(data->functions.size() == 4 && data->functions.tag_count() == 1,
                "invalid grammar fails at load and a selector with no current match remains valid");
        Host h(version, portal_rules, nullptr, 1, true, data);
        h.join();
        const auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{1, 6}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        h.tick();
        h.command("scoreboard objectives add S dummy");
        h.tick();
        h.selected({});
        h.command("function probe:chain");
        h.command("scoreboard players get @p[name=bob] S");
        h.tick();
        auto board = Scoreboard::restore(h.engine->score_snapshot().image()).value();
        require(board.get({"Alice", "S"}) == 4 && board.get({"bob", "S"}) == 6 &&
                h.engine->block(level, {2, 1, 1}) == blocks::glass(), "read both targets and execute at the new origin");
        const std::vector chats{h.packet("system_chat")};
        require(h.selected(chats) == std::vector<Bytes>{
                    h.wire.system_chat(protocol::nbt::colored_text("Function probe:chain queued 5 changes and skipped 0 conditions.", "gray")),
                    h.wire.system_chat(protocol::nbt::text("bob has 6 [S]"))},
                "nested writes share one silent marker and a later query sees the last target");
        h.command("execute if score @s S < @p[name=bob] S run scoreboard players add @a S 1");
        h.command("scoreboard players get @s S");
        h.tick();
        require(h.selected(chats) == std::vector<Bytes>{
                    h.wire.system_chat(protocol::nbt::text("Scoreboard command result 12")),
                    h.wire.system_chat(protocol::nbt::text("Alice has 5 [S]"))},
                "direct execution has one committed group result");
        h.network.leave(peer->id());
        h.tick();
        const auto next = h.queue.next_admission();
        h.command("function probe:no_match");
        h.command("function probe:chain");
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.size() == 0 && h.queue.next_admission() == next, "lost match cancels all preceding writes");
    }
}

CIRCUIT_TEST("a nested operation sees every earlier source and admits its complete matrix or none") {
    FunctionPack pack;
    pack.add("pairs", "scoreboard players operation @a S += @a S\n");
    pack.add("root", "scoreboard players operation @s S = @a S\nfunction probe:pairs\n"
                     "execute if score bob S matches 24 run setblock 1 2 3 glass\n");
    pack.add("miss", "scoreboard players set @s S 4\nscoreboard players operation @a S += @a[name=none] S\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        Host h(version, portal_rules);
        const auto fingerprint = data->fingerprint();
        const std::map<std::string, std::int32_t> rules;
        Scoreboard board;
        require(board.create("S") && board.set({"Alice", "S"}, 2) && board.set({"bob", "S"}, 3),
                "ordered operands");
        const auto initial = board.image();
        const std::array online{server::CommandPlayer{{1, 1}, "Alice", {}, 0}, server::CommandPlayer{{1, 2}, "bob", {}, 0}};
        const server::CommandSource source{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                           &board, {true, "Alice", online}};
        const auto invoke = [&](std::string_view cmd) { return data->functions.execute(cmd, source, h.queue); };
        h.queue = CommandQueue(6);
        require(!invoke("function probe:miss") && !invoke("function probe:root") && !h.queue.size() &&
                h.queue.next_admission() == 1 && board.image() == initial, "no write leaks from a refused invocation");
        h.queue = CommandQueue(7);
        const auto report = invoke("function probe:root");
        require(report && report->last_score == 6 && report->admissions == 7 && !report->skipped &&
                report->score_receipts == 1 && h.queue.size() == 7 && board.image() == initial,
                "a nested chain retains a single silent marker");
        const auto all = h.queue.drain();
        for (std::size_t i = 0; i < 6; ++i)
            require(board.apply(std::get<ScoreMutation>(all[i].body)).has_value(), "ordinary mutation");
        require(board.get({"Alice", "S"}) == 9 && board.get({"bob", "S"}) == 24 &&
                std::get<SetBlock>(all.back().body).pos == BlockPos{1, 2, 3}, "same simulation and planning order");
    }
}

CIRCUIT_TEST("one score target budget covers nested functions and no partial group enters the queue") {
    FunctionPack pack;
    pack.add("scores", "scoreboard players set @a T 2\n");
    pack.add("pair", "function probe:scores\nfunction probe:scores\n");
    pack.add("extra", "function probe:pair\nscoreboard players set holder T 1\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        Host h(version, portal_rules);
        const auto fingerprint = data->fingerprint();
        std::vector<server::CommandPlayer> online;
        std::vector<std::string> names;
        names.reserve(server::max_score_targets / 2);
        for (std::size_t i = 0; i < server::max_score_targets / 2; ++i) {
            names.push_back("p" + std::to_string(i));
            online.push_back({{4, i}, names.back(), {}, 0});
        }
        const std::map<std::string, std::int32_t> rules;
        server::Scoreboard board;
        require(board.create("T").has_value(), "score objective");
        server::CommandSource src{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                  &board, {true, names.front(), online}};
        CommandQueue fits(server::max_score_targets);
        const auto report = data->functions.execute("function probe:pair", src, fits);
        require(report && report->last_score == server::max_score_targets && fits.size() == server::max_score_targets &&
                board.size() == 0, "two groups exactly fit without speculative writes");
        CommandQueue full(server::max_score_targets - 1, 5), over(server::max_score_targets + 1, 5);
        require(!data->functions.execute("function probe:pair", src, full) && full.next_admission() == 5 &&
                !data->functions.execute("function probe:extra", src, over) && over.next_admission() == 5 &&
                !full.size() && !over.size(), "both queue and invocation limits reject atomically");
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

CIRCUIT_TEST("function score selectors observe earlier writes without exposing tentative state or admitting a failed prefix") {
    FunctionPack pack;
    pack.add("first", "scoreboard players set bob S 3\nexecute as @p[scores={S=3}] run function probe:second\n");
    pack.add("second", "execute if score @s[scores={S=3}] S matches 3 run scoreboard players add @s S 1\n"
                       "execute if entity @a[scores={S=4}] run scoreboard players add @a[scores={S=4}] S 2\n"
                       "scoreboard players get @p[scores={S=6}] S\n");
    pack.add("bad", "scoreboard players set bob S 2\nscoreboard players add @a[scores={S=1,S=2}] S 1\n");
    pack.add("late", "setblock 1 2 3 stone\nscoreboard players reset @a[scores={S=10}]\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        Host h(version, portal_rules);
        const auto fingerprint = data->fingerprint();
        const std::map<std::string, std::int32_t> rules;
        std::array online{server::CommandPlayer{{1, 1}, "Alice", {}, 1}, server::CommandPlayer{{1, 2}, "bob", {}, 0}};
        server::Scoreboard board;
        require(board.create("S") && data->functions.size() == 3 && !pack.load(version)->functions.size(),
                "malformed score filters fail during pack validation");
        const auto before = board.image();
        server::CommandSource src{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                  &board, {true, "Alice", online}};
        const auto invoke = [&](auto text) { return data->functions.execute(text, src, h.queue); };
        require(!invoke("function probe:late") && !h.queue.size() && h.queue.next_admission() == 1,
                "a failed late selector cancels earlier placements");
        src.pending_scores = true;
        require(!invoke("execute unless entity @a[scores={S=0}] run setblock 1 2 3 stone") &&
                !invoke("function probe:first") && !h.queue.size(), "do not invert unavailable scores");
        src.pending_scores = false;
        const auto result = invoke("function probe:first");
        require(result && result->last_read && *result->last_read == 6 && result->admissions == 3 &&
                h.queue.size() == 3 && board.image() == before, "the plan alone sees its current prefix");
        require(!invoke("execute unless entity @a[scores={S=3}] run setblock 1 2 3 stone") &&
                h.queue.size() == 3, "a separate command cannot read the queue as a completed update");
        for (const auto& command : h.queue.drain())
            require(board.apply(std::get<ScoreMutation>(command.body)).has_value(), "real normalized mutation");
        require(board.get({"bob", "S"}) == 6 && !board.get({"Alice", "S"}), "replay needs no selector state");
    }
}

CIRCUIT_TEST("execute groups retain every original branch and apply each modifier before the action") {
    using Reply = server::CommandReport::Reply;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const server::Functions functions;
        std::map<std::string, std::int32_t> rules;
        std::array online{server::CommandPlayer{{2, 1}, "Alice", {0.5, 2., 0.5}, 1},
                          server::CommandPlayer{{1, 2}, "bob", {-1.5, 3., 0.5}, 0}};
        server::Scoreboard board;
        require(board.create("S") && board.set({"shared", "S"}, 0), "known starting score");
        server::CommandSource source{{0, 2, 0}, h.bundle, {}, rules, *h.engine, 0, 1, false, level,
                                      &board, {true, "Alice", online}};
        const auto run = [&](std::string_view cmd) { return functions.execute(cmd, source, h.queue); };
        for (auto command : {"execute as @n[type=player,limit=2] run setblock 1 2 3 stone",
                             "execute at @p[limit=2] run setblock 1 2 3 stone",
                             "execute at @a run setblock 1 2 3 stone"}) {
            const auto result = run(command);
            require(result && result->reply == Reply::group && result->admissions == 2 &&
                    h.queue.drain().size() == 2, "do not coalesce repeated writes to the same position");
        }
        require(run("execute if entity @s[name=offline] at @a run setblock 1 2 3 stone").value().reply == Reply::skipped &&
                run("execute as @a if entity @s[name=bob]").value().reply == Reply::passed &&
                run("execute as @a if entity @s[name=other]").value().reply == Reply::failed &&
                run("execute as @a[name=offline] run setblock ~ ~ ~ stone").value().reply == Reply::skipped &&
                !h.queue.size(), "empty groups, empty conditions and terminal tests stay separate");
        const auto result = run("execute as @a at @s run setblock ~ ~1 ~ glass");
        auto changes = h.queue.drain();
        require(result && result->steps == 2 && changes.size() == 2 &&
                std::get<SetBlock>(changes[0].body).pos == BlockPos{0, 3, 0} &&
                std::get<SetBlock>(changes[1].body).pos == BlockPos{-2, 4, 0}, "admission order and per-player origins");
        const auto simultaneous = run("execute as @a if score shared S matches 0 run scoreboard players add shared S 1");
        require(simultaneous && simultaneous->admissions == 2 && simultaneous->reply == Reply::group &&
                simultaneous->last_score == h.queue.next_admission() - 1 && h.queue.drain().size() == 2 &&
                board.get({"shared", "S"}) == 0, "both sibling guards see the same unmodified score");

        const auto next = h.queue.next_admission();
        constexpr auto group = "execute as @a at @a run scoreboard players add @s S 1";
        rules["maxCommandForkCount"] = 3;
        require(!run(group), "enforce the maximum active group after each modifier");
        rules["maxCommandForkCount"] = 4;
        rules["maxCommandChainLength"] = 3;
        require(!run(group), "expanded actions count against the chain");
        rules["maxCommandChainLength"] = 4;
        h.queue = CommandQueue(3, next);
        require(!run(group) && h.queue.next_admission() == next && !h.queue.size(), "the group cannot partially fit");
        h.queue = CommandQueue(4, next);
        require(run(group).value().admissions == 4, "both limits and queue capacity can be met exactly");
        changes = h.queue.drain();
        for (std::size_t i = 0; i < changes.size(); ++i)
            require(changes[i].admission == next + i && std::get<ScoreMutation>(changes[i].body) ==
                    ScoreMutation{ScoreMutation::Add{{online[i / 2].name, "S"}, 1}}, "outer actor before inner position");
        const auto end = h.queue.next_admission();
        online[1].positioned = false;
        require(!run("execute at @a run setblock ~ ~ ~ stone") &&
                !run("execute as @a[sort=nearest] run setblock ~ ~ ~ stone"), "unsettled targets");
        online[1].positioned = true;
        source.sender.allowed = false;
        require(!run(group), "the selected players cannot supply permission");
        source.sender.allowed = true;
        source.level = DimensionId::the_end;
        require(!run(group), "do not borrow another dimension's player set");
        Host old(version, player_rules);
        const server::CommandSource legacy{{}, old.bundle, {}, rules, *old.engine, 0, 1, false, level,
                                           nullptr, {true, "Alice", online}};
        require(!functions.execute("execute as @a run setblock 1 2 3 stone", legacy, h.queue) &&
                h.queue.next_admission() == end && !h.queue.size(), "no extension to earlier rules");
    }
}

CIRCUIT_TEST("forked function tags inherit an isolated actor and commit together or not at all") {
    FunctionPack pack;
    pack.add("skipped", "execute if entity @s[name=unknown] as @a run setblock 1 2 3 stone\n");
    pack.add("leaf", "scoreboard players add @s S 1\nscoreboard players get @s S\n");
    pack.write("data/probe/tags/function/all.json", R"({"values":["probe:leaf"]})");
    pack.add("batch", "execute as @a run function #probe:all\nscoreboard players add @s S 2\n");
    pack.add("late", "scoreboard players add @s S 9\nexecute if entity @s[name=bob] at offline run time set noon\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const auto data = pack.load(version, portal_rules);
        const auto fingerprint = data->fingerprint();
        std::map<std::string, std::int32_t> rules;
        const std::array online{server::CommandPlayer{{2, 1}, "Alice", {}, 1},
                                server::CommandPlayer{{1, 2}, "bob", {}, 0}};
        server::Scoreboard board;
        require(board.create("S").has_value(), "objective for two actors");
        server::CommandSource source{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                      &board, {true, "Alice", online}};
        const auto run = [&](std::string_view cmd) { return data->functions.execute(cmd, source, h.queue); };
        require(run("function probe:skipped").value().skipped == 1, "empty conditions bypass valid group selection");
        require(!run("execute as @a run function probe:late") && !h.queue.size() &&
                h.queue.next_admission() == 1 && board.size() == 0,
                "one invalid actor cancels all prior placements, score changes and reads");
        const auto result = run("function probe:batch");
        const auto changes = h.queue.drain();
        require(result && result->reads == 2 && result->last_read && *result->last_read == 1 &&
                changes.size() == 3 && board.size() == 0, "read the tentative result of each tag call");
        require(std::get<ScoreMutation>(changes[0].body) == ScoreMutation{ScoreMutation::Add{{"Alice", "S"}, 1}} &&
                std::get<ScoreMutation>(changes[1].body) == ScoreMutation{ScoreMutation::Add{{"bob", "S"}, 1}} &&
                std::get<ScoreMutation>(changes[2].body) == ScoreMutation{ScoreMutation::Add{{"Alice", "S"}, 2}},
                "restore the caller for a sibling function line");
    }
}

CIRCUIT_TEST("group execution reports admission once and later reads follow the last resolved player") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{1, 6}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        h.tick();
        h.command("scoreboard objectives add S dummy");
        h.tick();
        const auto chat = h.packet("system_chat");
        std::size_t offset{};
        h.selected({});
        h.selected(peer->id(), offset, {});
        h.command("execute as @a run scoreboard players set @s S 4");
        h.command("scoreboard players get bob S");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto summary = h.wire.system_chat(protocol::nbt::colored_text(
            "Queued 2 changes, processed 0 score queries and 0 clock operations, skipped 0 branches.", "gray"));
        require(h.selected({chat}) == std::vector<Bytes>{summary} && h.queue.size() == 2 &&
                !Scoreboard::restore(h.engine->score_snapshot().image())->get({"bob", "S"}),
                "admission is immediate and does not imply an executed write");
        h.tick();
        require(h.selected({chat}) == std::vector<Bytes>{h.wire.system_chat(protocol::nbt::text("bob has 4 [S]"))} &&
                h.selected(peer->id(), offset, {chat}).empty(), "one deferred read for the authenticated caller");
        const auto before = h.queue.next_admission();
        h.command("execute as @a run scoreboard players get @s S");
        h.tick();
        const auto reads = h.wire.system_chat(protocol::nbt::colored_text(
            "Queued 0 changes, processed 2 score queries and 0 clock operations, skipped 0 branches.", "gray"));
        require(h.queue.next_admission() == before && h.selected({chat}) == std::vector<Bytes>{reads},
                "pure group lookups never enter the command stream");
        h.tick();
        require(h.selected({chat}).empty() && h.selected(peer->id(), offset, {chat}).empty(),
                "a later publication repeats neither the summary nor the result");
    }
}
} // namespace
} // namespace circuit::test::avatar
