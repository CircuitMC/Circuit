// SPDX-License-Identifier: AGPL-3.0-only
#include "advancement_trial.hpp"
#include "pack_exchange.hpp"
#include "probe.hpp"
#include <circuit/gameplay/experience.hpp>
#include <circuit/gameplay/item_ids.hpp>

namespace circuit::test::exchange {
namespace {

// Reproduce the small reward pack in tools/probe/topics/progress/told.py.
void tasks(const avatar::Probes& pack, bool modern) {
    const auto save = [&](const std::string& path, const std::string& text) {
        const auto file = pack.root / "data/t" / path;
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file) << text;
    };
    save("advancement/both.json", std::string(R"({"display":{"icon":{"id":"minecraft:stone"},"title":"Both","description":"Two criteria","frame":"challenge","background":")") +
         (modern ? "minecraft:block/stone" : "minecraft:textures/block/stone.png") +
         R"("},"criteria":{"first":{"trigger":"minecraft:impossible"},"second":{"trigger":"minecraft:impossible"}},"rewards":{"experience":30,"loot":["t:stack"],"recipes":["minecraft:stick"],"function":"t:reward"}})");
    save("advancement/quiet.json", R"({"parent":"t:both","criteria":{"first":{"trigger":"minecraft:impossible"}},"rewards":{"experience":1}})");
    save("advancement/child.json", R"({"parent":"t:quiet","display":{"icon":{"id":"minecraft:dirt"},"title":"Child","description":"Hidden","hidden":true,"announce_to_chat":false,"show_toast":false},"criteria":{"first":{"trigger":"minecraft:impossible"}}})");
    save("loot_table/stack.json", R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:diamond","functions":[{"function":"minecraft:set_count","count":3}]}]}]})");
    save("function/reward.mcfunction", "scoreboard players add @s done 1\ntellraw @s \"the function ran\"\n");
    save("function/all.mcfunction", "advancement grant @s only t:both first\nadvancement grant @s only t:both second\n");
}

// Project the packets selected by the probe to their order, announcement
// keys, selected tabs, slot addresses and sizes of batches.
using Order = std::vector<std::string>;

Order expected(const auth::Json& packets) {
    Order result;
    for (const auto& row : packets.items()) {
        const auto& fields = row.items();
        auto& key = result.emplace_back(fields.front().as_string());
        if (fields.size() == 1) continue;
        const auto& data = fields[1];
        if (key == "chat") key += " " + (data.string("translate") ? *data.string("translate") : data.as_string());
        else if (key == "select_advancement_tab" && data.string("id")) key += " " + *data.string("id");
        else if (key == "set_slot") key += std::format(" {} {}", data.as_number(), fields.at(2).as_number());
        else if (key == "recipes leave") key += std::format(" {}", data.as_number());
        else if (key == "experience") key += std::format(" {} {}", data.find("level")->as_number(), data.find("totalExperience")->as_number());
        else if (key == "recipes join" || key == "advancements") {
            const auto& list = data.find(key == "recipes join" ? "recipes" : "joins")->items();
            const auto count = !list.empty() && list.front().kind() == auth::Json::Kind::number ?
                static_cast<int>(list.front().as_number()) : static_cast<int>(list.size());
            key += std::format(" {}", count);
        }
    }
    return result;
}

struct Observer {
    Server& server;
    net::ConnId id;
    std::size_t read{};

    Order receive() {
        Order result;
        const auto& frames = server.network.delivered(id).frames;
        while (read < frames.size()) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(server.network.threshold());
            decoder.feed(frames.at(read++)).value();
            const auto packet = decoder.next().value().value();
            protocol::Reader in(packet);
            const auto type = in.varint().value();
            const auto is = [&](std::string_view name) {
                return type == server.wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name);
            };
            if (is("system_chat")) {
                const auto line = protocol::nbt::read_network(in).value();
                if (line.type() == TagType::string) result.push_back("chat " + line.text());
                else if (const auto* key = line.find("translate"); key && key->text().starts_with("chat.type.advancement."))
                    result.push_back("chat " + key->text());
            } else if (is("update_advancements")) {
                (void)in.boolean().value();
                result.push_back(std::format("advancements {}", in.varint().value()));
            } else if (is("recipe_book_add")) result.push_back(std::format("recipes join {}", in.varint().value()));
            else if (is("recipe_book_remove")) result.push_back(std::format("recipes leave {}", in.varint().value()));
            else if (is("recipe_book_settings")) result.push_back("recipe_book_settings");
            else if (is("set_player_inventory")) result.push_back("set_player_inventory");
            else if (is("take_item_entity")) result.push_back("collect");
            else if (is("respawn")) result.push_back("respawn");
            else if (is("sound") || is("sound_entity")) result.push_back("sound");
            else if (is("add_entity")) result.push_back("appears");
            else if (is("select_advancements_tab")) {
                auto& key = result.emplace_back("select_advancement_tab");
                if (in.boolean().value()) key += " " + std::string(in.string().value());
            } else if (is("set_experience")) {
                (void)in.f32().value();
                const auto level = in.varint().value();
                result.push_back(std::format("experience {} {}", level, in.varint().value()));
            } else if (is("container_set_slot")) {
                const auto window = in.varint().value();
                (void)in.varint().value();
                result.push_back(std::format("set_slot {} {}", window, in.i16().value()));
            }
        }
        return result;
    }
    std::string check(const auth::Json& recording) {
        const auto wanted = expected(recording), actual = receive();
        const auto [a,b] = std::ranges::mismatch(wanted, actual);
        if (a == wanted.end() && b == actual.end()) return {};
        return std::format("packet {} expected {}, got {}", a - wanted.begin() + 1, a == wanted.end() ? "end" : *a,
                           b == actual.end() ? "end" : *b);
    }
};

// The five queries at the end of each reward scene ask for the player's
// points, levels and score, the diamonds carried, and the items on the ground.
bool holds(Server& s, const auth::Json& wanted) {
    const auto count = [&](const char* key) -> std::optional<int> {
        const auto* text = wanted.string(key);
        require(text != nullptr, key);
        const auto start = text->find_first_of("0123456789");
        if (start == text->npos) return {};
        return std::stoi(text->substr(start));
    };
    const auto inventory = s.engine->player({0x8e28915920343a16ULL, 0x96b99fa637848b3bULL});
    if (!inventory || inventory->xp_level != count("levels") || experience::points_at_level(*inventory) != count("points") ||
        s.score("alice", "done") != count("score")) return false;
    int diamonds{}, lying{};
    for (int i = 9; i < offhand_slot; ++i)
        if (inventory->slots[i].item == items::diamond) diamonds += inventory->slots[i].count;
    (void)s.engine->visit_loaded_entities(DimensionId::overworld, [&](const Entity& e) { lying += e.kind == EntityKind::item; });
    return diamonds == count("diamonds").value_or(0) && lying == count("lying").value_or(0);
}

void recorded_messages(const std::string& version) {
    const std::map<std::string, std::vector<std::string>> actions{
        {"a crafting table", {"give alice crafting_table"}},
        {"an iron ingot", {"give alice iron_ingot"}},
        {"an iron helmet put on", {"item replace entity alice armor.head with iron_helmet"}},
        {"one food of many", {"advancement grant alice only husbandry/balanced_diet apple"}},
        {"one visited biome", {"advancement grant alice only adventure/adventuring_time minecraft:desert"}},
        {"a goal", {"advancement grant alice only nether/brew_potion"}},
        {"a challenge", {"advancement grant alice only adventure/sniper_duel"}},
        {"a recipe by command", {"recipe give alice minecraft:cake"}},
        {"that recipe again", {"recipe give alice minecraft:cake"}},
        {"a recipe taken", {"recipe take alice minecraft:cake"}},
        {"an award taken", {"advancement revoke alice only story/root"}},
        {"everything taken", {"advancement revoke alice everything"}},
        {"the hand empties and fills again", {"clear alice", "give alice crafting_table"}},
        {"everything taken again", {"advancement revoke alice everything", "recipe take alice *", "clear alice"}},
        {"the first criterion", {"advancement grant alice only t:both first"}},
        {"the first criterion again", {"advancement grant alice only t:both first"}},
        {"the second criterion", {"advancement grant alice only t:both second"}},
        {"taken back", {"advancement revoke alice only t:both"}},
        {"both in one tick", {"execute as alice run function t:all"}},
        {"one criterion taken back", {"advancement revoke alice only t:both second"}},
        {"met again with full hands", {"advancement grant alice only t:both second"}},
        {"an award without a look", {"advancement grant alice only t:quiet"}},
        {"a hidden child", {"advancement grant alice only t:child"}},
        {"death", {"clear alice", "effect clear alice", "kill alice"}},
        {"the pack leaves", {R"(datapack disable "file/tasks")"}},
        {"the pack returns", {R"(datapack enable "file/tasks")"}},
        {"met after the pack returned", {"advancement revoke alice only t:both", "advancement grant alice only t:both"}}};
    const std::map<std::string, std::string> tabs{{"open a tab", "minecraft:story/root"}, {"open that tab again", "minecraft:story/root"},
        {"open another tab", "t:both"}, {"open what is not a root", "minecraft:story/mine_stone"},
        {"open an unknown tab", "minecraft:nope"}, {"close the screen", ""}};
    const bool modern = version.ends_with('8');
    const auto* jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
    if (!jar) return;
    const auto& bundle = **BundleRegistry::select_for_replay("java-" + version, portal_rules);
    const avatar::Probes pack({});
    tasks(pack, modern);
    PackExchange files;
    fs::copy(pack.root, files.root / "tasks", fs::copy_options::recursive);
    files.options = {jar, {files.root / "tasks"}};
    files.active = std::make_shared<server::ServerData>(server::load_server_data(bundle, files.options).value());
    Server s(("java-" + version).c_str(), files.active, {}, false, [&](view::Sessions::Config& config) {
        files.configure(config);
    });
    files.host = &s;
    s.edit_pack = [&](std::string_view line) { files.edit(line); };
    Observer alice{s,s.id}, bob{s,{}};
    replay_probe("progress/told", version, [&](std::string name, const auth::Json& value) -> std::string {
        if (name == "the first join") return alice.check(value);
        if (name == "another player joins") {
            bob.id = s.other("bob");
            const auto diff = bob.check(value);
            s.command("scoreboard objectives add done dummy");
            s.command("tp alice 0.5 -60 0.5");
            s.command("tp bob 4.5 -60 0.5");
            s.command("effect give @a resistance infinite 4 true");
            return diff;
        }
        if (name == "a crafting table, unannounced") s.command("gamerule announceAdvancements false");
        if (name == "open a tab") s.command("gamerule announceAdvancements true");
        if (name.ends_with(", unannounced")) name.resize(name.find(','));
        alice.receive();
        bob.receive();
        if (const auto tab = tabs.find(name); tab != tabs.end()) {
            auto request = s.play("seen_advancements");
            request.varint(tab->second.empty() ? 1 : 0);
            if (!tab->second.empty()) request.string(tab->second);
            s.network.receive(s.id, request.take());
            s.tick(2);
            return alice.check(value);
        }
        if (name == "a second join") {
            s.network.leave(s.id);
            s.tick(3);
            s.clients.erase("alice");
            s.id = s.join("alice", {0x8e28915920343a16ULL, 0x96b99fa637848b3bULL});
            alice.id = s.id;
            alice.read = 0;
            s.tick(3);
        } else {
            const auto send = [&](const std::string& command) {
                s.network.receive(s.id, s.play("chat_command").string(command).take());
            };
            if (name == "met again with full hands")
                for (int slot = 0; slot < 36; ++slot)
                    send(std::format("item replace entity alice container.{} with dirt 64", slot));
            for (const auto& command : actions.at(name)) send(command);
            s.tick(name == "death" ? 8 : name.starts_with("the pack ") ? 5 : 2);
            if (name.starts_with("the pack ")) {
                const bool loaded = files.active->recipe_book->advancement_ids.contains("t:both");
                require(loaded == (name == "the pack returns"), "reward pack selection");
            }
        }
        auto a = alice.check(*value.find("alice"));
        auto b = bob.check(*value.find("bob"));
        if (const auto* queries = value.find("holds"); queries && !holds(s, *queries))
            return "reward state";
        return !a.empty() ? "alice " + a : b.empty() ? "" : "bob " + b;
    });
}

CIRCUIT_TEST("told probe compares advancement, recipe and reward messages (1.21.4)") { recorded_messages("1.21.4"); }
CIRCUIT_TEST("told probe compares advancement, recipe and reward messages (1.21.8)") { recorded_messages("1.21.8"); }

} // namespace
} // namespace circuit::test::exchange
