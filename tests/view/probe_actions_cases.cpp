// SPDX-License-Identifier: AGPL-3.0-only
#include "advancement_trial.hpp"
#include "probe.hpp"
#include "../../src/server/block_interpreter.hpp"
#include "../../src/server/editor_data.hpp"
#include "../../src/server/entity_data.hpp"
#include <cmath>
#include <cstdio>

namespace circuit::test::avatar {
namespace {
using Json = auth::Json;

// These scenes also use summon with entity data and setblock with contents.
std::unique_ptr<Host> action_host(const std::string& release, const std::shared_ptr<const server::ServerData>& data) {
    auto host = full_host(release.c_str(), data);
    const auto state = host->engine->dump();
    runtime::EngineOptions options;
    options.overworld_floor_y = -1;
    options.data = data->game;
    options.load_entity = server::entity_loader(*data);
    options.block_interpreter = server::command_interpreter(*data);
    if (data->packs) options.templates = server::template_host(host->bundle, &*data->packs, data->components, data->game);
    host->engine = runtime::server_engine_factory()(host->bundle, 7, options, &state);
    return host;
}

std::string held(const Host& h) {
    const auto stack = h.engine->player(player)->slots[hotbar_first];
    if (stack.empty()) return "nothing";
    return std::format("{} {}", std::string_view(items::info(stack.item)->name).substr(10), stack.count);
}

// The readable part of what the player was told last, to explain a refusal.
std::string told(Host& h) {
    std::string text;
    for (const auto& packet : h.selected({h.packet("system_chat")})) {
        text += " [";
        for (const auto byte : packet)
            if (const auto c = static_cast<char>(byte); c >= ' ' && c < 127) text += c;
        text += "]";
    }
    return text;
}

struct Click {
    std::string kind, item, fields;
    int count{4};
    bool sneak{}, other{};

    explicit Click(std::string name, bool modern) {
        static const std::map<std::string, std::string> foods{
            {"cow","wheat"}, {"pig","carrot"}, {"chicken","wheat_seeds"}, {"sheep","wheat"}, {"rabbit","carrot"},
            {"frog","slime_ball"}, {"turtle","seagrass"}, {"axolotl","tropical_fish_bucket"}, {"bee","poppy"},
            {"fox","sweet_berries"}, {"goat","wheat"}, {"hoglin","crimson_fungus"}, {"panda","bamboo"},
            {"strider","warped_fungus"}, {"camel","cactus"}, {"sniffer","torchflower_seeds"}, {"armadillo","spider_eye"},
            {"mooshroom","wheat"}, {"ocelot","cod"}, {"horse","golden_carrot"}, {"llama","hay_block"}, {"tadpole","slime_ball"}};
        if (const auto data = name.find(" {"); data != name.npos) {
            fields = "," + name.substr(data + 2, name.size() - data - 3);
            name.resize(data);
        }
        kind = name.substr(name.rfind(' ') + 1);
        if (name.starts_with("feed ")) {
            item = foods.at(kind);
            if (name.starts_with("feed young ")) fields = kind == "tadpole" ? ",Age:0" : ",Age:-24000";
        } else if (name.starts_with("sneak at ")) {
            item = "air";
            sneak = true;
        } else if (name == "boarding a cart twice") {
            kind = "minecart";
            item = "air";
        } else {
            item = name.substr(0, name.find(" on "));
            if (item == "empty hand") item = "air";
            if (item == "plain name tag") item = "name_tag";
            if (item == "name tag") item = modern ? "name_tag[custom_name=Name]" : R"(name_tag[custom_name='"Name"'])";
            if (item == "one lead") item = "lead", count = 1;
            if (item == "wheat in the other hand") item = "wheat", other = true;
        }
        if (name.contains(" tame ")) fields = ",Tame:1b";
        if (name.contains(" own ") || name.contains("wolf armor with damage")) {
            fields = ",Owner:[I;0,1,0,5],Tame:1b";
            if (name.contains(" hurt ")) fields += ",Health:2f";
            if (name.contains("wolf armor with damage")) {
                const auto damage = kind;
                kind = "wolf";
                if (item == "scute") item = "armadillo_scute";
                fields += modern ? ",equipment:{body:" : ",body_armor_item:";
                fields += R"({id:"minecraft:wolf_armor",count:1,components:{"minecraft:damage":)" + damage + "}}";
                if (modern) fields += "}";
            }
        }
        for (auto single : {"saddle", "iron_horse_armor", "wolf_armor", "shears", "flint_and_steel", "brush", "iron_helmet", "white_harness"})
            if (item == single) count = 1;
        if (item.ends_with("_bucket")) count = 1;
    }
};

std::set<std::string> awards(const Host& h) {
    const auto inventory = h.engine->player(player);
    std::set<std::string> result;
    for (const auto& [id, criteria] : inventory->knowledge.data().advancements) {
        if (!id.starts_with("minecraft:") || id.starts_with("minecraft:recipes/") || id.starts_with("minecraft:story/")) continue;
        for (const auto& [criterion, time] : criteria)
            result.insert(id.substr(10) + "/" + (criterion.starts_with("minecraft:") ? criterion.substr(10) : criterion));
    }
    return result;
}

void interaction(const std::string& version) {
    std::map<std::string, std::pair<std::string, std::string>> events{
        {"interacted", {"player_interacted_with_entity", "{}"}},
        {"interacted_with", {"player_interacted_with_entity", R"({"item":{"count":{"min":1}}})"}},
        {"interacted_with_all", {"player_interacted_with_entity", R"({"item":{"count":4}})"}},
        {"interacted_with_fewer", {"player_interacted_with_entity", R"({"item":{"count":{"min":1,"max":3}}})"}},
        {"tamed", {"tame_animal","{}"}}, {"rode", {"started_riding","{}"}}, {"traded", {"villager_trade","{}"}},
        {"filled", {"filled_bucket","{}"}}, {"summoned", {"summoned_entity","{}"}},
        {"cured", {"cured_zombie_villager","{}"}}, {"consumed", {"consume_item","{}"}}};
    if (version == "1.21.8") events["sheared"] = {"player_sheared_equipment","{}"};
    const Probes pack(events);
    const auto release = "java-" + version;
    const auto* jar = official_jar(version == "1.21.8" ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
    if (!jar) return;
    const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
    auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {pack.root}}).value());
    replay_probe("progress/interaction_items", version, [&](const std::string& name, const Json& value) -> std::string {
        const Click setup(name, bundle.protocol == 772);
        Trial t{action_host(release, data)};
        auto& h = *t.h;
        h.join();
        t.ticks(3);
        t.run("difficulty normal");
        t.run("gamerule doMobSpawning false");
        t.run("time set midnight");
        t.run("effect give @s resistance infinite 4 true");
        t.run("effect give @s saturation infinite 0 true");
        const auto spawn = h.packet("add_entity");
        h.selected({spawn});
        t.run("summon " + setup.kind + " 0.5 0 2.2 {NoAI:1b,NoGravity:1b,Silent:1b" + setup.fields + "}");
        const auto seen = h.selected({spawn});
        if (seen.empty()) return "summon unavailable" + told(h);
        const auto id = protocol::open_packet(seen.front())->fields.varint().value();
        if (setup.item != "air") {
            t.run(std::format("item replace entity @s weapon.{} with {} {}", setup.other ? "offhand" : "mainhand", setup.item, setup.count));
            const auto stack = h.engine->player(player)->slots[setup.other ? offhand_slot : hotbar_first];
            if (stack.empty() || stack.count != setup.count) return "item unavailable";
        }
        t.ticks(2);
        if (setup.sneak) t.sneak(true);
        std::string differences;
        for (const auto& click : value.items()) {
            const auto before = awards(h);
            h.input(h.play("interact").varint(id).varint(2).f32(0).f32(.5f).f32(0).varint(setup.other).boolean(false).take());
            h.input(h.play("interact").varint(id).varint(0).varint(setup.other).boolean(false).take());
            t.ticks(2);
            std::set<std::string> expected, found, won, recorded;
            for (const auto& event : click.find("events")->items()) expected.insert(event.as_string());
            for (const auto& [event, _] : events) if (t.has(event)) found.insert(event);
            if (const auto* list = click.find("awards"))
                for (const auto& criterion : list->find("alice")->items()) recorded.insert(criterion.as_string());
            for (const auto& criterion : awards(h)) if (!before.contains(criterion)) won.insert(criterion);
            const auto check = [&](const auto& seen, const auto& wanted) {
                for (const auto& key : wanted) if (!seen.contains(key)) differences += " missing " + key;
                for (const auto& key : seen) if (!wanted.contains(key)) differences += " extra " + key;
            };
            check(found, expected);
            check(won, recorded);
            if (held(h) != *click.string("held")) differences += " held " + held(h);
            // The probe resets each tracker before the next interaction.
            for (const auto& event : found) t.run("advancement revoke @s only probe:" + event);
        }
        return differences;
    });
}

CIRCUIT_TEST("creature clicks tell the interaction_items probe which stack was used (1.21.4)") { interaction("1.21.4"); }
CIRCUIT_TEST("creature clicks tell the interaction_items probe which stack was used (1.21.8)") { interaction("1.21.8"); }

// Follow the actions in tools/probe/topics/progress/statistics.py. Each
// comparison includes extra statistics as well as the ones that are missing.
struct Action {
    Trial t;
    Host& h;
    Statistics before;
    PlayerKey subject{player};
    std::optional<std::int32_t> bob_number;

    explicit Action(const std::string& release, const std::shared_ptr<const server::ServerData>& data)
        : t{action_host(release, data)}, h(*t.h) {
        h.join();
        t.ticks(3);
        t.run("gamerule doMobSpawning false");
        t.run("difficulty normal");
        t.run("effect give @s resistance infinite 4 true");
        t.run("effect give @s saturation infinite 0 true");
    }

    void hold(const std::string& item) { t.run("item replace entity @s weapon.mainhand with " + item); }
    void block(const std::string& state) { t.run("setblock 0 0 2 " + state); }
    void start() {
        t.ticks(2);
        before = h.engine->player(subject)->statistics;
    }
    void dig(int status) {
        h.input(h.play("player_action").varint(status).position({0,0,2}).u8(1).varint(++t.clicks).take());
        h.tick();
    }
    void use(float pitch = 0) {
        h.input(h.play("use_item").varint(0).varint(++t.clicks).f32(0).f32(pitch).take());
        h.tick();
    }
    void click(int slot, int button = 0, int mode = 0) {
        h.input(h.play("container_click").varint(1).varint(0).i16(slot).i8(button).varint(mode).varint(0).u8(0).take());
        h.tick();
    }
    bool meet(const std::string& kind, std::string item, std::string fields, bool attack) {
        if (item == "shears nearly broken") item = "shears[damage=237]";
        if (item == "name_tag") item = h.bundle.protocol == 772 ? "name_tag[custom_name=x]" : R"(name_tag[custom_name='"x"'])";
        hold(item);
        start();
        const auto spawn = h.packet("add_entity");
        h.selected({spawn});
        t.run("summon " + kind + " 0.5 0 2 {NoAI:1b,Silent:1b" + fields + "}");
        h.tick();
        const auto seen = h.selected({spawn});
        if (seen.empty()) return false;
        const auto id = protocol::open_packet(seen.front())->fields.varint().value();
        if (attack) {
            for (int i = 0; i < (kind == "armor_stand" ? 2 : 1); ++i) {
                h.input(h.play("interact").varint(id).varint(1).boolean(false).take());
                t.ticks(kind == "armor_stand" ? 1 : 15);
            }
        } else {
            h.input(h.play("interact").varint(id).varint(2).f32(0).f32(.5f).f32(0).varint(0).boolean(false).take());
            h.input(h.play("interact").varint(id).varint(0).varint(0).boolean(false).take());
            t.ticks(2);
        }
        return true;
    }

    bool act(const std::string& name) {
        if (name.starts_with("dig ")) {
            const bool creative = name.ends_with(" in creative");
            if (creative) t.run("gamemode creative");
            else hold(name.substr(name.find(" with ") + 6));
            // Nobody digs well before the client says that it stands.
            t.move(.5, 0, .5, true);
            start();
            block(name.substr(4, name.find(' ', 4) - 4));
            dig(0);
            if (!creative) { t.ticks(239); dig(2); }
            h.tick();
        } else if (name.starts_with("drop ")) {
            if (name != "drop nothing") hold("stone 5");
            start();
            dig(name == "drop a stack" ? 3 : 4);
            t.ticks(59);
        } else if (name.starts_with("pick up ")) {
            if (name == "pick up part of ten")
                for (int i = 0; i < 36; ++i)
                    t.run(std::format("item replace entity @s container.{} with {}", i, i == 9 ? "stone 60" : "dirt 64"));
            start();
            t.run(R"(summon item 0.5 0 0.5 {Item:{id:"minecraft:stone",count:10}})");
            t.ticks(19);
        } else if (name == "give and take by command") {
            start();
            t.run("give @s stone 3");
            t.run("clear @s stone");
        } else if (name.starts_with("the last ") || (name.starts_with("use ") && name.ends_with(" ticks"))) {
            auto duration = name.find(" for ");
            auto item = name.substr(4, duration - 4);
            int ticks = 5;
            if (name == "the last bread") item = "bread", ticks = 40;
            else if (name.starts_with("the last map")) item = "map", t.run("gamemode creative");
            else ticks = std::stoi(name.substr(duration + 5));
            if (item == "written_book") item += R"([written_book_content={title:"t",author:"a",pages:[]}])";
            hold(item);
            if (item == "bow" || item == "crossbow") t.run("item replace entity @s inventory.0 with arrow 3");
            start();
            use();
            t.ticks(ticks - 1);
            if (item == "bow" || item == "trident" || item == "crossbow" || item == "spyglass" || item == "shield" || ticks == 10) {
                dig(5);
                t.ticks(4);
            }
        } else if (name.starts_with("use ") && name.contains(" on ")) {
            const auto at = name.find(" on ");
            const auto item = name.substr(4, at - 4), target = name.substr(at + 4);
            if (target == "villager with a job")
                return meet("villager", item, R"(,VillagerData:{profession:"minecraft:farmer",level:1,type:"minecraft:plains"})", false);
            if (target == "iron_golem") return meet(target, item, ",Health:20f", false);
            for (auto kind : {"sheep", "cow", "pig", "villager", "creeper", "mooshroom"})
                if (target == kind) return meet(target, item, "", false);
            block(target);
            hold(item);
            if (item == "armor_stand 2") {
                // The cow of the scene before is still dying in the way.
                t.run("summon cow 0.5 1 2.5");
                t.run("kill @e[type=cow]");
            }
            start();
            if (item == "bucket") use(40);
            t.use(0, 0, 2, target == "oak_sign" || target == "pumpkin" ? 2 : 1, .5f);
            t.ticks(3);
        } else if (name.starts_with("hit ") || name.starts_with("kill ")) {
            if (name == "hit an armor stand") return meet("armor_stand", "air", "", true);
            const auto item = name.substr(name.find(" with ") + 6);
            if (item == "resistance") return meet("cow", "iron_sword", R"(,active_effects:[{id:"minecraft:resistance",amplifier:1,duration:999}])", true);
            if (item == "absorption") return meet("cow", "iron_sword", R"(,AbsorptionAmount:4f,attributes:[{id:"minecraft:max_absorption",base:20}])", true);
            if (name.starts_with("kill ")) return meet("chicken", item, ",Health:.5f", true);
            return meet("cow", item, "", true);
        } else if (name.starts_with("hurt: ")) {
            const auto what = name.substr(6);
            t.run("effect clear @s");
            if (what == "with resistance") t.run("effect give @s resistance infinite 1");
            if (what == "with absorption") t.run("effect give @s absorption infinite 0");
            if (what == "much absorption") t.run("effect give @s absorption infinite 3");
            if (what == "with armor") t.run("item replace entity @s armor.chest with iron_chestplate");
            if (what == "armor that breaks") t.run("item replace entity @s armor.chest with iron_chestplate[damage=239]");
            if (what == "a totem") t.run("item replace entity @s weapon.offhand with totem_of_undying");
            start();
            const auto amount = what == "more than the health" || what == "a totem" || what == "death by fall" ? "100" :
                                what == "a fraction" ? "1.26" : what == "much absorption" ? "3" : "5";
            t.run(std::format("damage @s {} minecraft:{}", amount, what.contains("armor") ? "mob_attack" : what == "death by fall" ? "fall" : "generic"));
            t.ticks(9);
        } else if (name.ends_with("by a pig") || name.ends_with("of a pig") || name.starts_with("wound,")) {
            t.run("effect clear @s");
            start();
            t.run("summon pig 0.5 0 2.5 {NoAI:1b}");
            if (name.starts_with("wound,")) {
                t.run("damage @s 5 generic");
                t.run("damage @e[type=pig,limit=1] 50 minecraft:player_attack by Alice");
                t.run("summon pig 0.5 0 3.5 {NoAI:1b}");
                t.ticks(name.ends_with("25") ? 25 : 1);
            }
            t.run(std::format("damage @s {} minecraft:{} by @e[type=pig,limit=1]", name.starts_with("hurt") ? 5 : 100,
                              name.contains("magic") ? "indirect_magic" : "mob_attack"));
            t.ticks(name.starts_with("hurt") ? 2 : 9);
        } else if (name.starts_with("one player ")) {
            const PlayerKey bob{1, 6};
            if (name.ends_with("bob")) subject = bob;
            if (!bob_number) {
                const auto peer = h.network.connect(h.bundle.protocol);
                h.network.admit({peer, {protocol::Uuid{bob.hi, bob.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
                h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
                t.ticks(3);
                if (!h.sessions.find(peer->id())) return false;
                bob_number = h.sessions.find(peer->id())->number;
            }
            t.run("effect clear @a");
            t.run("tp Bob 0.5 0 2 180 0");
            start();
            if (name.contains("kills")) {
                t.run("damage Bob 100 minecraft:player_attack by Alice");
                t.ticks(9);
            } else {
                h.input(h.play("interact").varint(*bob_number).varint(1).boolean(false).take());
                t.ticks(3);
            }
        } else if (name.starts_with("forty ticks")) {
            start();
            if (name.ends_with("sneaking")) t.sneak(true);
            // The scene steps 40 turns, or 42 with the sneaking. Asking for
            // the counters lets 7 more pass.
            t.ticks(name.ends_with("sneaking") ? 46 : 47);
            if (name.ends_with("sneaking")) { t.sneak(false); h.tick(); }
        } else if (name == "a jump") {
            start();
            for (double y : {.42, .75, 1., .8, .4, 0.}) t.move(.5, y, .5, !y);
        } else if (name.starts_with("walk ") || name == "sprint" || name == "sneak" || name == "fall slowly" ||
                   name == "climb" || name == "wade" || name == "dive") {
            const bool climb = name == "climb", fall = name == "fall slowly";
            const bool swim = name == "wade" || name == "dive";
            if (swim) t.run(std::format("fill -1 0 0 1 {} 20 water", name == "dive" ? 3 : 0));
            if (climb) {
                t.run("fill 0 0 0 0 5 0 ladder[facing=south]");
                t.run("fill 0 0 -1 0 5 -1 stone");
            }
            const int steps = climb || fall ? 20 : swim || name.contains("uneven") ? 30 : name == "sprint" ? 36 : 50;
            const double length = climb || fall ? 0 : swim ? .1 : name.contains("uneven") ? .137 :
                name.contains("below") ? .004 : name == "sprint" ? .28 : name == "sneak" ? .06 : .2;
            start();
            if (name == "sneak") t.sneak(true);
            if (name == "sprint") h.input(h.play("player_command").varint(1).varint(3).varint(0).take());
            double y = fall ? 4. : 0.;
            for (int i = 1; i <= steps; ++i) {
                y += climb ? .1 : fall ? -.2 : 0.;
                h.input(h.play("move_player_pos").f64(.5).f64(y).f64(.5 + i * length).u8(!fall && !climb).take());
                h.tick();
            }
            if (name == "sneak") t.sneak(false);
            if (name == "sprint") h.input(h.play("player_command").varint(1).varint(4).varint(0).take());
            t.ticks(2);
        } else if (name.starts_with("use ") || name.contains("craft") || name.starts_with("take from ") || name.starts_with("open a table")) {
            const bool craft = name.starts_with("craft ") || name.starts_with("throw a crafted");
            const bool table = craft || name.starts_with("open a table");
            if (table) {
                block("crafting_table");
                if (craft) hold(name.contains("full row") ? "oak_planks 8" : "oak_planks 2");
            } else if (name.starts_with("take from ")) {
                const std::string type = name.contains("blast") ? "blast_furnace" : name.contains("smoker") ? "smoker" : "furnace";
                block(type + R"({Items:[{Slot:2b,id:"minecraft:iron_ingot",count:5}]})");
            } else block(name.substr(4));
            start();
            t.use(0, 0, 2, 2, .5f);
            if (craft) {
                click(37);
                for (int n = name.contains("full row") ? 3 : 1; n; --n) { click(2, 1); click(5, 1); }
                click(37);
                if (name.contains("full row")) click(0, 0, 1);
                else if (name.starts_with("throw")) click(0, 0, 4);
                else if (name.contains("hotbar")) click(0, 5, 2);
                else { click(0); click(39); }
            } else if (name.starts_with("take from ")) {
                if (name.contains("half")) { click(2, 1); click(30); }
                else click(2, 0, 1);
            }
            h.input(h.play("container_close").varint(1).take());
            t.ticks(2);
        } else return false;
        return true;
    }

    std::string compare(const std::string& name, const Json& value) {
        if (!act(name)) return "action unavailable";
        require(h.sessions.find(h.id), "statistics client left during " + name);
        const auto after = h.engine->player(subject)->statistics;
        const auto kinds = statistic_names(h.bundle.protocol).kinds;
        std::map<std::string, int> actual, expected;
        for (std::size_t i = 0; i < kinds.size(); ++i) {
            const auto kind = static_cast<StatisticKind>(i);
            for (const auto& [id, count] : after.group(kind)) {
                const auto key = id.substr(10);
                if (!name.starts_with("forty ticks") && kind == StatisticKind::custom &&
                    (key == "play_time" || key == "total_world_time" || key == "time_since_death" ||
                     key == "time_since_rest" || key == "crouch_time")) continue;
                if (const int delta = count - before.get(kind, id))
                    actual[std::string(kinds[i].substr(10)) + "/" + key] = delta;
            }
        }
        for (const auto& [key, count] : value.find("grew")->members()) expected[key] = static_cast<int>(count.as_number());
        std::string differences;
        if (name.starts_with("dig ")) {
            // Whether the drop rolls to the player's feet is left to chance.
            const auto rolled = [](const auto& entry) { return entry.first.starts_with("picked_up/"); };
            std::erase_if(actual, rolled);
            std::erase_if(expected, rolled);
        }
        if (actual != expected) {
            differences = "statistics";
            for (const auto& [key, count] : actual) differences += std::format(" {}={}", key, count);
        }
        if (auto* want = value.string("held"); want && *want != held(h)) {
            // The scene read the first id in the answer, which is that of
            // the arrow in a loaded crossbow.
            const auto& hand = h.engine->player(player)->slots[hotbar_first];
            if (*want != "arrow 1" || held(h) != "crossbow 1" || hand.components.empty()) differences += " held " + held(h);
        }
        if (auto* want = value.string("left"); want && (*want == "gone") != h.engine->block(level, {0,0,2})->is_air())
            differences += " block";
        if (const auto* at = value.string("at")) {
            const auto p = h.engine->player(player)->avatar->position;
            double x{}, y{}, z{};
            if (std::sscanf(at->c_str(), "[%lfd,%lfd,%lfd]", &x, &y, &z) != 3 ||
                std::abs(p.x - x) > 1e-6 || std::abs(p.y - 60 - y) > 1e-6 || std::abs(p.z - z) > 1e-6)
                differences += " position";
        }
        return differences;
    }
};

void statistics(const std::string& version) {
    const auto* jar = official_jar(version == "1.21.8" ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
    if (!jar) return;
    const auto release = "java-" + version;
    const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
    auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
    // Stage.clear resets the surroundings and inventory, but neither
    // client asks to respawn. Keep the same players from the first lethal
    // hit through the remaining fights, movement and clock observations.
    std::optional<Action> ongoing;
    replay_probe("progress/statistics", version, [&](const std::string& scene, const Json& value) {
        if (scene == "hurt: more than the health") ongoing.emplace(release, data);
        else if (ongoing) {
            ongoing->subject = player;
            ongoing->h.calm(0); // answer the last keep-alive
            require(ongoing->h.engine->player(player)->avatar->living.dead, "unexpected respawn before " + scene);
            auto& t = ongoing->t;
            t.run("kill @e[type=!player]");
            t.run("fill -1 0 0 1 6 24 air");
            t.run("kill @e[type=!player]");
            t.run("clear @a");
            t.run("effect clear @a");
            t.run("effect give @a resistance infinite 4 true");
            t.run("effect give @a saturation infinite 0 true");
            t.run("advancement revoke @a everything");
        }
        return ongoing ? ongoing->compare(scene, value) : Action(release, data).compare(scene, value);
    });
}

// progress/pickup, "four spaces then a free slot at tick four": a player with
// room for four of ten stones takes them in silence. Only who takes the last
// ones is seen collecting, and counts what was left then.
void share(const std::string& version) {
    const auto* jar = official_jar(version == "1.21.8" ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
    if (!jar) return;
    const auto release = "java-" + version;
    const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
    Trial t{action_host(release, std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value()))};
    auto& h = *t.h;
    h.join();
    t.ticks(3);
    for (int slot = 0; slot < 36; ++slot)
        t.run(std::format("item replace entity @s container.{} with {}", slot, slot ? "dirt 64" : "stone 60"));
    const auto counted = [&] { return h.engine->player(player)->statistics.get(StatisticKind::picked_up, "minecraft:stone"); };
    const std::vector<int> told{h.packet("take_item_entity"), h.packet("set_entity_data")};
    t.run(R"(summon item 0.5 0 0.5 {Item:{id:"minecraft:stone",count:10},PickupDelay:5s,Motion:[0d,0d,0d]})");
    t.ticks(2);
    h.selected({});
    t.ticks(12);
    require(h.engine->player(player)->slots[hotbar_first].count == 64, "four stones fit");
    require(!counted() && h.selected(told).empty(), "nobody hears of a part");
    t.run("item replace entity @s container.1 with air");
    t.ticks(3);
    require(h.engine->player(player)->slots[hotbar_first + 1].count == 6 && counted() == 6, "the last six are counted");
    require(h.selected({told[0]}).size() == 1, "one collection is shown");
}

CIRCUIT_TEST("a stack taken in part counts for who takes the rest (1.21.4)") { share("1.21.4"); }
CIRCUIT_TEST("a stack taken in part counts for who takes the rest (1.21.8)") { share("1.21.8"); }

CIRCUIT_TEST("statistics probe counts the changes of each action (1.21.4)") { statistics("1.21.4"); }
CIRCUIT_TEST("statistics probe counts the changes of each action (1.21.8)") { statistics("1.21.8"); }

} // namespace
} // namespace circuit::test::avatar
