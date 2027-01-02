// SPDX-License-Identifier: AGPL-3.0-only
// What the effects of a pack's enchantments do to a player and to whom they
// strike (tools/probe, packs/effects).
#include "pack_exchange.hpp"
#include "probe.hpp"

namespace circuit::test::exchange {
namespace {
using auth::Json;

// The numbers of an official answer, such as "[0.0d, 1.5d]".
std::vector<double> numbers(std::string_view text) {
    static const std::regex form(R"((^|[^\w.])(-?\d+(\.\d+)?(E-?\d+)?))");
    std::vector<double> out;
    const std::string all(text);
    for (std::sregex_iterator it(all.begin(), all.end(), form), end; it != end; ++it) out.push_back(std::stod((*it)[2]));
    return out;
}
std::vector<double> numbers(const Json* value) {
    return value && value->kind() == Json::Kind::string ? numbers(value->as_string()) : std::vector<double>{};
}
std::string listed(const std::vector<double>& values) {
    std::string out;
    for (const auto value : values) out += (out.empty() ? "" : " ") + std::format("{}", value);
    return "[" + out + "]";
}

struct Lab {
    Server server;
    std::string differences;
    bool modern;

    Lab(const char* version, const std::shared_ptr<const server::ServerData>& data)
        : server(version, data, {}, false, [](view::Sessions::Config& config) { config.local_seed = 0; }),
          modern(server.bundle.protocol == 772) {
        run({"gamerule doMobLoot false", "gamerule naturalRegeneration false", "team add red", "team join red alice", "gamemode survival alice",
             "attribute alice minecraft:max_health base set 100"});
    }
    void run(std::initializer_list<std::string> lines) { for (const auto& line : lines) (void)server.command(line); }
    // The numbers of `data get`, or none without such a value.
    std::vector<double> read(const std::string& target, const std::string& path) { return values(server.command("data get entity " + target + " " + path)); }
    // Several of them in one tick, as the recorder asks.
    std::vector<std::vector<double>> read(std::initializer_list<std::pair<std::string, std::string>> asked, int strike_next = 0) {
        (void)server.messages();
        for (const auto& [target, path] : asked)
            server.network.receive(server.id, server.play("chat_command").string("data get entity " + target + " " + path).take());
        if (strike_next) hit(strike_next);
        server.tick();
        std::vector<std::vector<double>> out;
        for (const auto& line : server.messages())
            if (line.contains("commands.data.entity.query") || line.contains("arguments.nbtpath.nothing_found")) out.push_back(values({line}));
        require(out.size() == asked.size(), "an answer to each question");
        return out;
    }
    static std::vector<double> values(const std::vector<std::string>& lines) {
        std::vector<double> out;
        static const std::regex form(R"rx(text:"(-?\d+(\.\d+)?(E-?\d+)?)")rx");
        for (const auto& line : lines) {
            if (!line.contains("commands.data.entity.query")) continue;
            for (std::sregex_iterator it(line.begin(), line.end(), form), end; it != end; ++it) out.push_back(std::stod((*it)[1]));
        }
        return out;
    }
    // False as well for one who is gone. The health then tells so.
    bool burns(const std::string& who) {
        const auto time = read(who, "Fire");
        return !time.empty() && time.front() > 0;
    }
    std::size_t calls() {
        for (const auto& line : server.command("execute store result score #n lab run data get storage lab:log calls")) (void)line;
        return static_cast<std::size_t>(server.score("#n", "lab").value_or(0));
    }
    int count(const std::string& line) {
        run({"scoreboard players set #n lab 0", "execute store result score #n lab " + line});
        return server.score("#n", "lab").value_or(0);
    }
    void differ(const std::string& what, const auto& ours, const auto& theirs) {
        if (ours != theirs) differences += std::format("{}{}: {} for {}", differences.empty() ? "" : "; ", what, shown(ours), shown(theirs));
    }
    static std::string shown(const std::vector<double>& v) { return listed(v); }
    static std::string shown(auto v) { return std::format("{}", v); }

    void clear() {
        run({"scoreboard objectives add lab dummy", "kill @e[type=!player]", "clear alice", "effect clear alice", "data modify storage lab:log calls set value []",
             "fill -8 -60 -8 8 -50 8 air", "fill -8 -61 -8 8 -61 8 grass_block", "tp alice 0.5 -60 0.5 0 0", "effect give alice instant_health 1 10 true"});
        server.tick(12);
        run({"effect clear alice"});
    }
    void target(const std::string& kind, const std::string& more) {
        run({std::format("summon {} 0.5 -60 2.5 {{NoAI:1b,Silent:1b,Health:500f,Tags:[\"t\"],PersistenceRequired:1b,"
                         "attributes:[{{id:\"minecraft:max_health\",base:500d}}]{}}}", kind, more)});
    }
    void hit(int number) { server.network.receive(server.id, server.play("interact").varint(number).varint(1).boolean(false).take()); }
    int attack() {
        const auto& frames = server.network.delivered(server.id).frames;
        // The last entity that alice saw appear.
        int number{};
        for (const auto& frame : frames) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(server.network.threshold());
            decoder.feed(frame).value();
            auto body = decoder.next().value().value();
            protocol::Reader in(body);
            if (in.varint().value() == server.wire.ids().id(protocol::State::play, protocol::Bound::clientbound, "add_entity")) number = in.varint().value();
        }
        hit(number);
        server.tick();
        return number;
    }
    // Who bears the enchantment, apart from the one struck.
    void self(const Json& theirs, bool timed = false) {
        if (!timed) differ("own health", read("alice", "Health"), numbers(theirs.find("health")));
        differ("own effect", !read("alice", "active_effects[0].amplifier").empty(), theirs.find("effects")->kind() == Json::Kind::string);
        const auto fire = numbers(theirs.find("fire"));
        differ("burning", burns("alice"), fire.at(0) > 0);
        differ("stands", count("if entity @e[type=armor_stand]") > 0, theirs.string("stands")->starts_with("Test passed"));
        const auto gold = numbers(theirs.find("gold"));
        differ("gold", count("run fill -8 -61 -8 8 -50 8 glass replace gold_block"), static_cast<int>(gold.empty() ? 0 : gold[0]));
    }

    std::string strike(const std::string& name, int level, const Json& theirs, const std::string& kind = "pig", const std::string& more = {}) {
        clear();
        target(kind, more);
        run({std::format("item replace entity alice weapon.mainhand with iron_sword[enchantments={{\"lab:{}\":{}}}]", name, level)});
        server.tick(30);
        // The recorder reads between two ticks: the next blow falls in the tick
        // that answers about the one before it.
        const auto number = attack();
        auto left = theirs.find("blows")->items().size();
        for (const auto& blow : theirs.find("blows")->items()) {
            const std::string struck = "@e[tag=t,limit=1]";
            const auto now = read({{struck, "Health"}, {struck, "Motion"}, {struck, "active_effects[0].amplifier"}, {struck, "Fire"},
                                   {"alice", "SelectedItem.components.minecraft:damage"}}, --left ? number : 0);
            differ("health", now[0], numbers(blow.find("health")));
            differ("motion", now[1], numbers(blow.find("motion")));
            differ("effect", !now[2].empty(), blow.find("effects")->kind() == Json::Kind::string);
            differ("fire", !now[3].empty() && now[3].front() > 0, numbers(blow.find("fire")).at(0) > 0);
            static const std::regex form(R"rx("minecraft:damage": (\d+))rx");
            std::smatch damage;
            const auto sword = blow.string("sword") ? *blow.string("sword") : "";
            differ("wear", now[4],
                   std::regex_search(sword, damage, form) ? std::vector{std::stod(damage[1])} : std::vector<double>{});
        }
        differ("calls", calls(), static_cast<std::size_t>(std::ranges::count(*theirs.string("calls"), '{')));
        self(*theirs.find("self"));
        return std::exchange(differences, {});
    }
    std::string protect(const std::string& name, int level, const Json& theirs) {
        clear();
        run({std::format("item replace entity alice armor.chest with iron_chestplate[enchantments={{\"lab:damage_protection_{}\":{}}}]", name, level),
             "damage alice 20 minecraft:mob_attack"});
        differ("health", read("alice", "Health"), numbers(&theirs));
        return std::exchange(differences, {});
    }
    std::string wear(const std::string& name, int level, const Json& theirs) {
        clear();
        run({std::format("item replace entity alice armor.chest with iron_chestplate[damage=100,enchantments={{\"lab:{}\":{}}}]", name, level)});
        server.tick(10);
        // The ticks between two commands are not those of the recording.
        differ("calls", calls() > 0, *theirs.string("calls") != "[]");
        self(theirs, true);
        return std::exchange(differences, {});
    }
    std::string reply(const std::string& name, const Json& theirs) {
        clear();
        target("zombie", {});
        run({std::format("item replace entity alice armor.chest with iron_chestplate[damage=100,enchantments={{\"lab:reply_{}\":1}}]", name),
             "damage alice 2 minecraft:mob_attack by @e[tag=t,limit=1]"});
        differ("calls", calls(), static_cast<std::size_t>(std::ranges::count(*theirs.string("calls"), '{')));
        differ("health", read("@e[tag=t,limit=1]", "Health"), numbers(theirs.find("health")));
        self(*theirs.find("self"));
        return std::exchange(differences, {});
    }
};

// The vanilla data under the pack of a scene, without the official jar nothing.
std::shared_ptr<const server::ServerData> scene_data(const std::string& scene, const std::string& release) {
    const auto* jar = official_jar(release == "1.21.8" ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
    if (!jar) return {};
    PackExchange files;
    std::ifstream in(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/packs/" + scene + ".json");
    const auto pack = Json::parse(std::string(std::istreambuf_iterator<char>(in), {}));
    require(pack.has_value(), "the pack of the scene");
    const auto root = files.root / "lab";
    fs::create_directories(root);
    std::ofstream(root / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"lab"}})";
    for (const auto& [path, text] : pack->members()) {
        fs::create_directories((root / path).parent_path());
        std::ofstream(root / path, std::ios::binary) << text.as_string();
    }
    return std::make_shared<server::ServerData>(
        server::load_server_data(**BundleRegistry::select_for_replay("java-" + release, portal_rules), {jar, {root}}).value());
}

void effects(const std::string& release) {
    const bool modern = release == "1.21.8";
    const auto version = "java-" + release;
    const auto data = scene_data("effects", release);
    if (!data) return;
    Lab lab(version.c_str(), data);
    const std::string armor = modern ?
        ",equipment:{chest:{id:\"minecraft:diamond_chestplate\",count:1},legs:{id:\"minecraft:diamond_leggings\",count:1}}" :
        ",ArmorItems:[{},{id:\"minecraft:diamond_leggings\",count:1},{id:\"minecraft:diamond_chestplate\",count:1},{}]";
    replay_probe("packs/effects", release, [&](const std::string& scene, const Json& theirs) -> std::string {
        const auto space = scene.find(' ');
        const auto verb = scene.substr(0, space);
        auto name = scene.substr(space + 1);
        int level = 1;
        if (verb == "damage" || verb == "wear" || verb == "protection") {
            level = name.back() - '0';
            name.resize(name.size() - 2);
        }
        if (verb == "damage") return lab.strike("damage_" + name, level, theirs);
        if (verb == "wear") return lab.strike("item_damage_" + name, level, theirs);
        if (verb == "protection") return lab.protect(name, level, theirs);
        if (verb == "armor") return lab.strike("armor_effectiveness_" + name, 1, theirs, "zombie", armor);
        if (verb == "knockback" || verb == "strike" || verb == "self") return lab.strike(verb + "_" + name, 1, theirs);
        if (verb == "reply") return lab.reply(name, theirs);
        return lab.wear(verb + "_" + name, scene == "test level" ? 2 : 1, theirs);
    });
}
// Bows, crossbows and tools with such enchantments (packs/shooting).
struct Range : Lab {
    Range(const char* version, const std::shared_ptr<const server::ServerData>& data) : Lab(version, data) {
        run({"gamerule doMobLoot true", "fill -12 -60 20 12 -45 20 gold_block"});
    }
    void ready(const std::string& item, const std::string& enchantment, const std::string& level, const std::string& more) {
        clear();
        run({"fill -8 -60 -8 8 -50 19 air", "experience set alice 0 points", "experience set alice 0 levels",
             std::format("item replace entity alice weapon.mainhand with {}[enchantments={{\"lab:{}\":{}}}]", item, enchantment, level), more});
        server.tick(8);
    }
    void use() { server.network.receive(server.id, server.play("use_item").varint(0).varint(++sequence).f32(0).f32(0).take()); }
    void draw(int ticks) {
        use();
        server.tick(ticks);
        server.network.receive(server.id, server.play("player_action").varint(5).position({0, 0, 0}).i8(0).varint(0).take());
        server.tick();
    }
    int left() { return count("run clear alice arrow 0"); }
    void flown(const Json& theirs) {
        const auto flying = static_cast<int>(theirs.find("courses")->items().size());
        differ("arrows", count("if entity @e[type=arrow]"), flying);
        // Each one's level of piercing, who may pick it up and whether it burns, in any order.
        for (const auto& [key, path] : {std::pair{"piercing", "PierceLevel"}, std::pair{"pickup", "pickup"}, std::pair{"fire", "Fire"}}) {
            std::map<double, int> wanted;
            for (const auto& value : theirs.find(key)->items()) ++wanted[numbers(&value).at(0)];
            for (const auto& [value, n] : wanted) {
                const auto form = std::format("{:.0f}{}", value, std::string_view(key) == "fire" ? "s" : "b");
                // The fire of a flight goes out tick by tick.
                if (std::string_view(key) == "fire" && value > 0) differ("burning", count("if entity @e[type=arrow,nbt=!{Fire:0s}]"), n);
                else differ(key, count(std::format("if entity @e[type=arrow,nbt={{{}:{}}}]", path, form)), n);
            }
        }
        std::vector<int> theirs_turned, ours_turned;
        for (const auto& course : theirs.find("courses")->items()) theirs_turned.push_back(static_cast<int>(course.items().at(0).as_number()));
        std::ranges::sort(theirs_turned);
        for (const int turned : theirs_turned) {
            // The course to the nearest five degrees, from the way since the shot.
            const int found = count(std::format("if entity @e[type=arrow,tag=!seen,y_rotation={}..{}]", -turned - 2.6, -turned + 2.6));
            if (found < std::ranges::count(theirs_turned, turned)) ours_turned.push_back(turned);
        }
        if (!ours_turned.empty()) differences += std::format("{}no arrow at {} degrees", differences.empty() ? "" : "; ", ours_turned.front());
        differ("left", left(), static_cast<int>(theirs.find("left")->as_number()));
        server.tick(); // what the counts above stored is settled
        differ("wear", read("alice", "SelectedItem.components.minecraft:damage"), numbers(theirs.find("wear")));
        server.tick(11);
        differ("calls", calls(), static_cast<std::size_t>(std::ranges::count(*theirs.string("calls"), '{')));
        differ("stands", count("if entity @e[type=armor_stand]"), static_cast<int>(theirs.find("stands")->items().size()));
        differ("flying", count("if entity @e[type=arrow]"), static_cast<int>(theirs.find("flying")->as_number()));
    }
    std::string bow(const std::string& name, const std::string& level, const Json& theirs) {
        ready("bow", name, level, "give alice arrow 20");
        draw(25);
        flown(theirs);
        return std::exchange(differences, {});
    }
    std::string crossbow(const std::string& name, const std::string& level, int ticks, const Json& theirs) {
        ready("crossbow", name, level, "give alice arrow 20");
        draw(ticks);
        const auto loaded = theirs.string("loaded");
        differ("loaded", count("run data get entity alice SelectedItem.components.minecraft:charged_projectiles"),
               loaded ? static_cast<int>(pieces(*loaded)) : 0);
        differ("left", left(), static_cast<int>(theirs.find("left")->as_number()));
        if (const auto* shot = theirs.find("shot")) {
            use();
            server.tick();
            flown(*shot);
        }
        return std::exchange(differences, {});
    }
    static std::size_t pieces(std::string_view text) {
        std::size_t found{};
        for (auto at = text.find("id:"); at != text.npos; at = text.find("id:", at + 1)) ++found;
        return found;
    }
private:
    int sequence{};
};

void shooting(const std::string& release) {
    const auto data = scene_data("shooting", release);
    if (!data) return;
    Range range(("java-" + release).c_str(), data);
    replay_probe("packs/shooting", release, [&](const std::string& scene, const Json& theirs) -> std::string {
        std::istringstream in(scene);
        std::string verb, name, level;
        in >> verb >> name >> level;
        if (verb == "bow") return range.bow(name, level, theirs);
        if (verb == "crossbow") return range.crossbow(name, level, 26, theirs);
        if (verb == "charge") return range.crossbow("charge_" + name, "1", std::stoi(level), theirs);
        return {}; // tridents, blocks and mobs: compared with tools/probe alone
    });
}
CIRCUIT_TEST("bows and crossbows with pack enchantments shoot like on the official server (1.21.4)") { shooting("1.21.4"); }
CIRCUIT_TEST("bows and crossbows with pack enchantments shoot like on the official server (1.21.8)") { shooting("1.21.8"); }

CIRCUIT_TEST("effects of pack enchantments do what they do on the official server (1.21.4)") { effects("1.21.4"); }
CIRCUIT_TEST("effects of pack enchantments do what they do on the official server (1.21.8)") { effects("1.21.8"); }

} // namespace
} // namespace circuit::test::exchange
