// SPDX-License-Identifier: AGPL-3.0-only
// Conversations of tools/probe (commands/talk_*) against the same commands here.
#include "pack_exchange.hpp"

namespace circuit::test::exchange {
namespace {

// Both releases run even when the first one differs.
template <class Prepare>
void talk(const std::string& name, const std::string& pack, Prepare prepare) {
    std::string failures;
    for (const bool modern : {false, true}) {
        const auto data = content(modern, pack);
        if (!data) continue;
        const std::string version = modern ? "1.21.8" : "1.21.4";
        try {
            Server server(("java-" + version).c_str(), data, {}, false, [](view::Sessions::Config& config) {
                config.local_seed = 0;
            });
            prepare(server, *data, modern);
            const auto state = server.engine->dump();
            server.engine = runtime::server_engine_factory()(server.bundle, 0, server.options, &state);
            replay(server, name + "-" + version);
        } catch (const std::exception& error) {
            failures += std::string(failures.empty() ? "" : "\n") + error.what();
        }
    }
    require(failures.empty(), failures);
}

struct PackTalk {
    const char* folder;              // below tests/fixtures/commands
    std::vector<std::string> packs;
    std::string experiments{};
    std::map<std::string, std::string> written{}; // files too large for the repository
};
void pack_talk(const std::string& name, bool modern, PackTalk from = {"talk_packs", {"one", "two"}}) {
    const auto* jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
    if (!jar) return;
    const char* version = modern ? "java-1.21.8" : "java-1.21.4";
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    PackExchange files;
    files.options.vanilla_jar = jar;
    const bool placement = name.starts_with("talk_place-");
    if (placement) from = {"talk_place", {"lab"}};
    const auto source = fs::path(CIRCUIT_SOURCE_DIR "/tests/fixtures/commands") / from.folder;
    for (const auto& pack : from.packs) {
        const auto dir = files.root / pack;
        fs::copy(source / pack, dir, fs::copy_options::recursive);
        files.options.packs.push_back(dir);
    }
    for (const auto& [path, text] : from.written) std::ofstream(files.root / path, std::ios::binary) << text;
    auto loaded = from.experiments.empty() ? server::load_server_data(bundle, files.options)
        : server::load_experimental_server_data(bundle, files.options, from.experiments);
    require(loaded.has_value(), loaded ? "" : loaded.error());
    files.active = std::make_shared<server::ServerData>(std::move(*loaded));
    Server server(version, files.active, {}, false, [&](view::Sessions::Config& config) {
        config.local_seed = 0;
        files.configure(config);
    });
    files.host = &server;
    server.edit_pack = [&](std::string_view line) { files.edit(line); };
    if (placement) {
        server.options.generator = server::world_generator(bundle, *files.active->packs, {}, 0);
        // Position of the recorded player for commands with no coordinates.
        (void)server.command(modern ? "tp @s -2.5 -60 -5.5" : "tp @s -6.5 -60 3.5");
    }
    if (name.starts_with("talk_selected-")) (void)server.command(modern ? "tp @s 2.5 -60 -7.5" : "tp @s 7.5 -60 -8.5");
    auto state = server.engine->dump();
    require(server::rebind_packs(state, *files.active, *files.active).has_value(), "initial load");
    server.engine = runtime::server_engine_factory()(bundle, 0, server.options, &state);
    replay(server, name);
}

CIRCUIT_TEST("pack conversation with broken winning entries (1.21.4)") { pack_talk("talk_broken-1.21.4", false); }
CIRCUIT_TEST("pack conversation with broken winning entries (1.21.8)") { pack_talk("talk_broken-1.21.8", true); }
CIRCUIT_TEST("pack conversation with reload and selection (1.21.4)") { pack_talk("talk_packs-1.21.4", false); }
CIRCUIT_TEST("pack conversation with reload and selection (1.21.8)") { pack_talk("talk_packs-1.21.8", true); }

const PackTalk two_experiments{"talk_experiments", {"one"}, "trade_rebalance+minecart_improvements"};
CIRCUIT_TEST("pack conversation with two built-in experiments (1.21.4)") { pack_talk("talk_experiments-1.21.4", false, two_experiments); }
CIRCUIT_TEST("pack conversation with two built-in experiments (1.21.8)") { pack_talk("talk_experiments-1.21.8", true, two_experiments); }
CIRCUIT_TEST("conversation with a pack of its own registry entries (1.21.4)") { pack_talk("talk_custom-1.21.4", false, {"talk_custom", {"lab"}}); }
CIRCUIT_TEST("conversation with a pack of its own registry entries (1.21.8)") { pack_talk("talk_custom-1.21.8", true, {"talk_custom", {"lab"}}); }

CIRCUIT_TEST("conversation with every advancement trigger and with broken advancements (1.21.4)") {
    pack_talk("talk_triggers-1.21.4", false, {"talk_triggers", {"wide"}});
}
CIRCUIT_TEST("conversation with every advancement trigger and with broken advancements (1.21.8)") {
    pack_talk("talk_triggers-1.21.8", true, {"talk_triggers", {"wide"}});
}

CIRCUIT_TEST("predicates about entities, places and chances answer like the official servers (1.21.4)") {
    pack_talk("talk_predicates-1.21.4", false, {"talk_predicates", {"lab"}});
}
CIRCUIT_TEST("predicates about entities, places and chances answer like the official servers (1.21.8)") {
    pack_talk("talk_predicates-1.21.8", true, {"talk_predicates", {"lab"}});
}
CIRCUIT_TEST("selectors with predicates of a pack find what the official servers find (1.21.4)") {
    pack_talk("talk_selected-1.21.4", false, {"talk_selected", {"lab"}});
}
CIRCUIT_TEST("selectors with predicates of a pack find what the official servers find (1.21.8)") {
    pack_talk("talk_selected-1.21.8", true, {"talk_selected", {"lab"}});
}
CIRCUIT_TEST("odd items and item tests are refused or never true like on the official servers (1.21.4)") { pack_talk("talk_odd_items-1.21.4", false, {"", {}}); }
CIRCUIT_TEST("odd items and item tests are refused or never true like on the official servers (1.21.8)") { pack_talk("talk_odd_items-1.21.8", true, {"", {}}); }
CIRCUIT_TEST("numbers are arguments of translations like on the official servers (1.21.4)") { pack_talk("talk_arguments-1.21.4", false, {"", {}}); }
CIRCUIT_TEST("numbers are arguments of translations like on the official servers (1.21.8)") { pack_talk("talk_arguments-1.21.8", true, {"", {}}); }
CIRCUIT_TEST("item predicates of commands answer like the official servers (1.21.4)") { pack_talk("talk_item_tests-1.21.4", false, {"", {}}); }
CIRCUIT_TEST("item predicates of commands answer like the official servers (1.21.8)") { pack_talk("talk_item_tests-1.21.8", true, {"", {}}); }
CIRCUIT_TEST("recipes of every kind load and craft like on the official servers (1.21.4)") { pack_talk("talk_recipes-1.21.4", false, {"talk_recipes", {"lab"}}); }
CIRCUIT_TEST("recipes of every kind load and craft like on the official servers (1.21.8)") { pack_talk("talk_recipes-1.21.8", true, {"talk_recipes", {"lab"}}); }
CIRCUIT_TEST("the amounts that recipes of a pack make are those of the official servers (1.21.4)") { pack_talk("talk_amounts-1.21.4", false, {"talk_amounts", {"lab"}}); }
CIRCUIT_TEST("the amounts that recipes of a pack make are those of the official servers (1.21.8)") { pack_talk("talk_amounts-1.21.8", true, {"talk_amounts", {"lab"}}); }
CIRCUIT_TEST("packs that appear in the folder of a world are found like on the official servers (1.21.4)") { pack_talk("talk_found-1.21.4", false, {"", {}}); }
CIRCUIT_TEST("packs that appear in the folder of a world are found like on the official servers (1.21.8)") { pack_talk("talk_found-1.21.8", true, {"", {}}); }

// Lines of a function file, by the name of the function.
PackTalk function_talk(const char* folder, const std::map<std::string, std::string>& lines) {
    PackTalk talk{folder, {"lab"}};
    for (const auto& [name, text] : lines) talk.written["lab/data/lab/function/" + name + ".mcfunction"] = text;
    return talk;
}
std::string repeated(std::string_view text, std::size_t n) {
    std::string out;
    while (n--) out += text;
    return out;
}
std::string assignment(std::size_t length) {
    std::string out = "data modify storage lab:s v set value ";
    out.append(length - out.size(), 'z');
    return out + '\n';
}
const PackTalk written_lines = function_talk("talk_lines", {
    {"very_long", "data modify storage lab:s w set value \"" + repeated("z", 40000) + "\"\nsay b\n"},
    {"longest", "data modify storage lab:s w set value \"" + repeated("z", 1000000) + "\"\nsay b\n"},
    {"many_parts", "say a" + repeated(" \\\n  b", 3000) + "\n"}});
const PackTalk joined_lines = function_talk("talk_joined", {
    {"below", assignment(1999999)}, {"at", assignment(2000000)}, {"above", assignment(2000001)}, {"far", assignment(2100000)},
    {"parts", "data modify storage lab:s v set value " + repeated(repeated("z", 1000) + "\\\n", 1999) + "z\n"},
    {"parts_above", "data modify storage lab:s v set value " + repeated(repeated("z", 1000) + "\\\n", 2000) + "z\n"}});
const PackTalk recursive = function_talk("talk_recursion", {{"long", repeated("scoreboard players add #n c 1\n", 6000)}});
CIRCUIT_TEST("functions load with their lines written in every way (1.21.4)") { pack_talk("talk_lines-1.21.4", false, written_lines); }
CIRCUIT_TEST("functions load with their lines written in every way (1.21.8)") { pack_talk("talk_lines-1.21.8", true, written_lines); }
CIRCUIT_TEST("continued lines of functions make the recorded text (1.21.4)") { pack_talk("talk_joined-1.21.4", false, joined_lines); }
CIRCUIT_TEST("continued lines of functions make the recorded text (1.21.8)") { pack_talk("talk_joined-1.21.8", true, joined_lines); }
CIRCUIT_TEST("calls of missing, broken and empty functions leave what the official servers leave (1.21.4)") { pack_talk("talk_calls-1.21.4", false, {"talk_calls", {"lab"}}); }
CIRCUIT_TEST("calls of missing, broken and empty functions leave what the official servers leave (1.21.8)") { pack_talk("talk_calls-1.21.8", true, {"talk_calls", {"lab"}}); }
CIRCUIT_TEST("every form of a command takes what it takes on the official servers from the limit of a chain (1.21.4)") { pack_talk("talk_costs-1.21.4", false, {"talk_costs", {"lab"}}); }
CIRCUIT_TEST("every form of a command takes what it takes on the official servers from the limit of a chain (1.21.8)") { pack_talk("talk_costs-1.21.8", true, {"talk_costs", {"lab"}}); }
CIRCUIT_TEST("function conditions turned round do what they do on the official servers (1.21.4)") { pack_talk("talk_unless-1.21.4", false, {"talk_unless", {"lab"}}); }
CIRCUIT_TEST("function conditions turned round do what they do on the official servers (1.21.8)") { pack_talk("talk_unless-1.21.8", true, {"talk_unless", {"lab"}}); }
CIRCUIT_TEST("functions that call themselves run to the recorded limit (1.21.4)") { pack_talk("talk_recursion-1.21.4", false, recursive); }
CIRCUIT_TEST("functions that call themselves run to the recorded limit (1.21.8)") { pack_talk("talk_recursion-1.21.8", true, recursive); }

CIRCUIT_TEST("faulty text components pass or are refused like on the official servers (1.21.4)") { pack_talk("talk_styles-1.21.4", false, {"", {}}); }
CIRCUIT_TEST("faulty text components pass or are refused like on the official servers (1.21.8)") { pack_talk("talk_styles-1.21.8", true, {"", {}}); }

CIRCUIT_TEST("item modify answers for players, creatures and chests like the official servers") {
    talk("talk_modify", "talk_modify/modify", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("item components in commands answer like the official servers") {
    talk("talk_components", "pack", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("item components in every place answer like the official servers (1.21.4)") {
    pack_talk("talk_places-1.21.4", false, {"talk_places", {}});
}
CIRCUIT_TEST("item components in every place answer like the official servers (1.21.8)") {
    pack_talk("talk_places-1.21.8", true, {"talk_places", {}});
}

CIRCUIT_TEST("attribute answers for players, creatures and things like the official servers") {
    talk("talk_attributes", "talk_quiet/quiet", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("debug answers for tracing functions like the official servers") {
    talk("talk_debug", "talk_debug/trace", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("quiet answers for commands with feedback off like the official servers") {
    talk("talk_quiet", "talk_quiet/quiet", [](Server& server, const server::ServerData&, bool modern) {
        // The day clock was already frozen when the probe queried it.
        (void)server.command(modern ? "time set 2" : "time set 1");
    });
}

CIRCUIT_TEST("worldborder answers and changes behind execute, in functions and in command blocks") {
    talk("talk_border", "talk_border/border", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("large fills, clones and biome fills end where the game rule ends them") {
    talk("talk_limits", "talk_limits/fills", [](Server& server, const server::ServerData&, bool) {
        (void)server.command("forceload add -16 -16 63 63"); // the probe keeps its area loaded
    });
}

CIRCUIT_TEST("names of teams, objectives and boss bars with parts, translations and events") {
    talk("talk_names", "syntax", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("every form of every command answers and stores like the official servers") {
    talk("talk_forms", "syntax", [](Server& server, const server::ServerData&, bool) {
        (void)server.command("forceload add -16 -16 47 47"); // the probe keeps its area loaded
    });
}

CIRCUIT_TEST("stored results of forced chunks, boss bars, attributes, sounds and particles") {
    talk("talk_results", "syntax", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("edits of entities answer and leave what the official servers leave") {
    talk("talk_edits", "syntax", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("flags of entities that are no monsters answer like the official servers") {
    talk("talk_flags", "syntax", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("scoreboard players set assigns negative scores to the walkers of the ways probe") {
    for (const bool modern : {false, true}) {
        const auto data = content(modern);
        if (!data) continue;
        Server server(modern ? "java-1.21.8" : "java-1.21.4", data);
        server.command("scoreboard objectives add wfar dummy");
        for (int x : {2, 3, 4}) {
            server.command(std::format("summon pig {} -60 2 {{NoAI:1b,NoGravity:1b,PersistenceRequired:1b}}", x));
            if (x < 4) server.command(std::format("tag @e[type=pig,x={},y=-60,z=2,distance=..0.9] add walker", x));
        }
        server.command("scoreboard players set @e[tag=walker] wfar -100000000");
        const auto state = server.engine->dump();
        int pigs{};
        for (const auto& e : state.overworld().entities) {
            if (e.kind != EntityKind::pig) continue;
            ++pigs;
            const auto score = server.score(protocol::Uuid{e.uuid.high, e.uuid.low}.text(), "wfar");
            require(e.position.x < 4 ? score == -100000000 : !score, "only walkers receive the initial distance");
        }
        require(pigs == 3, "two walkers and a bystander");
    }
}

CIRCUIT_TEST("place answers for features, structures, templates and jigsaws (1.21.4)") { pack_talk("talk_place-1.21.4", false); }
CIRCUIT_TEST("place answers for features, structures, templates and jigsaws (1.21.8)") { pack_talk("talk_place-1.21.8", true); }

} // namespace
} // namespace circuit::test::exchange
