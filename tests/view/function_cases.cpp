// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include "../../src/view/command_feedback.hpp"
#include "../../src/server/storage_edit.hpp"
#include <circuit/contracts/replay.hpp>
#include "../../app/world.hpp"
#include "../../src/server/item_predicate.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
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

CIRCUIT_TEST("nested inventory conditions validate the full chain and use the earlier score preview") {
    FunctionPack pack;
    pack.add("inner", "execute if items entity @s weapon.mainhand stick[count=4] run setblock 1 2 3 glass");
    pack.add("outer", "scoreboard players set bob S 2\nexecute as @a[scores={S=2}] run function probe:inner");
    pack.add("missing", "setblock 9 2 3 stone\nexecute unless items entity @a[name=none] weapon * run setblock 1 2 3 stone");
    pack.add("later", "setblock 9 2 3 stone\nexecute unless items entity @a inventory.* stick run setblock 1 2 3 stone");
    pack.write("data/probe/tags/item/sticks.json", R"({"values":["minecraft:stick"]})");
    pack.add("check", "execute if items entity @a weapon #probe:sticks run setblock 2 3 4 glass");
    pack.add("bad", "execute if entity @a[name=none] if items entity bob weapon stick[count=] run setblock 1 2 3 glass");
    pack.add("tag", "execute unless items entity @a inventory.* #probe:absent run setblock 1 2 3 glass");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(data->functions.size() == 5 && !pack.load(version)->functions.size(), "validate at load under each rule set");
        Host h(version, portal_rules);
        const std::array online{server::CommandPlayer{{1, 1}, "Alice", {}, 1}, server::CommandPlayer{{1, 2}, "bob", {}, 0}};
        const auto fingerprint = data->fingerprint();
        const std::map<std::string, std::int32_t> rules;
        server::Scoreboard board;
        require(board.create("S").has_value(), "create the objective");
        server::CommandSource source{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                     &board, {true, "Alice", online}};
        const auto invoke = [&](std::string_view text) { return data->functions.execute(text, source, h.queue); };
        require(!invoke("function probe:later"), "no inventory capability");
        bool ready{};
        source.inspect = [&](PlayerKey key, const server::ItemSlots& slots,
                             const server::ItemMatcher& match) -> std::optional<int> {
            if (key == online[1].key && !ready) return {};
            gameplay::PlayerInventory inv{};
            inv.slots[36] = {items::stick, key == online[1].key ? std::uint8_t{4} : std::uint8_t{3}};
            return slots.count(inv, 0, match);
        };
        require(!invoke("function probe:bad") && !invoke("function probe:tag") && !invoke("function probe:later") &&
                !invoke("function probe:outer") && !h.queue.size() && h.queue.next_admission() == 1,
                "neither an inaccessible target nor malformed input can authorize a partial chain");
        ready = true;
        source.sender.allowed = false;
        require(!invoke("function probe:later") && !h.queue.size(), "authority belongs to the source");
        source.sender.allowed = true;
        for (const auto text : {"execute unless items entity bob inventory.27 *", "execute if items block 1 2 3 hotbar.0 *",
                                "execute unless items entity @e weapon *", "execute if items entity @a weapon * extra",
                                "execute if items entity @a weapon", "execute if items entity @a weapon #probe:absent"})
            require(!invoke(text), text);
        require(!invoke("function probe:missing") && !h.queue.size() && h.queue.next_admission() == 1,
                "an absent target cannot authorize or partly enqueue an inverted chain");
        const auto result = invoke("execute if items entity @a hotbar.* stick").value();
        const auto inverted = invoke("execute unless items entity @a weapon stick").value();
        require(result.items && result.items->counts == std::vector{7} && !result.items->unless &&
                result.reply == server::CommandReport::Reply::passed && inverted.items &&
                inverted.items->counts == std::vector{7} && inverted.items->unless && inverted.reply == server::CommandReport::Reply::failed &&
                !h.queue.size() && !board.size(), "count matching items without creating a command");
        require(!invoke("function probe:check") && !h.queue.size(), "no borrowed tag survives compilation");
        source.packs = &data->packs.value();
        const auto tagged = invoke("execute if items entity @a weapon #probe:sticks").value();
        const auto admitted = invoke("function probe:check");
        require(tagged.items && tagged.items->counts == std::vector{7} && admitted && admitted->writes == 1 &&
                h.queue.size() == 1, "runtime binding of the selected pack in direct and nested conditions");
        h.queue = CommandQueue{1, 1};
        require(!invoke("function probe:outer") && !h.queue.size() && h.queue.next_admission() == 1, "capacity preflight");
        h.queue = CommandQueue{2, 1};
        const auto report = invoke("function probe:outer").value();
        const auto changes = h.queue.drain();
        require(report.admissions == 2 && report.writes == 1 && !report.items &&
                contracts::holds_alternative<ScoreMutation>(changes.at(0).body) &&
                contracts::get<SetBlock>(changes.at(1).body).pos == BlockPos{1, 2, 3} && !board.size(),
                "nested reads use the selected actor and never publish the preview");
    }
}

CIRCUIT_TEST("the command inventory work limit counts every player in every fork before submission") {
    Host h("java-1.21.8", portal_rules);
    const std::map<std::string, std::int32_t> rules;
    std::vector<std::string> names;
    std::vector<server::CommandPlayer> roster;
    names.reserve(69);
    for (std::size_t i = 0; i < 69; ++i) {
        names.push_back("p" + std::to_string(i));
        roster.push_back({{1, i}, names.back(), {}, 0});
    }
    server::CommandSource src{{}, h.bundle, {}, rules, *h.engine, 0, 1, false, level,
                              nullptr, {true, names.front(), roster}};
    src.inspect = [](auto, const auto&, const auto&) { return 1; };
    const server::Functions functions;
    constexpr auto command = "execute as @a if items entity @a inventory.* * run setblock 1 2 3 stone";
    CommandQueue fits;
    src.sender.online = std::span{roster}.first(68);
    const auto ok = functions.execute(command, src, fits);
    require(ok && fits.size() == 68, "68 squared visits to a selector and 27 slots fit");
    src.sender.online = roster;
    const auto result = functions.execute(command, src, h.queue);
    require(!result && result.error() == "Too many inventory checks." && !h.queue.size() && h.queue.next_admission() == 1,
            "the full Cartesian product is charged before writes");
}

CIRCUIT_TEST("configured spawners require a complete single-species command in v15") {
    constexpr auto shape = R"({SpawnData:{entity:{id:"minecraft:cow"}},Delay:1s,MinSpawnDelay:200s,MaxSpawnDelay:200s,SpawnCount:4s,SpawnRange:4s,RequiredPlayerRange:16s,MaxNearbyEntities:6s})";
    const std::string command = std::string("setblock 14 -59 6 spawner") + shape;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto reject = [&](const std::string& text, DimensionId dimension = level) {
            const auto first = h.queue.next_admission();
            require(!server::enqueue_placement(server::command_words(text), {}, h.bundle, h.queue, dimension) &&
                    !h.queue.size() && first == h.queue.next_admission(), text);
        };
        const auto accept = [&](const std::string& text, DimensionId dimension) {
            require(server::enqueue_placement(server::command_words(text), {}, h.bundle, h.queue, dimension), text);
            const auto writes = h.queue.drain();
            require(writes.size() == 1 && writes.front().dimension == dimension &&
                    contracts::get<SetBlock>(writes.front().body).spawner, "a cage in its own dimension");
        };
        const std::string high = std::string("setblock 14 64 6 spawner") + shape;
        accept(high, DimensionId::the_nether);
        accept(high, DimensionId::the_end);
        reject(command, DimensionId::the_nether); // below its lowest block
        reject(std::string("fill 14 -59 6 14 -59 6 spawner") + shape);
        reject(std::string("setblock 14 -59 6 stone") + shape);
        reject(command + " replace");
        reject(command + "}");
        reject("setblock 14 -59 6 spawner{}");
        constexpr std::pair<const char*, const char*> rejected[]{
                 {"cow", "player"}, {"cow", "Cow"}, {"cow", "cow\\n"}, {"cow", "cow\",NoAI:1b,id:\"minecraft:cow"},
                 {"cow", "cow\",Age:1,id:\"minecraft:cow"}, {"SpawnData", "SpawnPotentials"}, {"Delay:1s,", ""},
                 {"Delay:1s", "Delay:1s,Delay:2s"}, {"Delay:1s", "Delay:32768s"}, {"Delay:1s", "Delay:-2s"},
                 {"Delay:1s", "Delay:01s"}, {"Delay:1s", "Delay:1"}, {"Delay:1s", "Delay:1s,extra:0b"}, {"Delay:1s", "Delay:1s, "},
                 {"MinSpawnDelay:200s", "MinSpawnDelay:201s"}, {"SpawnCount:4s", "SpawnCount:17s"},
                 {"SpawnRange:4s", "SpawnRange:0s"}, {"RequiredPlayerRange:16s", "RequiredPlayerRange:33s"},
                 {"MaxNearbyEntities:6s", "MaxNearbyEntities:65s"}, {"MaxNearbyEntities:6s", "MaxNearbyEntities:6s,"}};
        for (const auto& [before, after] : rejected) {
            auto line = command;
            reject(line.replace(line.find(before), std::string_view(before).size(), after));
        }
        h.command(command);
        h.command("setblock ~ ~1 ~ minecraft:spawner");
        h.command("fill 14 -59 6 14 -59 6 spawner");
        h.sessions.process(h.network, h.out, *h.engine);
        const auto records = h.queue.drain();
        require(records.size() == 3, "both plain forms and a configured spawner");
        const auto& first = contracts::get<SetBlock>(records[0].body);
        const auto block = gameplay::registry::find_block(h.bundle.schema.content_release, "spawner").value();
        const auto state = BlockState::registered(gameplay::registry::block(block).default_state);
        require(first == SetBlock{{14,-59,6}, state.raw(), {}, true,
                                 PassiveSpawner{AnimalSpecies::cow, 1, 200, 200, 4, 6, 16, 4}},
                "the complete observed command, including timing and range");
        for (auto i : {1, 2}) {
            const auto& plain = contracts::get<SetBlock>(records[i].body);
            require(plain.state == first.state && plain.command_placement && !plain.spawner, "no implicit cage data");
        }
        for (const auto rules : {identity_rules, player_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            require(!server::enqueue_placement(server::command_words(command), {}, bundle, h.queue) && !h.queue.size(),
                    "old inputs cannot carry cage data");
        }
        const auto plan = [&](const std::string& text) -> std::optional<SetBlock> {
            if (!server::enqueue_placement(server::command_words(text), {}, h.bundle, h.queue, level)) return {};
            return contracts::get<SetBlock>(h.queue.drain().at(0).body);
        };
        const auto mixed = plan(R"(setblock 14 -59 6 spawner{Delay:3s,SpawnData:{entity:{id:cow}},SpawnPotentials:[{weight:1,data:{entity:{id:pig}}},{weight:3,data:{entity:{id:"minecraft:zombie",IsBaby:1b,NoAI:1b},custom_spawn_rules:{block_light_limit:[0,7],sky_light_limit:{min_inclusive:2,max_inclusive:9}}}}]})");
        require(mixed && mixed->spawner == PassiveSpawner{AnimalSpecies::cow, 3, 200, 800, 4, 6, 16, 4} && mixed->plan &&
                mixed->plan->current.creature.id == "minecraft:cow" && mixed->plan->potentials.size() == 2, "candidates and defaults");
        const auto& last = mixed->plan->potentials[1];
        require(last.weight == 3 && last.data.creature.baby && last.data.creature.no_ai &&
                last.data.light == contracts::cage_plan::LightRule{0, 7, 2, 9}, "data and light of a candidate");
        const auto open = plan(R"(setblock 14 -59 6 spawner{SpawnPotentials:[{weight:1,data:{entity:{id:pig}}}]})");
        require(open && open->plan && !open->plan->drawn() && open->spawner->species == AnimalSpecies::pig, "drawn at the first pulse");
        for (const auto* bad : {"{SpawnPotentials:[]}", "{SpawnPotentials:[{weight:0,data:{entity:{id:pig}}}]}",
                                "{SpawnPotentials:[{weight:1,data:{entity:{id:warden}}}]}",
                                "{SpawnPotentials:[{weight:1,data:{entity:{id:pig,NoAI:1b}}}]}",
                                "{SpawnPotentials:[{weight:1,data:{entity:{id:zombie,Health:7f}}}]}",
                                "{SpawnPotentials:[{weight:1,data:{entity:{id:pig},custom_spawn_rules:{sky_light_limit:16}}}]}"})
            reject(std::string("setblock 14 -59 6 spawner") + bad);
        for (auto kind : gameplay::spawner_kinds) {
            if (gameplay::animal_species(kind)) continue;
            auto expanded = command;
            expanded.replace(expanded.find("minecraft:cow"), std::string_view("minecraft:cow").size(), gameplay::entity_kind_name(kind));
            auto raised = expanded;
            raised.replace(raised.find("-59"), 3, "64");
            accept(raised, DimensionId::the_nether);
            accept(raised, DimensionId::the_end);
            h.command(expanded);
            h.sessions.process(h.network, h.out, *h.engine);
            const auto writes = h.queue.drain();
            require(writes.size() == 1, "one direct mob spawner placement");
            const auto& configured = contracts::get<SetBlock>(writes.front().body);
            auto expected = first;
            require(gameplay::set_spawner_target(*expected.spawner, kind) && configured == expected,
                    "a change of the canonical species id preserves every other field");
        }
        Host guest(version, portal_rules);
        guest.join();
        guest.tick();
        guest.command(command);
        guest.sessions.process(guest.network, guest.out, *guest.engine);
        require(!guest.queue.size(), "local commands disabled");
    }
}

CIRCUIT_TEST("spawner functions preserve properties, reject malformed resources and plan writes atomically") {
    FunctionPack pack;
    const auto cage = [](std::string_view name) {
        return std::string("setblock ~1 ~ ~ minecraft:spawner{MaxNearbyEntities:2s,MinSpawnDelay:2s,MaxSpawnDelay:9s,") +
               "SpawnData:{entity:{id:\"minecraft:" + std::string(name) +
               "\"}},Delay:-1s,RequiredPlayerRange:8s,SpawnCount:3s,SpawnRange:5s}";
    };
    pack.add("pig", cage("pig"));
    pack.add("all", "setblock ~ ~ ~ stone\n" + cage("sheep") + "\nfunction probe:pig\n" + cage("chicken"));
    pack.add("bad", "setblock ~ ~ ~ stone\n" + cage("unknown"));
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const auto data = pack.load(version, portal_rules);
        require(data->functions.size() == 2 && pack.load(version)->functions.size() == 0, "load-time validation");
        const auto fingerprint = data->fingerprint();
        const std::map<std::string, std::int32_t> rules;
        server::CommandSource src{{3, 5, 2}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level};
        const auto invoke = [&](std::string_view cmd) { return data->functions.execute(cmd, src, h.queue); };
        h.queue = CommandQueue{3, 15};
        require(!invoke("function probe:bad") && !invoke("function probe:all") &&
                h.queue.next_admission() == 15 && !h.queue.size(), "no partial writes on invalid input or capacity");
        h.queue = CommandQueue{4, 15};
        src.level = DimensionId::the_end;
        require(!invoke("function probe:bad") && !h.queue.size() && h.queue.next_admission() == 15,
                "a late cage cannot leak an earlier plain write in another dimension");
        require(invoke("function probe:all").value().writes == 4 &&
                std::ranges::all_of(h.queue.drain(), [&](const auto& c) { return c.dimension == src.level; }),
                "cages of a function in the End");
        h.queue = CommandQueue{4, 15};
        src.level = level;
        const auto report = invoke("function probe:all").value();
        const auto commands = h.queue.drain();
        require(report.writes == 4 && report.admissions == 4 && commands.size() == 4, "one command per placement");
        std::size_t index = 1;
        for (auto species : {AnimalSpecies::sheep, AnimalSpecies::pig, AnimalSpecies::chicken}) {
            const auto& set = contracts::get<SetBlock>(commands[index++].body);
            require(set.pos == BlockPos{4, 5, 2} && set.command_placement &&
                    set.spawner == PassiveSpawner{species, -1, 2, 9, 3, 2, 8, 5}, "nested call keeps the typed shape");
        }
    }
}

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
        require(batch.size() == 1 && contracts::holds_alternative<ScoreMutation>(batch.front().body),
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
                contracts::get<SetBlock>(writes[0].body).pos == BlockPos{0, 5, 0} &&
                contracts::get<SetBlock>(writes[3].body).pos == BlockPos{-3, 10, 0} &&
                contracts::get<SetBlock>(writes[5].body).pos == BlockPos{1, 5, 0}, "position, negative floor and caller restoration");
        require(contracts::get<ScoreMutation>(writes[1].body) == ScoreMutation{ScoreMutation::Set{{"bob", "S"}, 5}} &&
                contracts::get<ScoreMutation>(writes[2].body) == ScoreMutation{ScoreMutation::Add{{"Alice", "S"}, 2}} &&
                contracts::get<ScoreMutation>(writes[4].body) == ScoreMutation{ScoreMutation::Add{{"bob", "S"}, 4}} &&
                board.size() == 0, "admissions own resolved names and never a selector");
        const auto folded = invoke("execute as bob at @s if entity @s[distance=0] run scoreboard players get @s S");
        require(folded && folded->query && folded->query->holder == "bob", "the next modifier observes the previous one");
    }
}

CIRCUIT_TEST("execute positions keep fractions until block access and scale after selected axes are floored") {
    using Reply = server::CommandReport::Reply;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const server::Functions functions;
        const std::map<std::string, std::int32_t> rules;
        const std::array online{server::CommandPlayer{{1, 1}, "alice", {8.5, -60, 6.5}, 1},
                                server::CommandPlayer{{1, 2}, "bob", {9.5, -60, 6.5}, 0},
                                server::CommandPlayer{{1, 3}, "carol", {5.5, -60, 6.5}, 0}};
        server::CommandSource source{{8, -60, 6}, h.bundle, {}, rules, *h.engine, 0, 1, false, level,
                                     nullptr, {true, "alice", online}};
        const auto run = [&](std::string_view text) { return functions.execute(text, source, h.queue); };
        // Three stationary players in both releases. Horizontal integer
        // literals are centered, decimal literals and offsets are exact.
        for (auto line : {"execute positioned 8 -60 6 if entity @s[distance=0]",
                          "execute positioned 8.5 -60 6.5 if entity @s[distance=0]",
                          "execute positioned ~1 ~ ~ if entity @a[name=bob,distance=0]",
                          "execute positioned ~.75 ~-.5 ~ positioned ~.25 ~.5 ~ if entity @a[name=bob,distance=0]",
                          "execute align xz positioned ~.5 ~ ~.5 if entity @s[distance=0]",
                          "execute positioned 8.25 -59.75 6.1 align zyx positioned ~.5 ~ ~.5 if entity @s[distance=0]",
                          "execute align z positioned ~ ~ ~.5 if entity @s[distance=0]",
                          "execute positioned as bob if entity @s[name=alice,distance=1]",
                          "execute as bob positioned as @s if entity @s[name=bob,distance=0]",
                          "execute positioned as @a if entity @s[distance=0]",
                          "execute in the_nether positioned as bob if dimension the_nether"})
            require(run(line).value().reply == Reply::passed, line);
        require(run("execute positioned 8.0 -60 6.0 if entity @s[distance=0]").value().reply == Reply::failed &&
                run("execute in the_nether at bob if dimension the_nether").value().reply == Reply::failed &&
                run("execute positioned as @a[name=absent] if entity @s").value().reply == Reply::skipped,
                "distinct literal positions, levels and empty groups");
        const auto placement = [&](std::string_view text, BlockPos expected) {
            const auto result = run(text);
            const auto writes = h.queue.drain();
            require(result && result->writes == 1 && writes.size() == 1 && writes[0].dimension == level &&
                    contracts::get<SetBlock>(writes[0].body).pos == expected, text);
        };
        placement("execute positioned -1 -58 -2 positioned ~.5 ~ ~.5 run setblock ~ ~ ~ glass", {0, -58, -1});
        placement("execute positioned -1.25 -58.1 4.8 align xy positioned ~.5 ~.9 ~.5 run setblock ~ ~ ~ glass", {-2, -59, 5});
        placement("execute positioned -1.25 -58.1 4.8 positioned ~.5 ~.9 ~.5 run setblock ~ ~ ~ glass", {-1, -58, 5});
        placement("execute in the_nether positioned -1 63 1 in overworld run setblock ~ ~ ~ glass", {-4, 63, 12});
        placement("execute in the_nether positioned -1 63 1 align xz in overworld run setblock ~ ~ ~ glass", {-8, 63, 8});
        placement("execute in the_nether positioned as bob in overworld run setblock ~ ~ ~ glass", {76, -60, 52});
        require(run("execute positioned as @a run setblock ~ ~2 ~ glass").value().writes == 3, "three origins");
        const auto writes = h.queue.drain();
        for (std::size_t i = 0; i < online.size(); ++i) {
            auto expected = block_of(online[i].position);
            expected.y += 2;
            require(writes.at(i).dimension == level && contracts::get<SetBlock>(writes[i].body).pos == expected,
                    "independent destinations in roster order");
        }
    }
}

CIRCUIT_TEST("execute origin changes retain unresolved axes and cannot authorize or admit a partial group") {
    FunctionPack pack;
    pack.add("move", "execute align x positioned ~.75 ~ ~ run setblock ~ ~ ~ stone\nsetblock ~ ~ ~ glass");
    pack.add("entry", "execute positioned as @a positioned ~.5 ~ ~ run function probe:move");
    pack.add("bad", "setblock 1 2 3 glass\nexecute unless entity @s align xxx run time set noon");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const auto data = pack.load(version, portal_rules);
        const auto fingerprint = data->fingerprint();
        std::map<std::string, std::int32_t> rules;
        std::array online{server::CommandPlayer{{1, 1}, "alice", {8.5, 2, 6.5}, 1},
                          server::CommandPlayer{{1, 2}, "bob", {-1.25, 2, 6.5}, 0}};
        server::CommandSource source{{8, 2, 6}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                     nullptr, {true, "alice", online}};
        const auto run = [&](std::string_view text) { return data->functions.execute(text, source, h.queue); };
        for (auto bad : {"execute align xx if entity @s", "execute align Y if entity @s", "execute align",
                         "execute align xyzz run time set noon", "execute positioned ~.1 ~ nan run time set noon",
                         "execute positioned as", "execute positioned as @e if entity @s",
                         "execute positioned 1e4 2 3 run setblock ~ ~ ~ glass", "execute positioned as Nobody if entity @s",
                         "execute positioned 30000000 2 3 run time set noon",
                         "execute positioned 1 ~9999999999 2 run setblock ~ ~ ~ glass", "function probe:bad"})
            require(!run(bad), bad);
        source.sender.allowed = false;
        require(!run("function probe:entry"), "positioned as never borrows permission");
        source.sender.allowed = true;
        online[1].positioned = false;
        require(!run("function probe:entry"), "a pending second target cancels earlier writes");
        online[1].positioned = true;
        source.moving = true;
        require(!run("execute align xz positioned ~ 2 ~ run setblock ~ ~ ~ stone") &&
                !run("execute positioned 1 ~ 1 align y unless entity @s[distance=0]"),
                "rounding cannot settle unknown axes");
        source.moving = false;
        rules["maxCommandForkCount"] = 1;
        require(!run("function probe:entry") && !h.queue.size() && h.queue.next_admission() == 1,
                "no side effects on syntax, authority, motion or expansion failure");
        rules["maxCommandForkCount"] = 2;
        require(run("function probe:entry").value().writes == 4, "the same group fits at the exact limit");
        const auto writes = h.queue.drain();
        require(writes.size() == 4 && contracts::get<SetBlock>(writes[0].body).pos == BlockPos{9, 2, 6} &&
                contracts::get<SetBlock>(writes[1].body).pos == BlockPos{9, 2, 6} &&
                contracts::get<SetBlock>(writes[2].body).pos == BlockPos{-1, 2, 6} &&
                contracts::get<SetBlock>(writes[3].body).pos == BlockPos{-1, 2, 6}, "each nested line restores its origin");
        source.moving = true;
        require(run("execute positioned 8 ~ 6 positioned ~ -60 ~ if entity @s[name=alice]").has_value(),
                "absolute coordinates resolve independent axes");
        Host legacy(version, player_rules);
        const server::Functions old;
        const server::CommandSource prior{{}, legacy.bundle, {}, rules, *legacy.engine, 0, 1, false, level,
                                          nullptr, {true, "alice", online}};
        for (auto line : {"execute positioned as bob run time set noon", "execute align x run time set noon",
                          "execute positioned 1.5 2 1 run setblock 3 2 1 stone"})
            require(!old.execute(line, prior, legacy.queue) && !legacy.queue.size(), "legacy grammar stays closed");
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
                          "execute if entity @s[name=offline] at @e[bad=1] run setblock 1 2 3 stone"})
            require(!invoke(line), line);
        // Official servers read the rest and run it for nobody (tests/fixtures/commands/empt-*.txt).
        require(invoke("execute if entity @s[name=offline] at @e run setblock 1 2 3 stone").value().reply == Reply::skipped &&
                h.queue.next_admission() == next, "no source is left to ask for entities");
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
            require(board.apply(contracts::get<ScoreMutation>(all[i].body)).has_value(), "ordinary mutation");
        require(board.get({"Alice", "S"}) == 9 && board.get({"bob", "S"}) == 24 &&
                contracts::get<SetBlock>(all.back().body).pos == BlockPos{1, 2, 3}, "same simulation and planning order");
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
                        contracts::get<SetBlock>(write.body) == SetBlock{pos, block.raw(), {}, rules == player_rules},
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
                require(contracts::get<SetBlock>(selected.front().body).state == blocks::piston(Direction::up).raw(),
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
    pack.add("wide", "fill 0 0 0 4194304 0 0 stone");
    pack.add("out", "setblock 0 320 3 stone");
    pack.add("loop", "function probe:other");
    pack.add("other", "function probe:loop");
    pack.add("recur", "function probe:good\nfunction probe:loop");
    pack.add("not_utf8", std::string("# ") + static_cast<char>(0xff));
    pack.add("zero", std::string(1, '\0'));
    pack.add("long", std::string(2000001, '#'));
    pack.add("empty", "  # allowed\n");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version);
        const auto report = server::describe(*data);
        // A function that calls itself or a broken one is only found out when it runs.
        require(data->functions.size() == 6 && report.contains("functions available: 6") &&
                report.contains("function probe:bad disabled (line 2") && !report.contains("function probe:loop"),
                "load reports failures and leaves independent programs available");
        Host h(version, player_rules, nullptr, 1, true, data);
        h.join();
        h.tick();
        const auto chat = h.packet("system_chat");
        h.selected({chat});
        const auto first = h.queue.next_admission();
        for (auto id : {"bad", "unknown", "macro", "slash", "invalid", "wide", "out", "loop", "other", "recur",
                        "not_utf8", "zero", "long", "missing", "../good", "good with data", "GOOd", ""}) {
            h.command(std::string("function probe:") + id);
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            require(h.queue.size() == 0 && h.queue.next_admission() == first && h.selected({chat}).size() == 1, id);
        }
        h.command("function probe:empty");
        h.command("function probe:caller"); // its second line calls nothing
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
    for (int i = 2; i <= 64; ++i)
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
        require(!run("probe:depth64") && !run("probe:repeat12") && !run("probe:excess"), "depth or instruction limit exceeded");
        for (const auto* name : {"probe:repeat11", "probe:exact"}) {
            const auto result = invoke(name, bundle, data->fingerprint(), {});
            require(result && result->writes == 0, std::string("bounded repeated calls: ") + (result ? "" : result.error()));
        }
        require(!run("probe:spill") && !run("probe:oversize"), "no partial effects before a dynamic failure");
        require(!run("probe:pair", {{"maxCommandChainLength", 3}}) &&
                !run("probe:pair", {{"commandModificationBlockLimit", 3}}), "check effective limits on each invocation");
        require(!run("probe:pair") && queue.size() == 1 && queue.next_admission() == 102, "five writes need five free slots");
        require(run("probe:depth63").value() == 1 && queue.next_admission() == 103, "depth 64 is allowed");
        const auto writes = queue.drain();
        require(writes.size() == 2 && writes[0].admission == 101 && writes[1].admission == 102 &&
                contracts::get<SetBlock>(writes[0].body).pos == BlockPos{3, 3, 3}, "failed calls preserve prior work");
        require(run("probe:pair", {{"maxCommandChainLength", 4}, {"commandModificationBlockLimit", 4}}).value() == 5,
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
        // A call may name a function that is not there or calls itself.
        require(data->functions.size() == 2 && data->functions.notes().size() == 2, "all branches must compile");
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
        // A call that would never end is fine behind a test that fails.
        h.command("execute if block 1 1 1 stone run function probe:loop");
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
        require(writes.size() == 5 && contracts::get<SetDayTime>(writes[0].body).time == 1000 &&
                contracts::get<SetDayTime>(writes[1].body).time == 1010 &&
                contracts::get<SetWeather>(writes[2].body) == SetWeather{WeatherKind::rain, 20} &&
                contracts::get<SetBlock>(writes[3].body).pos == BlockPos{2, 3, 2} &&
                contracts::get<SetDayTime>(writes[4].body).time == 1012, "wall-clock independent program order");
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
        // The call of a tag counts once, whatever the number of its members
        // (tests/fixtures/commands/talk_costs-*).
        require(!invoke("function #probe:pair", 2) && !queue.size() && queue.next_admission() == 101,
                "the call counts in addition to the lines");
        const auto pair = invoke("function #probe:pair", 3);
        require(pair && pair->steps == 4 && pair->writes == 2 && pair->function == "#probe:pair", "budget at equality");
        require(!invoke("function probe:call") && queue.size() == 2 && queue.next_admission() == 103,
                "two tag calls overflow the remaining queue space without leaking a prefix");
        const auto original = queue.drain();
        require(original[0].admission == 101 && original[1].admission == 102 &&
                contracts::get<SetBlock>(original[0].body).pos == BlockPos{3, 0, 0} &&
                contracts::get<SetBlock>(original[1].body).pos == BlockPos{2, 0, 0}, "first-occurrence order is stable");
        require(!invoke("function probe:call", 7) && !queue.size(), "one call, one modifier, two tags and four lines");
        const auto repeated = invoke("function probe:call", 8);
        require(repeated && repeated->steps == 10 && repeated->writes == 4, "each explicit tag call executes again");
        const auto writes = queue.drain();
        require(writes.size() == 4 && contracts::get<SetBlock>(writes[0].body).pos == BlockPos{9, 2, -2} &&
                contracts::get<SetBlock>(writes[1].body).pos == BlockPos{8, 2, -2} &&
                contracts::get<SetBlock>(writes[2].body).pos == BlockPos{3, 0, 0} &&
                contracts::get<SetBlock>(writes[3].body).pos == BlockPos{2, 0, 0}, "positioned origin is scoped to one tag");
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
        require(report.contains("functions available: 5\n") && report.contains("function tags available: 4\n") &&
                report.contains("function probe:reject disabled (line 1"), "diagnostics separate programs from tags");
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        auto engine = function_engine(bundle);
        CommandQueue queue(4, 201);
        const auto invoke = [&](std::string_view command) {
            return data->functions.execute(command, {{}, bundle, data->fingerprint(), {}, *engine, 0, 201}, queue);
        };
        for (auto command : {"function #probe:loop",
                             "function probe:cycle", "function #probe:excess", "function #probe:absent",
                             "function #", "function ##good", "function #good extra", "function #../good"}) {
            require(!invoke(command) && !queue.size() && queue.next_admission() == 201, command);
        }
        // A member that does not load is left out.
        require(invoke("function #probe:mixed").value().writes == 1 && invoke("function probe:outer").value().writes == 2 &&
                queue.drain().size() == 3, "the valid members run");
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
        require(batch.size() == 3 && contracts::get<SetBlock>(batch[0].body).state == blocks::stone().raw() &&
                contracts::get<SetBlock>(batch[1].body).state == blocks::glass().raw() &&
                contracts::get<SetBlock>(batch[2].body).state == blocks::air().raw(), "nested first-occurrence order");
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
        require(contracts::get<SetBlock>(writes.at(0).body).pos == BlockPos{2, 2, 1}, "admitted in the final frame");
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
        const auto overflow = invoke(name, 20);
        require(!overflow && overflow.error().contains("queue") && !queue.size() && queue.next_admission() == 2,
                "a later tag member does not fit");
        queue = CommandQueue(5, 2);
        const auto stale = invoke("function probe:stale", 20);
        require(!stale && stale.error().contains("Retry") && !invoke("function probe:broken", 20) && !invoke(name, 3) &&
                !queue.size() && queue.next_admission() == 2, "no clock or placement prefix escaped");
        // One call, eight modifiers and two commands (tests/fixtures/commands/talk_costs-*).
        require(!invoke(name, 10) && !queue.size(), "each modifier counts");
        const auto ok = invoke(name, 11);
        require(ok && ok->steps == 4 && ok->writes == 3 && !invoke("execute unless loaded 99999 2 1", 1),
                (ok ? std::format("{} steps {} writes: ", ok->steps, ok->writes) : "refused: " + ok.error() + " ") + "a later invocation cannot inspect the previous input snapshot after a queued write");
        const auto writes = queue.drain();
        require(writes.size() == 3 && contracts::get<SetBlock>(writes[0].body).pos == BlockPos{2, 2, 1} &&
                contracts::get<SetBlock>(writes[1].body).pos == BlockPos{3, 2, 1} &&
                contracts::get<SetBlock>(writes[2].body).pos == BlockPos{1, 3, 2}, "sibling frames are independent");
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
                    contracts::get<SetDayTime>(batch[0].body).time == 1000 && batch[1].admission == first + 1 &&
                    contracts::get<SetBlock>(batch[1].body).pos == BlockPos{2, 3, 1}, "conditional time and placement stay ordered");
        }
    }
}

CIRCUIT_TEST("changed packs cannot renumber the recipe or pattern of a window that was saved open") {
    for (const auto field : {0, 1, 2}) {
        FunctionPack pack;
        pack.write("data/probe/tags/block/test.json", R"({"values":["minecraft:stone"]})");
        auto config = app::parse_config("floor-y=0\nseed=41\ngame-rule.spawnChunkRadius=0\n");
        config.world = pack.root / "world";
        config.packs.packs.push_back(pack.pack);
        using World = app::World;
        {
            World initial(config, World::Open::play);
            initial.advance();
            initial.save(initial.next_ticket(), World::SavePoint::shutdown);
        }
        {
            // A crash between a checkpoint and the next tick leaves no log.
            storage::PosixFilesystem files;
            storage::WorldDirectory saved(files, config.world, std::string(config.bundle().id), std::string(config.bundle().rules->id), config.entity_namespace);
            auto snapshot = saved.recover().value().value().checkpoint;
            auto& player = snapshot.state.players.emplace_back();
            player.player = {1, 2};
            if (field == 0) player.table_recipe = 3;
            if (field == 1) player.cutter_recipe = 3;
            if (field == 2) player.loom_pattern = 3;
            saved.checkpoint_columns(std::move(snapshot)).value();
        }
        pack.write("data/probe/tags/block/other.json", R"({"values":["minecraft:dirt"]})");
        bool refused = false;
        try {
            World changed(config, World::Open::existing);
        } catch (const std::runtime_error& error) {
            refused = std::string_view(error.what()).contains("saved open window");
        }
        require(refused, "another stack must not reinterpret the saved position");
        fs::remove(pack.pack / "data/probe/tags/block/other.json");
        World original(config, World::Open::existing);
        require(original.engine().dump().players.size() == 1, "the original packs still open the world");
    }
}

CIRCUIT_TEST("a scheduled function changes the start ticket, with and without command blocks") {
    FunctionPack pack;
    pack.add("rest", "gamerule spawnChunkRadius 0");
    for (const bool blocks : {false, true}) for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto config = app::parse_config("floor-y=0\nseed=41\ngame-rule.spawnChunkRadius=1\nplayer-rules=v15\n"
                                        "entity-namespace=6514614b-38ea-4024-b27d-e4754881f540\n");
        config.version = version;
        config.world = pack.root / std::format("world-{}-{}", version, blocks);
        config.command_blocks = blocks;
        config.packs.packs.push_back(pack.pack);
        app::World world(config, app::World::Open::play);
        world.advance();
        const auto starts = [&] {
            const auto state = world.engine().dump();
            return std::ranges::count(state.tickets, TicketType::start, &gameplay::Ticket::type);
        };
        require(starts() == 1, "the start ticket");
        StoredPlacement order;
        order.return_only = true;
        order.operation = ScheduleFunction{"probe:rest", false, 1, false};
        world.commands().admit(std::move(order)).value();
        for (int i = 0; i < 4; ++i) world.advance();
        require(gameplay::game_rule_value(config.bundle(), world.engine().dump().game_rules, "spawnChunkRadius") == 0, "the function ran");
        require(starts() == 0, "a radius of zero releases the columns");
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
    pack.add("bad", "scoreboard players set bob S 2\nscoreboard players add @a[scores={S=1,S}] S 1\n");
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
            require(board.apply(contracts::get<ScoreMutation>(command.body)).has_value(), "real normalized mutation");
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
                contracts::get<SetBlock>(changes[0].body).pos == BlockPos{0, 3, 0} &&
                contracts::get<SetBlock>(changes[1].body).pos == BlockPos{-2, 4, 0}, "admission order and per-player origins");
        const auto simultaneous = run("execute as @a if score shared S matches 0 run scoreboard players add shared S 1");
        require(simultaneous && simultaneous->admissions == 2 && simultaneous->reply == Reply::group &&
                simultaneous->last_score == h.queue.next_admission() - 1 && h.queue.drain().size() == 2 &&
                board.get({"shared", "S"}) == 0, "both sibling guards see the same unmodified score");

        const auto next = h.queue.next_admission();
        constexpr auto group = "execute as @a at @a run scoreboard players add @s S 1";
        rules["maxCommandForkCount"] = 3;
        require(!run(group), "enforce the maximum active group after each modifier");
        rules["maxCommandForkCount"] = 4;
        // Each of the two modifiers counts once and the command once for
        // each source (tests/fixtures/commands/talk_costs-*).
        rules["maxCommandChainLength"] = 3;
        {
            auto queue = h.queue;
            require(functions.execute(group, source, queue).value().admissions == 1, "the chain ends behind the first source");
        }
        rules["maxCommandChainLength"] = 6;
        h.queue = CommandQueue(3, next);
        require(!run(group) && h.queue.next_admission() == next && !h.queue.size(), "the group cannot partially fit");
        h.queue = CommandQueue(4, next);
        require(run(group).value().admissions == 4, "both limits and queue capacity can be met exactly");
        changes = h.queue.drain();
        for (std::size_t i = 0; i < changes.size(); ++i)
            require(changes[i].admission == next + i && contracts::get<ScoreMutation>(changes[i].body) ==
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
        require(contracts::get<ScoreMutation>(changes[0].body) == ScoreMutation{ScoreMutation::Add{{"Alice", "S"}, 1}} &&
                contracts::get<ScoreMutation>(changes[1].body) == ScoreMutation{ScoreMutation::Add{{"bob", "S"}, 1}} &&
                contracts::get<ScoreMutation>(changes[2].body) == ScoreMutation{ScoreMutation::Add{{"Alice", "S"}, 2}},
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

CIRCUIT_TEST("execute local axes use the selected orientation and source and target anchors") {
    using Reply = server::CommandReport::Reply;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const server::Functions functions;
        const std::map<std::string, std::int32_t> rules;
        const std::array online{server::CommandPlayer{{1, 1}, "alice", {8.5, -60, 6.5}, 1},
                                server::CommandPlayer{{1, 2}, "bob", {9.5, -60, 6.5}, 0, true, 90, -45},
                                server::CommandPlayer{{1, 3}, "carol", {5.5, -60, 6.5}, 0}};
        server::CommandSource source{{8, -60, 6}, h.bundle, {}, rules, *h.engine, 0, 1, false, level,
                                     nullptr, {true, "alice", online}};
        const auto run = [&](std::string_view text) { return functions.execute(text, source, h.queue); };
        const auto placement = [&](std::string_view text, BlockPos expected) {
            const auto result = run(text);
            const auto writes = h.queue.drain();
            require(result && result->writes == 1 && writes.size() == 1 && writes[0].dimension == level &&
                    contracts::get<SetBlock>(writes[0].body).pos == expected, text);
        };
        // Both versions, with the caller facing south and Bob facing up and west.
        placement("execute positioned ^1 ^2 ^3 run setblock ~ ~ ~ glass", {9, -58, 9});
        placement("execute rotated 90 0 positioned ^ ^3 ^4 run setblock ~ ~ ~ glass", {4, -57, 6});
        placement("execute rotated 0 -90 positioned ^ ^ ^4 run setblock ~ ~ ~ glass", {8, -56, 6});
        placement("execute rotated 90 0 rotated ~90 ~ positioned ^ ^4 ^3 run setblock ~ ~ ~ glass", {8, -56, 3});
        placement("execute rotated as bob positioned ^ ^ ^5 run setblock ~ ~ ~ stone", {4, -57, 6});
        placement("execute as bob positioned ^ ^3 ^4 run setblock ~ ~ ~ stone", {8, -57, 10});
        placement("execute at bob positioned ^ ^ ^5 run setblock ~ ~ ~ glass", {5, -57, 6});
        placement("execute anchored eyes positioned ^ ^ ^3 run setblock ~ ~ ~ glass", {8, -59, 9});
        placement("execute anchored eyes anchored feet positioned ^ ^ ^4 run setblock ~ ~ ~ glass", {8, -60, 10});
        placement("execute anchored eyes positioned ^ ^ ^5 positioned ^ ^ ^1 run setblock ~ ~ ~ glass", {8, -59, 12});
        placement("execute anchored eyes positioned as bob positioned ^ ^ ^5 run setblock ~ ~ ~ glass", {9, -59, 11});
        placement("execute anchored eyes positioned 3 -60 5 positioned ^ ^ ^5 run setblock ~ ~ ~ glass", {3, -60, 10});
        placement("execute facing 12.5 -57 6.5 positioned ^ ^ ^5 run setblock ~ ~ ~ stone", {12, -58, 6});
        placement("execute facing entity bob eyes positioned ^ ^ ^4 run setblock ~ ~ ~ glass", {10, -57, 6});
        placement("execute anchored eyes facing entity bob feet positioned ^ ^ ^4 run setblock ~ ~ ~ glass", {10, -62, 6});
        placement("execute facing ^4 ^3 ^ positioned ^ ^ ^5 run setblock ~ ~ ~ dirt", {12, -58, 6});
        // The caller and Carol face the same way. Both writes are admitted,
        // even though the second placement there has no further effect.
        require(run("execute rotated as @a positioned ^ ^2 ^6 run setblock ~ ~ ~ glass").value().writes == 3,
                "one plan per rotation");
        auto writes = h.queue.drain();
        require(writes.size() == 3 && contracts::get<SetBlock>(writes[0].body).pos == BlockPos{8, -58, 12} &&
                contracts::get<SetBlock>(writes[1].body).pos == BlockPos{5, -55, 6} &&
                contracts::get<SetBlock>(writes[2].body).pos == BlockPos{8, -58, 12}, "origin is not rebound");
        require(run("execute facing entity @a[name=!alice] feet positioned ^ ^3 ^6 run setblock ~ ~ ~ stone")
                    .value().writes == 2, "two facing branches");
        writes = h.queue.drain();
        require(writes.size() == 2 && contracts::get<SetBlock>(writes[0].body).pos == BlockPos{14, -57, 6} &&
                contracts::get<SetBlock>(writes[1].body).pos == BlockPos{2, -57, 6}, "independent look vectors");
        require(run("execute rotated as @a[name=absent] if entity @s").value().reply == Reply::skipped &&
                run("execute facing entity @a[name=absent] eyes if entity @s").value().reply == Reply::skipped,
                "valid empty groups skip");
    }
}

CIRCUIT_TEST("execute rotation branches preflight all targets and restore local frames on function return") {
    FunctionPack pack;
    pack.add("entry", "setblock ~ ~ ~ glass\nexecute facing entity @a eyes run setblock ~ ~ ~ glass");
    pack.add("turn", "execute rotated ~90 ~ positioned ^ ^ ^2 run setblock ~ ~ ~ stone\n"
                     "execute positioned ^ ^ ^2 run setblock ~ ~ ~ glass");
    pack.add("bad", "setblock ~ ~ ~ glass\nexecute anchored ears run setblock ~ ~ ~ glass");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const auto data = pack.load(version, portal_rules);
        const auto fingerprint = data->fingerprint();
        std::map<std::string, std::int32_t> rules;
        std::array online{server::CommandPlayer{{1, 1}, "alice", {8.5, 2, 6.5}, 1},
                          server::CommandPlayer{{1, 2}, "bob", {-1.25, 2, 6.5}, 0}};
        server::CommandSource source{{8, 2, 6}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                     nullptr, {true, "alice", online}};
        const auto run = [&](std::string_view text) { return data->functions.execute(text, source, h.queue); };
        for (auto bad : {"execute positioned ~ ^ ~ if entity @s", "execute facing ^ ^ ~ if entity @s",
                         "execute facing entity bob if entity @s", "execute rotated as Nobody if entity @s",
                         "execute facing entity @e feet if entity @s", "execute anchored head if entity @s",
                         "execute rotated nan 1 if entity @s", "execute rotated 1e4 0 if entity @s",
                         "execute rotated ^0 ~ if entity @s", "execute rotated ~ if entity @s",
                         "execute positioned ^ ^ ^30000001 run setblock ~ ~ ~ stone", "function probe:bad"})
            require(!run(bad), bad);
        source.sender.allowed = false;
        require(!run("execute rotated as bob run setblock 1 2 3 stone"), "no borrowed permission");
        source.sender.allowed = true;
        source.moving = true;
        require(!run("execute positioned ^ ^ ^ run setblock ~ ~ ~ stone") &&
                !run("execute rotated ~ ~ run time set noon") &&
                !run("execute facing entity bob eyes run time set noon"), "source pending");
        source.moving = false;
        online[1].positioned = false;
        require(!run("execute rotated as @a run setblock ~ ~ ~ glass"), "unsettled rotation");
        online[1].positioned = true;
        online[1].pose.reset();
        require(!run("function probe:entry") &&
                !run("execute as bob anchored eyes positioned ^ ^ ^ run setblock ~ ~ ~ glass"),
                "unknown target or execution entity pose");
        online[1].pose = 5;
        rules["maxCommandForkCount"] = 1;
        require(!run("function probe:entry") && !h.queue.size() && h.queue.next_admission() == 1,
                "no failed branch admits a prefix");
        rules["maxCommandForkCount"] = 2;
        require(run("execute rotated 90 0 run function probe:turn").value().writes == 2, "nested rotation");
        const auto writes = h.queue.drain();
        require(writes.size() == 2 && contracts::get<SetBlock>(writes[0].body).pos == BlockPos{8, 2, 4} &&
                contracts::get<SetBlock>(writes[1].body).pos == BlockPos{6, 2, 6}, "sibling inherits caller");
        require(run("execute as bob anchored eyes positioned ^ ^0.6 ^ run setblock ~ ~ ~ glass").value().writes == 1 &&
                contracts::get<SetBlock>(h.queue.drain().at(0).body).pos == BlockPos{8, 3, 6}, "execution entity is crouching");
        Host legacy(version, player_rules);
        const server::Functions old;
        const server::CommandSource prior{{}, legacy.bundle, {}, rules, *legacy.engine, 0, 1, false, level,
                                          nullptr, {true, "alice", online}};
        for (auto line : {"execute rotated ~ ~ run time set noon", "execute facing entity bob eyes run time set noon",
                          "execute anchored eyes run time set noon", "execute positioned ^ ^ ^ run time set noon"})
            require(!old.execute(line, prior, legacy.queue) && !legacy.queue.size(), "legacy grammar stays closed");
    }
}

CIRCUIT_TEST("local block arguments apply full rotations and anchor offsets before checking loaded data") {
    using Reply = server::CommandReport::Reply;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto engine = function_engine(bundle);
        engine->advance({{1, AddTicket{1, {}, 0, TicketType::unknown, 33}}});
        engine->advance({{2, SetBlock{{1, 2, 1}, blocks::stone().raw(), {}}}});
        const server::Functions functions;
        std::map<std::string, std::int32_t> rules;
        const std::array online{server::CommandPlayer{{1, 1}, "alice", {.5, 2, .5}, 1}};
        server::CommandSource source{{0, 2, 0}, bundle, {}, rules, *engine, 0, 3, false, level,
                                     nullptr, {true, "alice", online}};
        CommandQueue queue(4, 3);
        const auto run = [&](std::string_view text) { return functions.execute(text, source, queue); };
        require(run("execute if block ^1 ^ ^1 stone unless block ^ ^ ^ stone").value().reply == Reply::passed &&
                run("execute anchored eyes if block ^1 ^-1 ^1 stone").value().reply == Reply::passed &&
                run("execute if loaded ^ ^ ^ unless loaded ^ ^ ^64").value().reply == Reply::passed &&
                run("execute anchored eyes if block ^1 ^ ^1 stone").value().reply == Reply::failed,
                "local block and column tests read the resolved block");
        for (auto bad : {"execute unless block ^ ^ ^64 air", "execute unless loaded ^ ~ ^",
                         "execute if block ~ ^ ~ stone", "execute if loaded ^ ^ ^1e2",
                         "execute if loaded ^ ^ ^ run fill ^ ^ ^ ^ ~ ^ stone",
                         "execute if loaded ^ ^ ^ run setblock ^ ^ ^30000001 glass",
                         "execute positioned 0 319 0 run setblock ^ ^1 ^ stone",
                         "execute positioned 0 319 0 run fill 1 2 3 ^ ^1 ^ glass",
                         "execute positioned 0 319 0 run fill ^ ^1 ^ 1 2 3 glass",
                         "execute positioned 0 319 0 run fill ^ ^ ^ ^ ^ ^32768 glass"})
            require(!run(bad), bad);
        source.moving = true;
        require(!run("execute if loaded ^ ^ ^") && !run("execute rotated 90 0 run setblock ^ ^ ^ glass") &&
                !run("execute positioned 1 2 3 run setblock ^ ^ ^ glass"), "unknown origin or rotation");
        source.moving = false;
        rules["commandModificationBlockLimit"] = 1;
        require(!run("execute rotated 90 0 run fill ^ ^ ^ ^ ^ ^1 glass"), "limit applies after rotation");
        rules.clear();
        require(!run("execute rotated 90 0 run fill ^ ^ ^ ^ ^ ^4 glass") &&
                !queue.size() && queue.next_admission() == 3, "no partial queue writes");
        require(run("execute rotated 90 0 run fill ^ ^ ^1 ^ ^ ^3 glass").value().writes == 3 &&
                !run("execute if block ^ ^ ^ air"), "pending writes still block reads");
        const auto rows = queue.drain();
        for (int i = 0; i < 3; ++i)
            require(contracts::get<SetBlock>(rows.at(i).body).pos == BlockPos{-3+i, 2, 0}, "resolved box order");
    }
}

CIRCUIT_TEST("local setblock and fill share the authorized live frame and reject unavailable coordinates") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.command("setblock ^-.75 ^2 ^3 stone");
        h.command("fill 0 1 2 ^1 ^1 ^2 glass");
        h.command("fill ^-2 ^3 ^1 ~-1 ~3 ~1 stone");
        h.command("execute rotated 90 0 run setblock ^ ^1 ^3 glass");
        h.sessions.process(h.network, h.out, *h.engine);
        const auto rows = h.queue.drain();
        constexpr std::array<BlockPos, 6> expected{{{-1, 2, 3}, {0, 1, 2}, {1, 1, 2},
                                                   {-2, 3, 1}, {-1, 3, 1}, {-3, 1, 0}}};
        require(rows.size() == expected.size(), "local and mixed corner fills");
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto& block = contracts::get<SetBlock>(rows[i].body);
            require(block.command_placement && block.pos == expected[i], "exact local block and recorded placement");
        }
        for (const auto& [rules, allowed] : {std::pair{player_rules, true}, std::pair{portal_rules, false}}) {
            Host denied(version, rules, nullptr, 1, allowed);
            denied.join();
            denied.tick();
            const auto before = denied.queue.next_admission();
            denied.command("setblock ^ ^ ^1 glass");
            denied.command("fill 1 2 3 ^ ^ ^ glass");
            denied.command("execute rotated 90 0 run setblock ^ ^ ^1 glass");
            denied.sessions.process(denied.network, denied.out, *denied.engine);
            require(!denied.queue.size() && denied.queue.next_admission() == before, "no access from legacy or denied sessions");
        }
    }
}

CIRCUIT_TEST("block item conditions address a single chest and preserve nested reads and rejection boundaries") {
    using Reply = server::CommandReport::Reply;
    FunctionPack pack;
    pack.write("data/probe/tags/item/basic.json", R"({"values":["minecraft:apple"]})");
    pack.add("chain", "execute if items block ^3 ^ ^ container.0 #probe:basic run setblock 1 2 3 glass");
    pack.add("stale", "setblock 8 2 1 glass\nexecute unless items block 11 2 6 container.* stick run setblock 1 2 3 stone");
    pack.add("bad", "setblock 1 2 3 glass\nexecute if items block 11 2 6 container.0 #probe:absent run time set day");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(data->functions.size() == 2 && !pack.load(version)->functions.size(), "validate resources under the selected rules");
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto engine = function_engine(bundle);
        const BlockPos left{11,2,6}, right{12,2,6};
        engine->advance({{1, AddTicket{1, {}, 0, TicketType::unknown, 33}}});
        engine->advance({{2, place(left, blocks::chest(Direction::north, blocks::ChestType::left))},
                         {3, place(right, blocks::chest(Direction::north, blocks::ChestType::right))}});
        engine->advance({{4, InsertItem{left, 0, {items::apple, 4}}}, {5, InsertItem{left, 26, {items::apple, 7}}},
                         {6, InsertItem{right, 0, {items::apple, 12}}}});
        const auto original = engine->dump();
        const auto fingerprint = data->fingerprint();
        const std::array online{server::CommandPlayer{{1,1}, "alice", {8.5, 2, 6.5}, 1}};
        const std::map<std::string, std::int32_t> rules;
        server::CommandSource source{{8,2,6}, bundle, fingerprint, rules, *engine, 0, 7, false, level,
                                     nullptr, {true,"alice",online}};
        source.packs = &*data->packs;
        server::CommandSource::ItemError error;
        source.item_error = &error;
        CommandQueue queue(8, 7);
        const auto run = [&](std::string_view text) { return data->functions.execute(text, source, queue); };
        require(!run("function probe:chain"), "a player source needs the item command capability");
        source.inspect = [](PlayerKey, const server::ItemSlots&, const server::ItemMatcher&) -> std::optional<int> {
            throw std::logic_error("a block query cannot read a player slot");
        };
        const auto count = [&](std::string_view text, int expected, Reply reply = Reply::passed) {
            const auto result = run(text);
            require(result && result->items && result->reply == reply && result->items->counts == std::vector{expected}, text);
        };
        count("execute if items block 11 2 6 container.* apple", 11);
        count("execute if items block ^3 ^ ^ container.0 apple[count=4]", 4);
        count("execute unless items block 11 2 6 container.40 *", 0);
        count("execute if items block 11 2 6 hotbar.* *", 4);
        count("execute unless items block 11 2 6 inventory.* apple", 7, Reply::failed);
        count("execute if items block 12 2 6 container.* apple", 12);
        count("execute rotated 90 0 if items block ^ ^ ^-3 container.26 apple", 7);
        require(!run("execute unless items block 11 1 6 container.* apple") && error.position == BlockPos{11,1,6} &&
                error.key == "commands.item.source.not_a_container" && !error.silent, "non-container diagnostic");
        require(!run("execute if items block 900000 2 6 container.* apple") && !error.position &&
                error.key == "argument.pos.unloaded", "unloaded source");
        require(!run("execute unless items block 11 1 6 container.* apple run setblock 1 2 3 glass") && error.silent,
                "a missing conditional source cannot authorize an action");
        for (auto bad : {"function probe:bad", "function probe:stale", "execute if items block 1 2 3 container.*",
                         "execute if items block ^ ^ 1 hotbar.0 *", "execute if items block 11 2 6 container.54 *",
                         "execute if items block 11 2 6 hotbar.0 apple[count=]",
                         "execute if items block 11 2 6 hotbar.0 apple extra",
                         "execute in the_nether if items block 11 2 6 hotbar.0 apple"})
            require(!run(bad), bad);
        source.sender.allowed = false;
        require(!run("function probe:chain"), "no borrowed permission");
        source.sender.allowed = true;
        source.moving = true;
        require(!run("function probe:chain"), "no guessed local position");
        source.moving = false;
        require(!queue.size() && queue.next_admission() == 7 && engine->dump() == original, "read-only preflight");
        require(run("function probe:chain").value().writes == 1 && queue.next_admission() == 8 &&
                !run("execute if items block 11 2 6 container.* apple"), "a submitted block write closes the read window");
    }
}

CIRCUIT_TEST("compiled item filters own registry keys and reject changed enchantment mappings before any write") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        Host h(edition, portal_rules);
        FunctionPack pack;
        pack.write("data/probe/tags/item/tools.json", R"({"values":["minecraft:bow"]})");
        const auto levels = h.bundle.protocol == 769
            ? R"({levels:{"probe:first":1,"probe:last":2}})" : R"({"probe:first":1,"probe:last":2})";
        pack.add("match", std::string("execute if items entity bob weapon #probe:tools[enchantments=") +
                          levels + ",damage=0] run setblock 1 2 3 stone");
        pack.add("nested", "setblock 4 5 6 glass\nfunction probe:match");
        pack.add("bad", "setblock 1 2 3 stone\nexecute unless items entity bob weapon *[invalid] run setblock 4 5 6 stone");
        const auto data = pack.load(edition, portal_rules);
        const auto registry = [](bool reversed) {
            protocol::ComponentContext ctx;
            ctx.synced = [](std::string_view group) -> std::optional<std::uint32_t> {
                if (group == "enchantment") return 2;
                return {};
            };
            ctx.id_of = [reversed](std::string_view group, std::string_view key) -> std::optional<std::uint32_t> {
                if (group != "enchantment") return {};
                if (key == "probe:first") return reversed ? 1 : 0;
                if (key == "probe:last") return reversed ? 0 : 1;
                return {};
            };
            ctx.name_of = [reversed](std::string_view group, std::uint32_t id) -> std::optional<std::string_view> {
                if (group != "enchantment" || id >= 2) return {};
                return (id == 0) != reversed ? "probe:first" : "probe:last";
            };
            return ctx;
        };
        const auto compile = [&](bool reversed) {
            const auto temporary = registry(reversed);
            return server::Functions::compile(h.bundle, *data->packs, &temporary);
        };
        const auto functions = compile(false);
        require(functions.size() == 2, "unknown conditions invalidate the entire containing function");
        auto current = registry(false);
        const auto fingerprint = data->fingerprint();
        const std::array online{server::CommandPlayer{{1,1}, "alice", {}, 1}, server::CommandPlayer{{1,2}, "bob", {}, 0}};
        const std::map<std::string, std::int32_t> rules;
        server::CommandSource source{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                     nullptr, {true, "alice", online}};
        source.packs = &*data->packs;
        source.components = &current;
        std::array<std::pair<std::uint32_t, std::int32_t>, 2> values{{{1, 2}, {0, 1}}};
        source.inspect = [&](PlayerKey, const server::ItemSlots& slots,
                             const server::ItemMatcher& match) -> std::optional<int> {
            gameplay::PlayerInventory inventory{};
            const auto* codec = protocol::ComponentCodec::for_protocol(h.bundle.protocol);
            inventory.slots[36] = {items::bow, 1, 0, codec->enchanted(values, current).value()};
            return slots.count(inventory, 0, match);
        };
        CommandQueue queue;
        require(functions.execute("function probe:nested", source, queue).value().writes == 2 && queue.size() == 2,
                "an owned registry name and reordered enchantment entries still match");
        queue = CommandQueue{};
        current = registry(true);
        require(!functions.execute("function probe:nested", source, queue) &&
                !functions.execute("function probe:bad", source, queue) && !queue.size() && queue.next_admission() == 1,
                "an invalid or stale condition cannot leave its parent half-admitted");
        const auto reloaded = compile(true);
        values = {{{0, 2}, {1, 1}}};
        require(reloaded.execute("function probe:nested", source, queue).value().writes == 2,
                "recompiling resolves the new registry order");
    }
}

CIRCUIT_TEST("function data conditions own parsed paths and borrow storage only for one authorized call") {
    FunctionPack pack;
    pack.add("leaf", R"(execute if data storage sample:test list[{id:1, ok:1b}] unless data storage :absent gone run setblock 1 2 3 glass)");
    pack.add("parent", "setblock 4 5 6 stone\nfunction probe:leaf");
    pack.add("fork", "execute as @a if data storage sample:test list[].id run setblock 6 7 8 stone");
    pack.add("bad", "setblock 4 5 6 stone\nexecute unless data storage sample:test list[{id:}]");
    pack.add("huge", "setblock 4 5 6 stone\nexecute unless data storage sample:test huge[] run setblock 1 2 3 stone");
    std::string bounded;
    for (int i = 0; i < 65; ++i) bounded += "execute if data storage sample:test missing\n";
    pack.add("limit", "setblock 4 5 6 stone\n" + bounded);
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(pack.load(version)->functions.size() == 1, "legacy rules exclude data conditions, not the call of their function");
        Host h(version, portal_rules);
        const std::array online{server::CommandPlayer{{1, 1}, "Alice", {}, 1}, server::CommandPlayer{{1, 2}, "bob", {}, 0}};
        const auto fingerprint = data->fingerprint();
        const std::map<std::string, std::int32_t> rules;
        server::CommandSource source{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                     nullptr, {true, "Alice", online}};
        const auto run = [&](std::string_view text) { return data->functions.execute(text, source, h.queue); };
        require(!run("function probe:parent") && !run("execute unless data storage sample:test missing"),
                "no source cannot satisfy a negative condition");
        using namespace protocol::nbt;
        auto root = Tag::compound();
        auto list = Tag::list(TagType::compound);
        auto match = Tag::compound();
        match.set("id", Tag::int_(1));
        match.set("ok", Tag::byte(1));
        match.set("other", Tag::byte(1));
        list.push(std::move(match));
        root.set("list", std::move(list));
        root.set("huge", Tag::int_array(std::vector<std::int32_t>(4097, 1)));
        bool present = true;
        bool defined = false;
        unsigned reads{};
        source.read_storage = [&](std::string_view id) -> std::optional<Tag> {
            ++reads;
            if (id == "minecraft:absent") return defined ? std::optional{Tag::compound()} : std::nullopt;
            require(id == "sample:test", "canonical key");
            return present ? root : Tag::compound();
        };
        source.sender.allowed = false;
        require(!run("function probe:parent") && !reads, "no read through an unauthorized source");
        source.sender.allowed = true;
        for (auto bad : {"function probe:parent", "function probe:bad", "function probe:huge", "function probe:limit",
                         "execute unless data storage Sample:test key", "execute if data storage sample:test list[",
                         "execute unless data storage sample:test", "execute if data storage sample:test list[2]tail",
                         "execute unless data storage sample:test list[{id:1}] extra"})
            require(!run(bad), bad);
        require(h.queue.next_admission() == 1 && !h.queue.size(), "no partial writes on rejected paths or read limits");
        defined = true;
        reads = 0;
        const auto fork = run("execute as @a if data storage sample:test list[].id").value();
        require(fork.items && fork.items->counts == std::vector{1, 1} && fork.reads_storage && reads == 1,
                "one immutable source for both branches");
        const auto first = run("function probe:parent").value();
        require(first.writes == 2 && !first.items && h.queue.drain().size() == 2, "nested reads before admission");
        present = false;
        require(run("function probe:parent").value().writes == 1 && h.queue.drain().size() == 1,
                "a later invocation reads the new root");
        require(run("execute unless data storage sample:test list[].id run setblock 4 5 6 stone").value().writes == 1,
                "a genuine absence can authorize a write");
    }
}

CIRCUIT_TEST("typed execution binds an actor independently of dimensions, origin, yaw and eye anchors") {
    FunctionPack pack;
    pack.add("leaf", "execute at @s if entity @s[type=cod,tag=west,distance=0] run setblock ^ ^ ^2 stone");
    pack.add("start", "execute as @e[type=cod,tag=west] run function probe:leaf");
    pack.add("scores", "execute as @e[type=cod] run scoreboard players set @s seen 4\n"
                       "execute as @e[type=cod,scores={seen=4}] if score @s seen matches 4 run scoreboard players add @s seen 1");
    pack.add("bad", "scoreboard players set @s seen 50\nexecute as @n[type=cod] unless items entity @s weapon * "
                    "run setblock 1 2 3 glass");
    pack.add("wrong", "execute as @n[type=missing] run setblock 0 2 0 glass");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(data->functions.size() == 4 && !pack.load(version)->functions.size(), "version-gated typed targets");
        Host h(version, portal_rules);
        Admissions admit;
        h.engine->advance(admit({ticket(1, {}, 0), ticket(2, {}, 0)},
                                [](auto i) { return i ? DimensionId::the_nether : level; }));
        h.engine->advance(admit({SpawnFish{.species = FishSpecies::cod, .position = {3.5, 2.9, 5.5}, .yaw = 90,
                                           .no_ai = true, .no_gravity = true, .tags = {"west"}},
                                 SpawnFish{.species = FishSpecies::cod, .position = {9.5, 4.9, 5.5}, .yaw = -90,
                                           .no_ai = true, .no_gravity = true, .tags = {"east"}}},
                                [](auto i) { return i ? DimensionId::the_nether : level; }));
        const auto state = h.engine->dump();
        const auto west = state.overworld().entities.at(0).uuid.text();
        const auto east = state.level(DimensionId::the_nether).entities.at(0).uuid.text();
        const std::array online{server::CommandPlayer{player, "Alice", {.5, 0, .5}, 1},
                                server::CommandPlayer{{1, 2}, "bob", {4.5, 0, .5}, 0}};
        const auto fingerprint = data->fingerprint();
        std::map<std::string, std::int32_t> rules;
        Scoreboard board;
        require(board.create("seen").has_value(), "create the actor objective");
        server::CommandSource source{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                     &board, {true, "Alice", online}};
        const auto run = [&](std::string_view cmd) {
            source.settled = h.queue.next_admission();
            return data->functions.execute(cmd, source, h.queue);
        };
        require(!run("function probe:start") && !h.queue.size(), "no live selector without entity access");
        source.read_entity = [](const Entity&, std::string_view) -> server::CommandSource::DataField { return {}; };
        const auto position = [&](std::string_view command, BlockPos pos, DimensionId world = level) {
            const auto result = run(command);
            require(result && result->writes == 1, command);
            const auto writes = h.queue.drain();
            require(writes.size() == 1 && writes[0].dimension == world &&
                    contracts::get<SetBlock>(writes[0].body).pos == pos, command);
        };
        position("function probe:start", {1, 2, 5});
        position("execute as @n[type=cod] run setblock ^ ^ ^2 glass", {0, 0, 2});
        position("execute at @n[type=cod] if entity @s[name=Alice] run setblock ^ ^ ^2 glass", {1, 2, 5});
        position("execute rotated as @n[type=cod] run setblock ^ ^ ^2 glass", {-2, 0, 0});
        position("execute as @n[type=cod] at @s anchored eyes run setblock ^ ^ ^ glass", {3, 3, 5});
        position("execute as @n[type=cod] at @s as Alice run setblock ^ ^ ^2 glass", {1, 2, 5});
        position("execute as " + east + " positioned as @s if dimension overworld run setblock ~ ~ ~ glass", {9, 4, 5});
        position("execute as " + east + " at @s if dimension the_nether run setblock ^ ^ ^2 glass",
                 {11, 4, 5}, DimensionId::the_nether);
        position("execute as " + west + " in the_nether if entity @s unless entity @s[distance=..64] "
                 "run setblock 0 4 1 glass", {0, 4, 1}, DimensionId::the_nether);
        position("execute as @n[type=cod] if entity @s[type=!player,name=Cod] run setblock 1 7 2 glass", {1, 7, 2});
        position("execute as @n[type=cod] as 00000000-0000-0001-0000-000000000005 "
                 "if entity @s[type=player] run setblock 1 7 3 glass", {1, 7, 3});
        require(run("function probe:scores").has_value(), "actor selectors use the function-local score preview");
        const auto writes = h.queue.drain();
        require(writes.size() == 4, "both worlds provide exactly one UUID each");
        Scoreboard preview = board;
        for (const auto& command : writes)
            require(preview.apply(contracts::get<ScoreMutation>(command.body)).has_value(), "score input");
        require(preview.get({west, "seen"}) == 5 && preview.get({east, "seen"}) == 5 && preview.size() == 2,
                "the connected operator is not a substitute holder");
        require(decode_tick_input(encode_tick_input({1, writes}))->commands == writes, "resolved keys survive replay");
        source.inspect = [](PlayerKey, const server::ItemSlots&, const server::ItemMatcher&) -> std::optional<int> { return 0; };
        // A cod holds nothing, whatever the sender holds.
        require(run("function probe:bad") && h.queue.size() == 2, "a creature without equipment has no such item");
        (void)h.queue.drain();
        const auto saved = h.queue.next_admission();
        for (auto target : {"@n[type=cow]", "@e[type=cod,tag=missing]", "00000001-0000-0002-0000-000300000004"})
            require(run(std::format("execute store result score @s seen as {} run scoreboard players set @s seen 3",
                                    target)).has_value() && !h.queue.size(), "a missing executor has no terminal result");
        rules["maxCommandForkCount"] = 1;
        require(!run("execute as @e[type=cod] run setblock ~ ~ ~ stone"), "the fork limit includes nonplayers");
        source.sender.allowed = false;
        require(!run("function probe:start") && h.queue.next_admission() == saved && h.engine->dump() == state,
                "no leaked prefix, permissions or speculative edits");
    }
}

CIRCUIT_TEST("execute redirects preserve one authorized frame, parser budget and atomic admission") {
    FunctionPack pack;
    pack.add("nested", "execute as @a run execute at @s run execute if entity @s[distance=0] run setblock ~ ~2 ~ glass");
    pack.add("invalid", "setblock 1 2 3 glass\nexecute if entity @s[name=none] run execute run bad");
    pack.add("cycle", "execute if entity @s run execute run function probe:cycle");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(!pack.load(version)->functions.size(), "legacy functions keep the old grammar");
        Host h(version, portal_rules);
        const std::array online{server::CommandPlayer{{1, 1}, "Alice", {.5, 0, .5}, 1},
                                server::CommandPlayer{{1, 2}, "bob", {4.5, 0, .5}, 0}};
        const auto fingerprint = data->fingerprint();
        const std::map<std::string, std::int32_t> rules;
        server::CommandSource source{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                     nullptr, {true, "Alice", online}};
        const auto run = [&](std::string_view cmd) { return data->functions.execute(cmd, source, h.queue); };
        std::string redirects;
        for (int i = 0; i < 16; ++i) redirects += "execute run ";
        require(run(redirects + "setblock 1 2 3 glass").value().writes == 1, "bounded redirects");
        h.queue.drain();
        const auto admission = h.queue.next_admission();
        for (auto line : {"function probe:invalid", "function probe:cycle", "execute run execute",
                          "execute run execute if entity @a run", "execute if entity @a[name=absent] run execute",
                          "execute unless entity @e[type=missing] run setblock 1 2 3 stone",
                          "execute as @a run execute unless entity @e[type=item] run setblock 2 3 4 glass"})
            require(!run(line), line);
        require(!run(redirects + "execute run setblock 1 2 3 stone"), "redirect budget counts empty wrappers");
        source.sender.allowed = false;
        require(!run("function probe:nested"), "authority cannot be gained through redirects");
        source.sender.allowed = true;
        require(h.queue.next_admission() == admission && !h.queue.size(), "rejections consume no admissions");
        const auto result = run("execute as @a run execute at @s if entity @s[distance=0]").value();
        require(result.items && result.items->counts == std::vector{1, 1}, "each branch uses its own exact origin");
        const auto report = run("function probe:nested").value();
        const auto writes = h.queue.drain();
        require(report.writes == 2 && writes.size() == 2 &&
                contracts::get<SetBlock>(writes[0].body).pos == BlockPos{0, 2, 0} &&
                contracts::get<SetBlock>(writes[1].body).pos == BlockPos{4, 2, 0}, "nested writes use the two target frames");
    }
}

CIRCUIT_TEST("biome conditions follow saved quart cells and both versions' seeded boundary") {
    FunctionPack pack;
    pack.write("data/probe/tags/worldgen/biome/dry.json", R"({"values":["minecraft:desert"]})");
    pack.write("data/probe/tags/worldgen/biome/warm.json", R"({"values":["#probe:dry"]})");
    pack.write("data/probe/tags/worldgen/biome/empty.json", R"({"values":[]})");
    pack.add("desert", "execute positioned 211 -52 12 run execute if biome ~ ~ ~ #probe:warm run setblock ~ ~2 ~ stone");
    pack.add("stale", "setblock 184 -52 12 stone\nexecute unless biome 211 -52 12 plains run setblock 211 -50 12 glass");
    // Seed zero, flat plains, /fillbiome 192 -64 0 223 -33 31 desert.
    // The six rows span x=187..196. Each column is one block, not a quart.
    constexpr std::string_view rows[]{"0000000111", "0000001111", "0000001111",
                                     "0000011111", "0000000111", "0000011111"};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump seed;
        seed.next_entity_id = 1;
        seed.entity_namespace = entity::Uuid{33, 48};
        gameplay::BiomeField::Cells cells(bundle.shape(level).sections() * 64, 1);
        std::fill_n(cells.begin(), 8 * 16, 0);
        const auto saved = gameplay::ColumnBiomes::create(level, {"minecraft:desert", "minecraft:plains"}, cells).value();
        for (int z : {0, 1}) for (int x : {11, 12, 13}) {
            auto& column = seed.level(level).chunks.emplace_back(WorldDump::Chunk{
                {x, z}, 1, gameplay::ChunkLevel::entity_ticking, 31, 31});
            if (x >= 12) column.biomes = saved;
        }
        auto engine = runtime::strict_engine_factory()(bundle, 0, {}, &seed);
        CommandQueue queue;
        const auto fingerprint = data->fingerprint();
        const std::map<std::string, std::int32_t> rules;
        server::CommandSource source{{}, bundle, fingerprint, rules, *engine, 0, 1, false, level,
                                     nullptr, {true, "Alice", {}}};
        source.packs = &*data->packs;
        const auto run = [&](std::string_view cmd) { return data->functions.execute(cmd, source, queue); };
        const auto accepted = [&](const std::string& cmd) {
            const auto result = run(cmd);
            require(result && result->conditions && result->conditions->size() == 1 &&
                    !result->conditions->front().count, cmd);
            return result->conditions->front().passed;
        };
        int z = 5;
        for (auto row : rows) {
            int x = 187;
            for (auto bit : row) {
                const auto cmd = std::format("execute if biome {} -52 {} desert", x++, z);
                require(accepted(cmd) == (bit == '1'), cmd);
            }
            z += 4;
        }
        require(accepted("execute unless biome 211 -52 12 #probe:empty") &&
                !accepted("execute if biome 184 -52 12 #probe:warm") &&
                accepted("execute if biome 184 -52 12 :plains"), "resolved tags and implicit namespaces");
        for (auto cmd : {"execute unless biome 211 -52 12 x:missing", "execute unless biome 211 -52 12 #probe:missing",
                         "execute unless biome 211 -52 12 ##probe:dry", "execute unless biome 211 -52 12 #",
                         "execute unless biome 211 320 12 desert", "execute unless biome 4000 -52 12 desert",
                         "function probe:stale"})
            require(!run(cmd), cmd);
        source.fingerprint = "stale";
        require(!run("execute unless biome 211 -52 12 #probe:dry"), "no stale tags");
        source.fingerprint = fingerprint;
        require(queue.next_admission() == 1 && !queue.size(), "invalid predicates consumed no admissions");
        require(run("function probe:desert").value().writes == 1, "loaded nested tag in a redirected function");
        require(!run("execute unless biome 184 -52 12 desert"), "unsettled changes suppress negative branches");
        require(contracts::get<SetBlock>(queue.drain().front().body).pos == BlockPos{211, -50, 12}, "positioned origin");
    }
}

CIRCUIT_TEST("bounded region tests preflight each complete source and target before admitting any writes") {
    FunctionPack pack;
    pack.add("over", "execute if blocks 0 0 0 15 127 15 0 0 0 all run setblock 0 1 0 glass\n"
                     "execute unless blocks 0 1 0 0 1 0 0 0 0 all run setblock 0 2 0 stone");
    pack.add("edge", "execute positioned 0 0 0 run execute if blocks ~ ~ ~ ~15 ~127 ~15 ~ ~ ~ all run setblock ~ ~ ~ glass");
    require(!pack.load("java-1.21.4")->functions.size(), "legacy command grammar stays unchanged");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump seed;
        seed.next_entity_id = 1;
        seed.entity_namespace = entity::Uuid{73, 93};
        seed.level(level).chunks.push_back({{0, 0}, 1, gameplay::ChunkLevel::entity_ticking, 31, 31});
        auto engine = runtime::strict_engine_factory()(bundle, 0, {}, &seed);
        CommandQueue queue;
        const auto fingerprint = data->fingerprint();
        const std::map<std::string, std::int32_t> rules;
        server::CommandSource source{{}, bundle, fingerprint, rules, *engine, 0, 1, false, level,
                                     nullptr, {true, "Alice", {}}};
        const auto run = [&](std::string_view cmd) { return data->functions.execute(cmd, source, queue); };
        const std::string test = "if blocks 0 0 0 15 127 15 0 0 0 masked ";
        auto chain = std::string("execute ");
        for (int i = 0; i < 4; ++i) chain += test;
        const auto report = run(chain).value();
        require(report.conditions && report.conditions->size() == 1 && report.conditions->front().passed &&
                report.conditions->front().count == 0, "the work bound includes skipped cells");
        require(!run(chain + test) && !run("function probe:over"), "total work and stale reads are rejected");
        for (auto cmd : {"execute if blocks 0 0 0 15 128 15 0 0 0 all",
                         "execute unless blocks 0 0 0 15 0 0 1 0 0 masked",
                         "execute unless blocks 0 0 0 15 0 0 29999999 0 0 all",
                         "execute unless blocks -29999999 -64 -29999999 29999999 319 29999999 0 0 0 all",
                         "execute if blocks 0 0 0 ~1 ^1 ~1 ~ ~ ~ masked", "execute if blocks 0 0 0 0 0 0 0 0 0"})
            require(!run(cmd), cmd);
        require(!queue.size() && queue.next_admission() == 1, "no admission on any failed preflight");
        require(run("function probe:edge").value().writes == 1, "an exact 32768-cell region fits");
    }
}

CIRCUIT_TEST("score stores in functions feed later selectors and reject invalid tails without admissions") {
    FunctionPack pack;
    pack.add("record", "scoreboard objectives add sample dummy\nscoreboard objectives add out dummy\n"
             "scoreboard players set @s sample -5\nexecute store result score @s out run scoreboard players get @s sample\n"
             "execute if entity @a[scores={out=-5}] run scoreboard players add @s out 9");
    pack.add("rollback", "function probe:record\nexecute store result score @s absent if entity @s");
    pack.add("bad", "execute store success score @s out run function probe:record");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        Host h(version, portal_rules);
        const std::array online{server::CommandPlayer{{1, 1}, "Alice", {.5, 0, .5}, 1}};
        const auto fingerprint = data->fingerprint();
        const std::map<std::string, std::int32_t> rules;
        server::Scoreboard board;
        server::CommandSource source{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                     &board, {true, "Alice", online}};
        const auto run = [&](std::string_view cmd) { return data->functions.execute(cmd, source, h.queue); };
        require(run("function probe:bad").has_value(), "nothing to store into");
        h.queue.drain();
        const auto ok = run("function probe:record");
        require(ok && ok->admissions == 5 && ok->last_score == 5 && !ok->direct_score &&
                ok->reads == 1 && ok->last_read.value().value() == -5 && !board.size(), "preview only");
        for (const auto& cmd : h.queue.drain())
            require(board.apply(contracts::get<ScoreMutation>(cmd.body)).has_value(), "each score command is ordinary");
        require(board.get({"Alice", "out"}) == 4, "the stored result was visible to the following line");
        require(run("function probe:rollback").has_value(), "a line that stores into a missing objective only skips itself");
    }
}

CIRCUIT_TEST("nested storage functions read their own writes and replay independent complete values") {
    FunctionPack pack;
    pack.add("seen", "execute if data storage probe:f key run data modify storage probe:f seen set value 1");
    pack.add("child", R"(execute store result storage probe:f count int 1 run data modify storage probe:f xs[] set value 2
data modify storage probe:f key set from storage probe:f count
execute store success storage probe:f noop byte 1 run data modify storage probe:f key set value 2
execute store result storage probe:f removed int 1 run data remove storage probe:f rows[].n)");
    pack.add("main", R"(data merge storage probe:f {xs:[1,2,2,4],rows:[{n:1},{n:2}],msg:"test word"}
function probe:seen
function probe:child
function probe:seen
execute unless data storage probe:f rows[].n run data modify storage probe:f tail set string storage probe:f msg 5
data modify storage probe:f "two words" set from storage probe:f tail)");
    pack.add("syntax", "data merge storage probe:f {bad:1}\nexecute if data storage probe:f missing run data modify storage probe:f n insert 1");
    pack.add("unsupported", "data merge storage probe:f {bad:1}\ndata modify storage probe:f value set from entity @s UnsupportedField");
    std::string budget = "data merge storage probe:f {bad:1}\n";
    for (int i = 0; i < 64; ++i) budget += "data remove storage probe:f missing\n";
    pack.add("budget", budget);
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        require(!pack.load(version)->functions.size(), "older rule sets keep storage mutations disabled");
        const auto data = pack.load(version, portal_rules);
        Host h(version, portal_rules);
        view::Sessions::Config config{2, 2, 1, 64, 1000, start};
        config.allow_local_commands = true;
        config.data = data;
        auto menu = view::operator_menu(h.bundle, 2, true, false,
            {.items = true, .data = true, .player_data = true, .storage = true});
        config.local_command_tree = h.out.share(menu.packet);
        config.command_help = menu.help;
        view::Sessions sessions(h.bundle, std::move(config), h.queue);
        sessions.restore(h.engine->dump());
        h.join();
        const auto execute = [&] {
            sessions.process(h.network, h.out, *h.engine);
            sessions.prepare_tick(*h.engine);
            const TickInput input{h.engine->time() + 1, h.queue.drain()};
            h.engine->advance(input.commands);
            sessions.publish(*h.engine, h.out);
            h.out.flush();
            return input;
        };
        execute();
        h.command("gamemode creative");
        execute();
        const auto initial = h.engine->dump();
        h.command("function probe:main");
        const auto input = execute();
        require(input.commands.size() == 10 && std::ranges::all_of(input.commands, [](const Command& command) {
                    return contracts::holds_alternative<CommandStorage>(command.body);
                }), "only complete storage values enter the world log");
        const auto replay = decode_tick_input(encode_tick_input(input));
        require(replay && *replay == input, "each stored result uses the existing input format");
        auto restored = runtime::strict_engine_factory()(h.bundle, 7, {}, &initial);
        restored->advance(replay->commands);
        const auto image = h.engine->storage_snapshot().image();
        require(restored->storage_snapshot().image() == image, "replay needs no command text, data pack or connected caller");
        view::StorageView current;
        require(current.restore(image).has_value(), "reload all changes");
        const auto root = current.read("probe:f");
        using protocol::nbt::Tag;
        require(root && root->find("count") && *root->find("count") == Tag::int_(2) &&
                root->find("noop") && *root->find("noop") == Tag::byte(0) &&
                root->find("removed") && *root->find("removed") == Tag::int_(2) &&
                root->find("seen") && *root->find("seen") == Tag::int_(1) &&
                root->find("two words") && *root->find("two words") == Tag::string("word"),
                "nested changes update path guards and can supply the next step");
        for (auto failed : {"syntax", "unsupported", "budget"}) {
            h.command(std::string("function probe:") + failed);
            const auto skipped = execute();
            require(h.engine->storage_snapshot().image() == image && std::ranges::none_of(skipped.commands,
                    [](const Command& command) { return contracts::holds_alternative<CommandStorage>(command.body); }),
                    "invalid syntax, unavailable fields and over-budget plans cannot publish a partial prefix");
        }
    }
}
CIRCUIT_TEST("entity eye anchors use the measured offsets in both releases") {
    using gameplay::Entity;
    using enum gameplay::EntityKind;
    const auto check = [](const Entity& body, float expected) {
        require(gameplay::entity_eye_height(body) == expected, "exact anchored eye position");
    };
    for (auto kind : {item, snowball, egg, experience_bottle, ender_pearl, firework_rocket})
        check(Entity(kind), .2125f);
    for (auto kind : {arrow, trident, endermite}) check(Entity(kind), .13f);
    for (auto kind : {experience_orb, area_effect_cloud}) check(Entity(kind), .425f);
    check(Entity(primed_tnt), .15f);
    check(Entity(creeper), 1.445f);
    for (auto kind : {skeleton, stray, bogged}) check(Entity(kind), 1.74f);
    for (auto kind : {zombie, drowned, zombified_piglin}) {
        Entity body(kind);
        check(body, kind == zombified_piglin ? 1.79f : 1.74f);
        body.zombie().baby = true;
        check(body, kind == zombified_piglin ? .97f : .93f);
    }
    const auto farm = [&](gameplay::EntityKind kind, float adult, float young) {
        Entity body(kind);
        check(body, adult);
        body.animal().timers.age = -1;
        check(body, young);
    };
    farm(cow, 1.3f, .665f);
    farm(chicken, .644f, .2975f);
    farm(pig, .765f, .3825f);
    farm(sheep, 1.235f, .6175f);
    check(Entity(cod), .195f);
    check(Entity(tropical_fish), .26f);
    Entity fish(salmon);
    check(fish, .26f);
    fish.fish().variant = 0;
    check(fish, .13f);
    fish.fish().variant = 2;
    check(fish, .39f);
    fish.set_kind(pufferfish);
    check(fish, .2275f);
    fish.fish().puff = 1;
    check(fish, .3185f);
    fish.fish().puff = 2;
    check(fish, .455f);
}

CIRCUIT_TEST("function returns distinguish zero, failure, skipped calls and side effects before an exit") {
    FunctionPack pack;
    pack.add("empty", "");
    pack.add("pass", "scoreboard players add calls v 1");
    pack.add("positive", "scoreboard players add calls v 1\nreturn 7\nscoreboard players add calls v 100");
    pack.add("negative", "return -4");
    pack.add("zero", "return 0");
    pack.add("fail", "return fail");
    pack.add("limit", "return 2147483647");
    pack.add("min", "return -2147483648");
    pack.add("extra", "function probe:pass\nreturn fail");
    pack.add("normal", "function probe:positive\nscoreboard players add calls v 2\nreturn 44");
    pack.add("nested", "return run function probe:negative\nreturn 1");
    pack.add("skip", "execute if entity @a[name=absent] run return 9\nreturn 10");
    pack.add("stopped", "return run execute as @a[name=absent] run return 9\nreturn 10");
    pack.add("nothing", "return run function probe:pass\nreturn 21");
    pack.add("missing", "return run scoreboard players get absent v");
    pack.add("selected", "execute as @a[sort=nearest] if score @s v matches 8.. run return run scoreboard players get @s v\nreturn 10");
    pack.add("first", "return run execute as @a[sort=nearest] run scoreboard players get @s v");
    pack.add("then", "execute if function probe:zero run return 8\nexecute unless function probe:pass run return 13\nreturn 14");
    pack.add("both", "execute store result score Inner v run return run execute store success score Flag v run function probe:negative");
    pack.add("aborted", "execute store result score Inner v run return run execute store success score Flag v "
                        "if entity @a[name=absent] run function probe:positive");
    pack.add("one", "return run function #probe:first");
    pack.add("two", "return run function #probe:after");
    pack.add("cycle", "execute if function #probe:loop run return fail");
    pack.add("unknown", "execute if function probe:absent run return 8");
    pack.add("invalid", "return 8\nreturn 2147483648");
    pack.add("too_late", "scoreboard players add calls v 1\nexecute unless function probe:invalid run return 3");
    pack.write("data/probe/tags/function/pair.json", R"({"values":["probe:positive","probe:negative"]})");
    pack.write("data/probe/tags/function/first.json", R"({"values":["probe:zero","probe:positive"]})");
    pack.write("data/probe/tags/function/after.json", R"({"values":["probe:pass","probe:positive"]})");
    pack.write("data/probe/tags/function/failed.json", R"({"values":["probe:fail","probe:extra"]})");
    pack.write("data/probe/tags/function/wrapped.json", R"({"values":["probe:limit","probe:positive"]})");
    pack.write("data/probe/tags/function/no_result.json", R"({"values":["probe:empty","probe:pass"]})");
    pack.write("data/probe/tags/function/loop.json", R"({"values":["probe:cycle"]})");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        Host h(version, portal_rules);
        const std::array online{server::CommandPlayer{{1, 1}, "Alice", {.5, 0, .5}, 1},
                                server::CommandPlayer{{2, 2}, "bob", {5, 0, .5}, 1},
                                server::CommandPlayer{{3, 3}, "carol", {8, 0, .5}, 1}};
        const auto fingerprint = data->fingerprint();
        std::map<std::string, std::int32_t> rules;
        server::Scoreboard board;
        server::CommandSource source{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                     &board, {true, "Alice", online}};
        auto apply = [&](std::string_view cmd, server::Scoreboard& output) {
            CommandQueue queue;
            auto report = data->functions.execute(cmd, source, queue);
            require(report.has_value(), report ? cmd : std::string_view(report.error()));
            for (const auto& op : queue.drain())
                require(output.apply(contracts::get<ScoreMutation>(op.body)).has_value(), "ordinary score admissions");
            return *report;
        };
        for (auto cmd : {"scoreboard objectives add v dummy", "scoreboard players set Alice v 3",
                         "scoreboard players set bob v 8", "scoreboard players set carol v 10",
                         "scoreboard players set calls v 0", "scoreboard players set T v -99",
                         "scoreboard players set OK v -99"})
            apply(std::format("execute run {}", cmd), board);
        auto stored = [&](std::string_view tail, int result, int success, int calls = 0) {
            auto output = board;
            const auto cmd = std::format("execute store result score T v store success score OK v {}", tail);
            apply(cmd, output);
            require(output.get({"T", "v"}) == result && output.get({"OK", "v"}) == success &&
                    output.get({"calls", "v"}) == calls, cmd);
            return output;
        };
        stored("run return 0", 0, 1);
        stored("run return fail", 0, 0);
        stored("run function probe:empty", -99, -99);
        stored("run function probe:pass", -99, -99, 1);
        stored("run function probe:positive", 7, 1, 1);
        stored("run function probe:negative", -4, 1);
        stored("run function probe:zero", 0, 1);
        stored("run function probe:fail", 0, 0);
        stored("run function probe:min", INT32_MIN, 1);
        stored("run function probe:normal", 44, 1, 3);
        stored("run function probe:nested", -4, 1);
        stored("run function probe:skip", 10, 1);
        stored("run function probe:stopped", 0, 0);
        stored("run function probe:nothing", 0, 0, 1);
        stored("run function probe:missing", 0, 0);
        stored("run function probe:selected", 8, 1);
        stored("run function probe:first", 3, 1);
        stored("run function probe:then", 13, 1, 1);
        stored("run function probe:one", 0, 1);
        stored("run function probe:two", 7, 1, 2);
        stored("run function #probe:pair", 3, 1, 1);
        stored("run function #probe:first", 7, 1, 1);
        stored("run function #probe:failed", 0, 1, 1);
        stored("run function #probe:wrapped", INT32_MIN + 6, 1, 1);
        stored("run function #probe:no_result", -99, -99, 1);
        stored("if function probe:negative run return 8", 8, 1);
        stored("if function probe:zero run return 8", -99, -99);
        stored("if function probe:fail run return 8", -99, -99);
        stored("unless function probe:empty run return 8", 8, 1);
        stored("unless function #probe:first run return 8", 8, 1);
        stored("if function #probe:after run return 8", 8, 1, 2);
        auto both = stored("run function probe:both", -4, 1);
        require(both.get({"Inner", "v"}) == -4 && both.get({"Flag", "v"}) == 1, "both callback levels");
        auto empty = stored("run function probe:aborted", 0, 0);
        require(!empty.get({"Inner", "v"}) && !empty.get({"Flag", "v"}), "no immediate command callback");
        const auto reject = [&](std::string_view cmd) {
            CommandQueue queue;
            require(!data->functions.execute(cmd, source, queue) && !queue.size() && queue.next_admission() == 1, cmd);
        };
        for (auto cmd : {"return", "return -2147483649", "return +3", "return 3.0", "return fail 1", "return run",
                         "execute unless function probe:positive",
                         "execute if function probe:invalid run return 8", "execute if function probe:cycle run return fail",
                         "execute if entity @a[name=absent] run return run missing"})
            reject(cmd);
        rules["maxCommandChainLength"] = 1;
        reject("execute if function probe:positive run return 8");
        rules.clear();
        source.sender.allowed = false;
        reject("return 7");
        reject("execute if function probe:positive run return 8");
        reject("function probe:positive");
        Host old(version, player_rules);
        const auto legacy = pack.load(version);
        const auto old_fingerprint = legacy->fingerprint();
        server::CommandSource previous{{}, old.bundle, old_fingerprint, rules, *old.engine, 0, 1, false, level,
                                       &board, {true, "Alice", online}};
        require(!legacy->functions.execute("function probe:zero", previous, old.queue) &&
                !legacy->functions.execute("return 7", previous, old.queue), "return syntax stays out of prior rule sets");
    }
}

CIRCUIT_TEST("function placement returns wait for committed edits, survive frozen calls and stay private after reconnect") {
    FunctionPack pack;
    pack.add("positive", "return 7");
    pack.add("negative", "return -4");
    pack.write("data/probe/tags/function/pair.json", R"({"values":["probe:positive","probe:negative"]})");
    pack.add("block", "data modify storage probe:fun trace append value 13\nreturn run setblock 2 4 2 gold_block");
    pack.add("place", R"(data modify storage probe:fun trace append value 39
execute if function probe:block run return 55
data modify storage probe:fun trace append value 40
return 21)");
    pack.add("fill", "return run execute store result storage probe:fun raw int 1 run fill 2 4 2 4 4 2 glass");
    pack.add("changed", "execute if function probe:fill run data modify storage probe:fun mark set value 123\n"
                        "return -7");
    pack.add("same", "execute unless function probe:fill run data remove storage probe:fun mark\nreturn 8");
    pack.add("bare", "return run setblock 2 4 2 glass");
    pack.add("opposite", "execute unless function probe:bare run return fail\nreturn 8");
    pack.add("score", "execute if function probe:bare run scoreboard players set changed v 33\nreturn -9");
    pack.add("edit", "execute unless function probe:bare run data merge storage probe:fun {added:1}\n"
                     "data modify storage probe:fun key set value 4\ndata remove storage probe:fun trace\nreturn 5");
    pack.add("rejected", "execute if function probe:block run return 34\n"
                         "data modify storage probe:fun trace append from storage probe:fun key\nreturn 0");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false,
               [](const VersionBundle& bundle, std::uint64_t seed, runtime::EngineOptions options, const WorldDump* world) {
                   options.store_number = server::storage_edit::assign;
                   return runtime::server_engine_factory()(bundle, seed, options, world);
               });
        view::Sessions::Config config{2, 2, 1, 64, 1000, start};
        config.allow_local_commands = true;
        config.data = data;
        auto menu = view::operator_menu(h.bundle, 2, true, false,
            {.items = true, .data = true, .player_data = true, .storage = true});
        config.local_command_tree = h.out.share(menu.packet);
        config.command_help = menu.help;
        TickSessions sessions(h.bundle, std::move(config), h.queue);
        sessions.restore(h.engine->dump());
        const auto chat = h.packet("system_chat");
        const auto process = [&] {
            sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
        };
        const auto advance = [&] {
            sessions.prepare_tick(*h.engine);
            const TickInput input{h.engine->time() + 1, h.queue.drain()};
            h.engine->advance(input.commands);
            sessions.publish(*h.engine, h.out);
            h.out.flush();
            return input;
        };
        const auto tick = [&] { process(); return advance(); };
        const auto board = [&] { return Scoreboard::restore(h.engine->score_snapshot().image()).value(); };
        const auto stored = [&] {
            view::StorageView current;
            require(current.restore(h.engine->storage_snapshot().image()).has_value(), "stored image");
            return current.read("probe:fun").value();
        };
        const auto result = [&](std::string_view id, int number) {
            return h.wire.system_chat(view::command_feedback::function_result(id, number));
        };
        h.join();
        tick();
        h.command("gamemode creative");
        h.command("scoreboard objectives add v dummy");
        h.command("data merge storage probe:fun {trace:[]}");
        tick();
        h.selected({chat});
        h.command("return 8");
        h.command("return fail");
        process();
        require(h.selected({chat}).empty() && !h.queue.size(), "standalone returns are silent");
        h.command("execute store result score T v run function #probe:pair");
        tick();
        auto packets = h.selected({chat});
        require(packets.size() == 3 && packets[1] == result("probe:positive", 7) &&
                packets[2] == result("probe:negative", -4) && board().get({"T", "v"}) == 3,
                "individual replies precede the one aggregate score");
        h.command("function probe:rejected");
        process();
        require(!h.queue.size() && h.selected({chat}).size() == 1, "unsupported branch cannot admit a prefix");
        constexpr auto call = "execute store result score T v store success score OK v run function probe:place";
        const auto frozen = h.engine->dump();
        const auto baseline = runtime::strict_engine_factory()(h.bundle, 7, {}, &frozen);
        sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.command(call);
        process();
        packets = h.selected({chat});
        const auto pending = h.queue.drain();
        require(packets.size() == 1 && pending.size() == 3 &&
                contracts::get<StoredPlacement>(pending.back().body).conditional() &&
                !board().get({"OK", "v"}), "only scheduling is visible before the real result");
        const auto receipt = h.engine->apply_command_prefix(pending);
        sessions.commit_prefix(pending, receipt);
        sessions.publish(*baseline, h.out);
        h.out.flush();
        require(h.selected({chat}) == std::vector<Bytes>{result("probe:place", 55)} &&
                h.engine->time() == frozen.time, "one positive reply without advancing time");
        sessions.publish(*baseline, h.out);
        h.out.flush();
        require(h.selected({chat}).empty(), "a second frozen poll emits no result");
        h.engine->advance({});
        sessions.publish(*h.engine, h.out);
        h.out.flush();
        sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        require(h.selected({chat}).empty() && board().get({"T", "v"}) == 55 &&
                board().get({"OK", "v"}) == 1, "no duplicate result at close");
        const auto original = h.engine->dump();
        h.command(call);
        const auto applied = tick();
        packets = h.selected({chat});
        require(packets.size() == 2 && packets.back() == result("probe:place", 21) &&
                board().get({"T", "v"}) == 21, "unchanged follows the second arm");
        using protocol::nbt::Tag;
        auto expected = Tag::list(protocol::nbt::TagType::int_);
        for (int n : {39, 13, 39, 13, 40}) expected.push(Tag::int_(n));
        const auto root = stored();
        require(root.find("trace") && *root.find("trace") == expected, "both observed side-effect sequences");
        const auto replay = decode_tick_input(encode_tick_input(applied));
        runtime::EngineOptions options;
        options.store_number = server::storage_edit::assign;
        auto copy = runtime::strict_engine_factory()(h.bundle, 7, options, &original);
        require(replay && *replay == applied, "independent typed branch operands");
        copy->advance(replay->commands);
        require(copy->storage_snapshot().image() == h.engine->storage_snapshot().image() &&
                copy->score_snapshot().image() == h.engine->score_snapshot().image(),
                "no caller, function pack or packet state is required to recover the result");
        h.command("execute store result score T v store success score OK v run function probe:score");
        tick();
        require(board().get({"T", "v"}) == -9 && board().get({"changed", "v"}) == 33, "score arm");
        h.command("execute store result score T v store success score OK v run function probe:opposite");
        tick();
        require(board().get({"T", "v"}) == 0 && board().get({"OK", "v"}) == 0, "unless arm returns failure");
        h.command("function probe:edit");
        tick();
        const auto updated = stored();
        require(updated.find("added") && updated.find("key") && *updated.find("key") == Tag::int_(4) &&
                !updated.find("trace"), "root merge, literal set and removal retain order");
        h.command("execute store result score T v run function probe:changed");
        tick();
        const auto mixed = stored();
        require(mixed.find("raw") && *mixed.find("raw") == Tag::int_(2) && mixed.find("mark") &&
                *mixed.find("mark") == Tag::int_(123) && board().get({"T", "v"}) == -7,
                "the live writer stores the actual fill count before a branch edits the same root");
        h.command("execute store result score T v run function probe:same");
        tick();
        const auto repeated = stored();
        require(repeated.find("raw") && *repeated.find("raw") == Tag::int_(0) && !repeated.find("mark") &&
                board().get({"T", "v"}) == 8, "a repeated fill runs the zero-count edit only");
        h.selected({chat});
        h.command("function probe:bare");
        process();
        require(h.selected({chat}).size() == 1, "the old connection sees its schedule");
        const auto old = h.id;
        h.network.leave(old);
        h.join();
        h.read = 0;
        const auto reconnect = tick();
        require(h.id.slot == old.slot && h.id.generation != old.generation && !reconnect.commands.empty() &&
                contracts::get<StoredPlacement>(reconnect.commands.front().body).return_only &&
                h.selected({chat}).empty(), "a reused connection slot never receives an old return");
        h.command("function probe:bare");
        process();
        h.selected({chat});
        h.network.leave(h.id);
        tick();
        require(h.selected({chat}).empty(), "a departed caller receives no delayed return");
    }
}

CIRCUIT_TEST("function macros bind each argument source at invocation and reject an entire invalid expansion") {
    FunctionPack pack;
    pack.add("parse", "$return $(n)");
    pack.add("call", "$return run function probe:parse {n:$(n)}");
    pack.add("number", R"(scoreboard players set Began v 1
$scoreboard players set Inner v $(n)
$return $(m))");
    pack.add("early", "scoreboard players set Late v 9\nreturn 7\n$return $(n)");
    pack.add("outer", "scoreboard players set Before v 1\nfunction probe:parse {n:\"bad\"}\n"
                      "scoreboard players set After v 2\nreturn 8");
    pack.add("forward", "scoreboard players set Start v 1\nreturn run function probe:parse");
    pack.add("first", "scoreboard players add Prefix v 1\nreturn 7");
    pack.add("last", "scoreboard players add Prefix v 10\nreturn -2");
    pack.write("data/probe/tags/function/group.json", R"({"values":["probe:first","probe:parse","probe:last"]})");
    pack.add("later", "data modify storage probe:fun nested set value {n:44}\n"
                      "return run function probe:parse with storage probe:fun nested");
    pack.add("slot", "$return $(count)");
    pack.add("health", "$return $(Health)");
    pack.add("source", "$data modify storage probe:fun source set value \"$(id)\"\nreturn 1");
    pack.add("recur", R"($data modify storage probe:fun trace append value $(n)
data remove storage probe:fun route[0]
execute if data storage probe:fun route[0] run function probe:recur with storage probe:fun route[0]
$return $(n))");
    pack.add("loop", "scoreboard players set Bad v 1\n$function probe:loop {n:$(n)}");
    pack.add("raw", "$data modify storage probe:fun value set value \"$(n)$(m)\"\nreturn 5");
    pack.add("digit", "$return $(1)$(é)");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(data->functions.notes().empty(), "all supported v15 macro bodies load");
        Host h(version, portal_rules);
        view::Sessions::Config config{2, 2, 1, 64, 1000, start};
        config.allow_local_commands = true;
        config.data = data;
        auto menu = view::operator_menu(h.bundle, 2, true, false,
            {.items = true, .data = true, .player_data = true, .storage = true});
        config.local_command_tree = h.out.share(menu.packet);
        config.command_help = menu.help;
        TickSessions sessions(h.bundle, std::move(config), h.queue);
        sessions.restore(h.engine->dump());
        const auto chat = h.packet("system_chat");
        const auto tick = [&] {
            sessions.process(h.network, h.out, *h.engine);
            sessions.prepare_tick(*h.engine);
            TickInput input{h.engine->time() + 1, h.queue.drain()};
            require(decode_tick_input(encode_tick_input(input)) == input, "expanded writes replay as ordinary inputs");
            h.engine->advance(input.commands);
            sessions.publish(*h.engine, h.out);
            h.out.flush();
            return input;
        };
        const auto board = [&] { return Scoreboard::restore(h.engine->score_snapshot().image()).value(); };
        const auto stored = [&] {
            view::StorageView current;
            require(current.restore(h.engine->storage_snapshot().image()).has_value(), "macro storage image");
            return current.read("probe:fun").value();
        };
        h.join();
        tick();
        h.command("gamemode creative");
        h.command("scoreboard objectives add v dummy");
        h.command("data merge storage probe:fun {n:19,nested:{n:12},rows:[{n:1},{n:2}],trace:[],route:[{n:11},{n:22},{n:33}]}");
        tick();
        const auto run = [&](std::string_view id, int expected, int success = 1) {
            h.selected({chat});
            h.command(std::string("execute store result score T v store success score OK v run function ") + std::string(id));
            tick();
            const auto scores = board();
            require(scores.get({"T", "v"}) == expected && scores.get({"OK", "v"}) == success, id);
            return h.selected({chat});
        };
        using namespace view::command_feedback;
        const auto args = strings({"probe:parse"});
        const auto schedule = h.wire.system_chat(translated("commands.function.scheduled.single", args));
        require(run("probe:parse {n:5.0f,unused:\"ok\"}", 5) ==
                std::vector<Bytes>{schedule, h.wire.system_chat(function_result("probe:parse", 5))},
                "the chat reply names the function without its argument text");
        run("probe:parse {n:true}", 1);
        run("probe:parse {n:2,n:3}", 3);
        run("probe:digit {\"1\":1,\"é\":9}", 19);
        run("probe:call {n:\"-42\"}", -42);
        const auto missing = run("probe:parse", 0, 0);
        auto context = Tag::list(protocol::nbt::TagType::compound);
        auto name = Tag::compound();
        name.set("", Tag::string("probe:parse"));
        context.push(std::move(name));
        context.push(translated("commands.function.error.missing_arguments", args));
        require(missing == std::vector<Bytes>{schedule, h.wire.system_chat(red_line(
                    translated("commands.function.instantiationFailure", std::move(context))))},
                "missing arguments fail after scheduling and before the first instruction");
        run("probe:number {n:17}", 0, 0);
        run("probe:number {n:17,m:\"bad\"}", 0, 0);
        run("probe:early {n:\"bad\"}", 0, 0);
        require(!board().get({"Began", "v"}) && !board().get({"Inner", "v"}) && !board().get({"Late", "v"}),
                "validate even unreachable expansions before side effects");
        run("probe:number {n:17,m:4}", 4);
        require(board().get({"Inner", "v"}) == 17, "expanded score update");
        run("probe:outer", 8);
        require(board().get({"Before", "v"}) == 1 && board().get({"After", "v"}) == 2,
                "a failed nested call does not discard the caller's other lines");
        run("probe:forward", 8);
        require(board().get({"Start", "v"}) == 1, "a failed forward does not invoke the outer result callback");
        run("#probe:group", 0, 0);
        require(board().get({"Prefix", "v"}) == 1, "a failed member preserves the completed prefix and ends the tag");
        run("#probe:group {n:6}", 11);
        require(board().get({"Prefix", "v"}) == 12, "tag members share one argument compound");
        run("probe:parse with storage probe:fun", 19);
        run("probe:parse with storage probe:fun nested", 12);
        run("probe:parse with storage probe:fun rows[-1]", 2);
        run("probe:parse with storage probe:fun rows[{n:1}]", 1);
        const auto absent = run("probe:parse with storage probe:fun absent", 0, 0);
        require(absent == std::vector<Bytes>{h.wire.system_chat(red_line(
                    translated("arguments.nbtpath.nothing_found", strings({"absent"}))))},
                "argument lookup fails before scheduling");
        run("probe:parse with storage probe:fun n", 0, 0);
        run("probe:parse with storage probe:fun rows[]", 0, 0);
        run("probe:later", 44);
        run("probe:recur with storage probe:fun route[0]", 11);
        const auto image = stored();
        const auto* trace = image.find("trace");
        require(trace && trace->items() == std::vector<Tag>{Tag::int_(11), Tag::int_(22), Tag::int_(33)},
                "each recursive call binds its own current source");
        run("probe:raw {n:\"$(m)\",m:\"bar\"}", 5);
        const auto text = stored();
        require(text.find("value") && *text.find("value") == Tag::string("$(m)bar"), "single substitution pass");
        h.command("item replace entity @s weapon.mainhand with stone 6");
        h.command("setblock 3 4 3 barrel");
        tick();
        run("probe:slot with entity @s SelectedItem", 6);
        run("probe:health with entity @s", 20);
        run("probe:source with block 3 4 3", 1);
        const auto root = stored();
        require(root.find("source") && *root.find("source") == Tag::string("minecraft:barrel"), "block source");
        const auto first = h.queue.next_admission();
        h.command("function probe:loop {n:1}");
        require(tick().commands.empty() && h.queue.next_admission() == first && !board().get({"Bad", "v"}),
                "an unbounded dynamic cycle cannot admit a partial program");
    }
}


CIRCUIT_TEST("a message function stages deliveries and forwards the recipient count only after authorization") {
    FunctionPack pack;
    pack.add("broadcast", "say welcome @a\nexecute as bob run msg @s hi\nreturn run title @a reset");
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(data->functions.size() == 1 && !pack.load(version)->functions.size(), "v15 message capability");
        Host h(version, portal_rules);
        const std::array online{server::CommandPlayer{{1, 1}, "Alice", {.5, 0, .5}, 1},
                                server::CommandPlayer{{2, 2}, "bob", {5, 0, .5}, 1}};
        const auto fingerprint = data->fingerprint();
        std::map<std::string, std::int32_t> rules;
        server::Scoreboard board;
        server::CommandSource source{{}, h.bundle, fingerprint, rules, *h.engine, 0, 1, false, level,
                                     &board, {true, "Alice", online}};
        CommandQueue queue;
        constexpr auto call = "function probe:broadcast";
        require(!data->functions.execute(call, source, queue) && queue.size() == 0, "codec unavailable");
        source.message_wire = [&]() -> const server::Wire& { return h.wire; };
        const auto result = data->functions.execute(call, source, queue);
        require(result && result->returns.size() == 1 && result->returns[0].success &&
                result->returns[0].value == 2 && queue.size() == 0, "the terminal title reached both players");
        const auto& sent = result->notifications.messages;
        require(sent.size() == 4 && sent[0].broadcast && sent[1].audience == std::vector{online[1].key} &&
                sent[2].audience == sent[1].audience && sent[3].audience.size() == 2, "ordered deliveries");
    }
}

CIRCUIT_TEST("execute on follows loaded projectile and combat actors without changing the source frame") {
    FunctionPack pack;
    pack.add("source", "return run execute as @n[type=trident] on origin on target run scoreboard players get @s v");
    pack.add("empty", "return run execute as @n[type=trident] on owner run scoreboard players get @s v\n"
                      "scoreboard players set leaked v 1");
    pack.add("after", "execute store result score skipped v as @n[type=trident] on owner run scoreboard players get @s v\n"
                      "return 3");
    pack.add("invalid", "execute on not_a_relation run return 1");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = pack.load(version, portal_rules);
        require(data->functions.size() == 3 && !pack.load(version)->functions.size(), "only v15 accepts these redirects");
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        constexpr auto nether = DimensionId::the_nether;
        constexpr PlayerKey bob{1, 2}, away{1, 3};
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = entity::Uuid{33, 48};
        for (auto world : {level, nether})
            state.level(world).chunks.emplace_back(WorldDump::Chunk{{}, 1, ChunkLevel::entity_ticking, 31, 31});
        const auto add = [&](EntityKind kind, DimensionId world = level) -> Entity& {
            auto& e = state.level(world).entities.emplace_back(kind);
            e.assign_spawn_id({state.next_entity_id++});
            e.uuid = {92, e.id.value};
            e.seeded = true;
            e.own_random = 871;
            e.position = {3.5, 6., 5.5};
            return e;
        };
        auto& archer = add(EntityKind::skeleton);
        archer.undead().activity.target = bob;
        const auto shooter = archer.uuid;
        auto& trident = add(EntityKind::trident).trident();
        trident.projectile = {items::trident, 1};
        trident.mob_owner = shooter;
        trident.fire = bundle.protocol == 769 ? -1 : 0;
        const auto arrow = [&](entity::Uuid owner) {
            auto& e = add(EntityKind::arrow);
            auto& shot = e.arrow().shot.emplace();
            shot.set_mob_owner(owner);
            shot.has_origin = shot.pickup_disabled = true;
            shot.weapon = {items::bow, 1};
            return e.uuid.text();
        };
        const auto launched = arrow(shooter);
        const auto gone = arrow({41, 88});
        const auto remote = arrow(add(EntityKind::skeleton, nether).uuid);
        const auto drop = [&](std::optional<entity::Uuid> source_id) {
            auto& e = add(EntityKind::item);
            e.item().stack = {items::stone, 1};
            require(e.set_item_owner(player) && e.set_item_thrower(source_id), "distinct source and recipient");
            return e.uuid.text();
        };
        const auto by_player = drop(entity::Uuid{bob.hi, bob.lo});
        const auto by_mob = drop(shooter);
        const auto unknown = drop(entity::Uuid{21, 22});
        const auto owner_only = drop({});
        add(EntityKind::snowball).snowball().thrown = SnowballThrow{bob};
        add(EntityKind::egg).egg().thrown = SnowballThrow{away};
        auto& neutral = add(EntityKind::arrow).arrow().shot.emplace();
        neutral.ownerless = neutral.has_origin = neutral.pickup_disabled = true;
        auto& wounded = add(EntityKind::cod);
        wounded.tick_count = 100;
        require(wounded.set_animal_attacker({.owner = bob, .player = true, .mob = true, .live_769 = bundle.protocol == 769}),
                "the last attacker at age 100");
        auto& caller = state.players.emplace_back();
        caller.player = player;
        caller.avatar.emplace().position = {.5, 0, .5};
        caller.profile.contact = {bob, shooter, 7, 55};
        auto& remote_player = state.players.emplace_back();
        remote_player.player = bob;
        auto& other = remote_player.avatar.emplace();
        other.dimension = nether;
        other.position = {9.5, 73.5, 2.5};
        remote_player.profile.contact = {player, {player.hi, player.lo}, 3, 97};
        canonicalize(state);
        auto engine = runtime::strict_engine_factory()(bundle, 0, {}, &state);
        const auto before = engine->dump();
        std::array online{server::CommandPlayer{player, "Alice", {.5, 0, .5}, 1},
                          server::CommandPlayer{bob, "bob", {9.5, 73.5, 2.5}, 0}};
        online[1].dimension = nether;
        const auto fingerprint = data->fingerprint();
        std::map<std::string, std::int32_t> rules;
        Scoreboard board;
        require(board.create("v").has_value() && board.set({"Alice", "v"}, 11) &&
                board.set({"bob", "v"}, 33) && board.set({shooter.text(), "v"}, 22), "distinct actor scores");
        CommandQueue queue;
        server::CommandSource source{{}, bundle, fingerprint, rules, *engine, 0, 1, false, level,
                                    &board, {true, "Alice", online}};
        const auto run = [&](std::string_view command) {
            source.settled = queue.next_admission();
            return data->functions.execute(command, source, queue);
        };
        const auto start = queue.next_admission();
        require(!run("function probe:source") && queue.next_admission() == start, "no relation without entity reads");
        source.read_entity = [](const Entity&, std::string_view) -> server::CommandSource::DataField { return {}; };
        const auto check = [&](std::string_view tail, std::optional<int> expected) {
            const auto command = std::string("execute store result score result v store success score ok v ") +
                                 std::string(tail);
            const auto report = run(command);
            require(report.has_value(), command);
            const auto writes = queue.drain();
            require(decode_tick_input(encode_tick_input({1, writes}))->commands == writes,
                    "the replay contains only concrete resolved inputs");
            auto preview = board;
            for (const auto& input : writes)
                require(preview.apply(contracts::get<ScoreMutation>(input.body)).has_value(), "score preview");
            const auto value = preview.get({"result", "v"});
            require((expected ? value == *expected : !value) && !preview.get({"leaked", "v"}) &&
                    !preview.get({"skipped", "v"}), command);
            if (expected) require(preview.get({"ok", "v"}) == int(*expected != 0), command);
            else require(writes.empty(), "a missing relation sends no terminal value");
        };
        const auto query = [&](std::string_view chain, std::optional<int> expected) {
            check(std::string(chain) + " run scoreboard players get @s v", expected);
        };
        query("as " + launched + " on origin", 22);
        query("as " + launched + " in the_nether on origin at @s if dimension overworld", 22);
        query("as " + launched + " on origin on target", 33);
        query("as " + by_player + " on origin at @s if dimension the_nether", 33);
        query("as " + by_player + " on owner", {});
        query("as " + by_mob + " on origin", 22);
        query("as " + by_mob + " on origin on target", 33);
        query("as " + unknown + " on origin", {});
        query("as " + owner_only + " on origin", {});
        query("as " + owner_only + " on owner", {});
        query("as " + remote + " on origin", {});
        query("as " + gone + " on origin", {});
        query("as @n[type=trident] on owner", {});
        query("as @n[type=snowball] on origin if dimension overworld", 33);
        query("as @n[type=snowball] on origin at @s if dimension the_nether", 33);
        query("as @n[type=egg] on origin", {});
        query("as @n[type=trident] on target", {});
        query("as @n[type=trident] on origin on origin", {});
        query("on origin", {});
        query("as @n[type=cod] on attacker", 33);
        query("on attacker", 22);
        query("in the_nether on attacker if dimension the_nether", 22);
        query("on attacker on target on attacker", 11);
        query("as @n[type=snowball] on origin on attacker at @s if dimension overworld", 11);
        check("run function probe:source", 33);
        check("run function probe:empty", 0);
        check("run function probe:after", 3);
        const auto positions = [&](std::string_view suffix, DimensionId world, BlockPos at) {
            require(run(std::string("execute as @n[type=snowball] on origin ") + std::string(suffix) +
                        " run setblock ~ ~ ~ glass").has_value(), suffix);
            const auto writes = queue.drain();
            require(writes.size() == 1 && writes[0].dimension == world &&
                    contracts::get<SetBlock>(writes[0].body).pos == at, "only at moves the position and world");
        };
        positions("", level, {0, 0, 0});
        positions("at @s", nether, {9, 73, 2});
        online[1].key = {1, 99};
        query("as @n[type=snowball] on origin", {});
        query("as " + by_player + " on origin", {});
        online[1].key = bob;
        query("as @n[type=snowball] on origin", 33);
        query("as " + by_player + " on origin", 33);
        require(!run("execute on") && !run("execute on origin") && !run("execute on unknown run return 1"),
                "missing command or unsupported relation");
        source.sender.allowed = false;
        require(!run("function probe:source") && !queue.size() && engine->dump() == before,
                "projections leave the world untouched and require the calling operator");
    }
}

} // namespace
} // namespace circuit::test::avatar
