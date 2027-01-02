// SPDX-License-Identifier: AGPL-3.0-only
#include "command_exchange.hpp"
#include "../../src/server/pack_reload.hpp"
#include "../../src/server/text_component.hpp"
#include "../../src/server/world_generator.hpp"
#include "../../src/view/command_node.hpp"
#include <circuit/gameplay/physics.hpp>
#include <filesystem>

namespace {
using namespace circuit;
using test::require;
namespace fs = std::filesystem;

struct Catalogue {
    fs::path root;
    data::PackOptions options;
    Catalogue() {
        auto path = (fs::temp_directory_path() / "circuit-catalogue-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "temporary packs");
        root = path;
        for (const auto name : {"base", "tpack"}) {
            const auto file = root / name;
            options.packs.push_back(file);
            fs::create_directories(file);
            std::ofstream(file / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"x"}})";
        }
    }
    ~Catalogue() {
        std::error_code error;
        fs::remove_all(root, error);
    }
};

// Recorded on 1.21.8 by tools/probe commands/create_names.
CIRCUIT_TEST("new data packs take the names and descriptions of the official server") {
    for (const auto name : {"a_b", "a-b", "a.b", "1", ".a", "-", "_", "un_quoted"}) require(server::new_pack_fault(name).empty(), name);
    for (const auto name : {"A", "a:b", "a/b", "é", "a+b", "", "with space"})
        require(server::new_pack_fault(name) == "commands.datapack.create.invalid_name", name);
    for (const auto name : {".", "..", "a.", "con"})
        require(server::new_pack_fault(name) == "commands.datapack.create.invalid_full_name", name);
    const auto& tables = *protocol::ContentTables::for_protocol(772);
    const auto meta = [&](std::string_view json) {
        const auto text = server::text::read(auth::Json::parse(json).value(), tables);
        require(text.has_value(), json);
        const auto out = server::new_pack_meta(*text, 81);
        const std::string_view head = "{\n  \"pack\": {\n    \"description\": ", tail = ",\n    \"pack_format\": 81\n  }\n}";
        require(out.starts_with(head) && out.ends_with(tail), out);
        return out.substr(head.size(), out.size() - head.size() - tail.size());
    };
    const auto same = [&](std::string_view json, std::string_view want) { require(meta(json) == want, std::string(json) + " gives " + meta(json)); };
    same(R"("x")", R"("x")");
    same(R"({"text":"x","odd":1})", R"("x")");
    same(R"("\u00e9<&\"\\\n")", R"("é<&\"\\\n")");
    same(R"({"text":"x","color":"red","bold":true})", "{\n      \"text\": \"x\",\n      \"bold\": true,\n      \"color\": \"red\"\n    }");
    same(R"(["a",{"text":"b"}])", "{\n      \"text\": \"a\",\n      \"extra\": [\n        \"b\"\n      ]\n    }");
    same(R"({"translate":"item.minecraft.stick","with":["a"]})",
         "{\n      \"translate\": \"item.minecraft.stick\",\n      \"with\": [\n        \"a\"\n      ]\n    }");
    same(R"({"text":"x","click_event":{"action":"open_url","url":"https://example.invalid/"}})",
         "{\n      \"text\": \"x\",\n      \"click_event\": {\n        \"url\": \"https://example.invalid/\",\n        \"action\": \"open_url\"\n      }\n    }");
    same(R"({"text":"x","hover_event":{"action":"show_text","value":"y"}})",
         "{\n      \"text\": \"x\",\n      \"hover_event\": {\n        \"value\": \"y\",\n        \"action\": \"show_text\"\n      }\n    }");
}

CIRCUIT_TEST("minecart speed completion follows the permission tree and keeps the value numeric") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        for (bool enabled : {false, true}) {
            const auto full = view::recorded_tree(bundle, {.minecart_improvements = enabled});
            for (std::uint8_t level = 0; level <= 4; ++level) {
                const auto own = view::recorded_tree(bundle, {.minecart_improvements = enabled, .permission = level});
                const view::SuggestionSource source{.bundle = bundle, .permitted = own};
                const auto names = view::suggest(full, "gamerule minecart", source);
                const bool visible = enabled && level >= 2;
                require(std::ranges::contains(names.matches, "minecartMaxSpeed", &view::Suggestion::text) == visible,
                        "only operators in the selected profile can complete the rule");
                const auto rule = std::ranges::find(own, "minecartMaxSpeed", &view::menu_detail::Node::name);
                require((rule != own.end()) == visible, "same visibility in the client tree");
                if (!visible) continue;
                const auto& value = own.at(rule->children.at(0));
                require(value.parser == view::menu_detail::Parser::integer && value.range.min == 1 && value.range.max == 1000,
                        "the client can supply a speed in range");
                for (const auto text : {"gamerule minecartMaxSpeed ", "gamerule minecartMaxSpeed v", "gamerule minecartMaxSpeed 5"})
                    require(view::suggest(full, text, source).matches.empty(), "never suggest a literal value for an integer");
            }
        }
    }
}

CIRCUIT_TEST("ordinary worlds report the recorded minecart pack errors without starting a reload") {
    using namespace test::exchange;
    for (bool modern : {false, true}) {
        const auto data = content(modern);
        if (!data) continue;
        bool requested{};
        Server host(modern ? "java-1.21.8" : "java-1.21.4", data, {}, false, [&](view::Sessions::Config& config) {
            config.reload = [&](const server::PackList&) -> std::future<view::Sessions::ApplyPacks> {
                requested = true;
                throw std::logic_error("unexpected reload");
            };
        });
        std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/commands/talk_packs-" +
                           (modern ? "1.21.8.txt" : "1.21.4.txt"));
        // Compare the caller's chat directly, without the recorder's score stores.
        for (const auto command : {"datapack enable minecart_improvements", "datapack disable minecart_improvements"}) {
            std::string line;
            while (std::getline(file, line) && line != std::string("> ") + command) {}
            require(std::getline(file, line) && line == "= 0 0" && std::getline(file, line) && line.starts_with("< "),
                    "missing recorded pack failure");
            require(host.command(command) == std::vector{line.substr(2)} && !requested, command);
        }
    }
}

CIRCUIT_TEST("execute if predicate uses the winning pack and the release's missing resource diagnostic") {
    using test::exchange::Server;
    const fs::path root = CIRCUIT_SOURCE_DIR "/tests/fixtures/commands/talk_packs";
    constexpr auto command = "execute store result score r zR store success score s zS run execute if predicate t:value";
    const Catalogue files;
    const auto dir = files.root / "base/data/t/predicate";
    fs::create_directories(dir);
    std::ofstream(dir / "half.json") << R"({"condition":"minecraft:random_chance","chance":0.5})";
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        const auto check = [&](data::PackOptions options, std::optional<int> value) {
            auto data = std::make_shared<const server::ServerData>(server::load_server_data(bundle, options).value());
            Server host(version, data);
            (void)host.command("scoreboard objectives add zR dummy");
            (void)host.command("scoreboard objectives add zS dummy");
            const auto lines = host.command(command);
            require(host.score("s", "zS") == value && host.score("r", "zR") == value, "success and result");
            if (value) {
                require(lines.size() == 1 && lines.front().contains(*value ? "commands.execute.conditional.pass" :
                        "commands.execute.conditional.fail"), "terminal predicate");
            } else {
                const auto reason = bundle.protocol == 772 ? "argument.resource_or_id.no_such_element" :
                                                            "argument.resource_or_id.failed_to_parse";
                require(lines.size() == 2 && lines[0].contains(reason) && lines[0].contains("minecraft:predicate") &&
                        lines[0].contains("t:value") && lines[1].contains("te t:value"), "diagnostic at the end of the id");
                (void)host.command("execute store result score r zR run execute unless predicate t:half");
                require(host.score("r", "zR").has_value(), "a chance gives one of both results");
            }
        };
        check({{}, {root / "one", root / "two"}}, 0);
        check({{}, {root / "one"}}, 1);
        check(files.options, {});
    }
}

CIRCUIT_TEST("a missing function reports its name and stores zero for result and success") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        test::exchange::Server host(version);
        (void)host.command("scoreboard objectives add zR dummy");
        (void)host.command("scoreboard objectives add zS dummy");
        (void)host.command("scoreboard players set r zR -99");
        (void)host.command("scoreboard players set s zS -99");
        const auto lines = host.command("execute store result score r zR store success score s zS run function t:value");
        require(host.score("r", "zR") == 0 && host.score("s", "zS") == 0, "failed call reached both stores");
        require(lines.size() == 1 && lines[0].contains("arguments.function.unknown") && lines[0].contains("t:value"),
                "one failure without a scheduling message or syntax context");
    }
}

CIRCUIT_TEST("pack commands change only configured names and prepare client updates between ticks") {
    using namespace test::exchange;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Catalogue files;
        const auto features = files.root / "base/data/t/worldgen/configured_feature";
        fs::create_directories(features);
        const auto tags = files.root / "base/data/minecraft/tags/block";
        fs::create_directories(tags);
        std::ofstream(tags / "logs.json") << R"({"values":["minecraft:oak_log"]})";
        std::ofstream(features / "block.json") << R"({"type":"minecraft:simple_block","config":{
            "to_place":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:gold_block"}}}})";
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        for (std::uint8_t level = 0; level <= 4; ++level) {
            const auto nodes = view::recorded_tree(bundle, {.packs = true, .permission = level});
            for (const auto root : {"datapack", "reload"})
                require(std::ranges::any_of(nodes.front().children, [&](auto i) { return nodes[i].name == root; }) == (level >= 2), root);
        }
        auto data = std::make_shared<const server::ServerData>(server::load_server_data(bundle, files.options).value());
        int prepared{};
        std::promise<view::Sessions::ApplyPacks> pending;
        bool hold = true;
        Server* running{};
        Server host(version, data, {}, false, [&](view::Sessions::Config& config) {
            config.find_packs = [&files] {
                std::vector<std::pair<std::string, std::string>> found;
                for (auto& name : server::pack_names(files.options)) found.emplace_back(std::move(name), "x");
                return found;
            };
            const auto apply = [&](const server::PackList& names, const view::Sessions::PreparePacks& prepare) -> storage::Status {
                const auto selection = server::select_packs(files.options, names);
                require(selection.has_value(), "valid pack name");
                auto next = server::reload_data(bundle, *selection, *data);
                if (!next) return std::unexpected(next.error());
                auto options = running->options;
                options.data = (*next)->game;
                options.generator = server::world_generator(bundle, *(*next)->packs, {}, 1);
                options.block_interpreter = server::command_interpreter(**next);
                options.load_entity = server::entity_loader(**next);
                auto state = running->engine->dump();
                if (auto ok = server::rebind_packs(state, *data, **next); !ok) return ok;
                auto engine = runtime::server_engine_factory()(bundle, 1, options, &state);
                if (auto ok = prepare(*next); !ok) return ok;
                ++prepared;
                running->engine = std::move(engine);
                running->options = std::move(options);
                data = std::move(*next);
                return {};
            };
            config.reload = [&, apply](const server::PackList& names) {
                if (hold) return pending.get_future();
                std::promise<view::Sessions::ApplyPacks> ready;
                ready.set_value([apply, names](auto, const auto& prepare) { return apply(names, prepare); });
                return ready.get_future();
            };
        });
        running = &host;
        const auto offered = host.suggestions("datapack ");
        require(std::ranges::contains(offered.matches, "create", &view::Suggestion::text) == (bundle.protocol == 772),
                "datapack create completion follows the recorded release");
        (void)host.command("reload");
        host.sessions.apply_pack_request(host.out);
        require(!prepared, "do not wait for the file reader");
        require(!host.command("reload").empty(), "one pack request at a time");
        pending.set_value([](auto, const auto&) -> storage::Status { throw std::logic_error("saving is off"); });
        host.sessions.apply_pack_request(host.out, false);
        hold = false;
        const auto change = [&](std::string_view line, bool success) {
            const auto before = prepared;
            (void)host.command(line);
            require(before == prepared, "no change during a command");
            host.sessions.apply_pack_request(host.out);
            host.out.flush();
            auto& client = host.clients.at("alice");
            const auto& frames = host.network.delivered(client.id).frames;
            std::set<int> seen;
            const auto settings = host.wire.recipe_book_settings({});
            const auto replace = host.wire.ids().id(protocol::State::play, protocol::Bound::clientbound, "recipe_book_add");
            int settings_count{};
            for (auto i = client.read; i < frames.size(); ++i) {
                protocol::FrameDecoder decoder;
                decoder.set_compression(host.network.threshold());
                decoder.feed(frames[i]).value();
                const auto body = decoder.next().value().value();
                const auto packet = protocol::Reader(body).varint().value();
                if (body == settings) ++settings_count;
                if (packet == replace) require(settings_count == 1, "book settings precede the replacement list");
                seen.insert(packet);
            }
            require(settings_count == success, std::format("send settings once on a successful pack change, not {} times", settings_count));
            host.receive(client);
            require(prepared == before + success, line);
            for (auto packet : {"update_tags", "update_recipes", "recipe_book_add", "update_advancements", "commands"})
                require(seen.contains(host.wire.ids().id(protocol::State::play, protocol::Bound::clientbound, packet)) == success, packet);
        };
        const auto offers = [&](std::string_view command) {
            const auto offered = host.suggestions(command);
            return std::ranges::contains(offered.matches, "\"file/tpack\"", &view::Suggestion::text);
        };
        require(offers("datapack disable ") && !offers("datapack enable "), "active pack completions");
        change("datapack disable \"file/tpack\"", true);
        (void)host.messages();
        const auto placed = host.command("place feature t:block 2 60 2");
        const auto block = host.engine->block(contracts::DimensionId::overworld, {2, 60, 2}).value();
        const auto state = gameplay::physics::registry_state_of(block);
        require(state && gameplay::registry::block_of(*state) == gameplay::registry::find_block(bundle.schema.content_release, "minecraft:gold_block"),
                placed.empty() ? "direct placement with the selected generator" : placed.front());
        require(!offers("datapack disable ") && offers("datapack enable "), "inactive pack completions");
        const auto listed = host.command("datapack list available");
        require(listed.size() == 1 && listed.front().contains("file/tpack"), "available names");
        change("datapack enable \"file/tpack\" before \"file/base\"", true);
        require(data->packs->packs().front().name == "tpack", "changed precedence");
        const auto dir = files.root / "base/data/t/enchantment"; // broken recipes and advancements are only left out
        fs::create_directories(dir);
        std::ofstream(dir / "bad.json") << "{";
        const auto before = data;
        change("reload", false);
        require(before == data && !host.messages().empty(), "failed reload keeps the old data and reports failure");
        fs::remove(dir / "bad.json");
        change("reload", true);
    }
}
} // namespace
