// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/server_properties.hpp"
#include "../../app/world.hpp"
#include "../support/check.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace circuit::test {
namespace {
using server::Properties;
namespace fs = std::filesystem;

struct Directory {
    fs::path path;
    Directory() {
        auto name = (fs::temp_directory_path() / "circuit-properties-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create test directory");
        path = name;
    }
    ~Directory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    fs::path file() const { return path / "server.properties"; }
    void put(std::string_view text) const { std::ofstream(file(), std::ios::binary) << text; }
    std::string get() const {
        std::ifstream in(file(), std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }
};

template<class F> bool fails(F f) {
    try { f(); } catch (const std::exception&) { return true; }
    return false;
}

std::string value(std::string_view key, std::string_view text) {
    return Properties::parse(std::string(key) + '=' + std::string(text)).text(key);
}

CIRCUIT_TEST("server properties read the syntax that the official servers were seen to read") {
    const auto p = Properties::parse("#a comment\n!other comment\nzzz-unknown=1\nmotd = spaced \\u0041 \\\n   continued\n"
                                     "max-players:7\npvp false\nserver-port=25960\r\nmax-players=8\n");
    require(p.text("motd") == "spaced A continued" && p.text("max-players") == "8" && !p.flag("pvp") &&
            p.number("server-port") == 25960, "comments, separators, continuation, escape and the last of two entries");
    const auto text = p.write(std::chrono::sys_seconds{std::chrono::seconds(1782291660)});
    require(text.starts_with("#Minecraft server properties\n#") && text.ends_with("\nzzz-unknown=1\n"),
            "header first and unknown keys kept in order");
    require(text.contains(" 2026\naccepts-transfers=false\nallow-flight=false\nallow-nether=true\n"), "missing entries are added");
    require(text.contains("\nlevel-type=minecraft\\:normal\n") && text.contains("\ngenerator-settings={}\n"), "escaped colon");
    require(Properties::parse(text).write({}) == Properties(p).write({}), "the written file reads back the same");
}

CIRCUIT_TEST("server properties fall back to Latin-1 for the whole file when any byte is not UTF-8") {
    const auto p = Properties::parse("motd=utf\xc3\xa9 latin\xe9\n");
    require(p.text("motd") == "utf\xc3\x83\xc2\xa9 latin\xc3\xa9" && p.warnings().size() == 1, "observed double encoding");
    require(p.write({}).contains("\nmotd=utf\xc3\x83\xc2\xa9 latin\xc3\xa9\n"), "written as UTF-8 without escapes");
    require(Properties::parse("motd=\\ud83d\\ude00\\ud83d.").text("motd") == "\xf0\x9f\x98\x80\xef\xbf\xbd.", "surrogates");
    require(fails([] { (void)Properties::parse("motd=\\u12"); }), "malformed escape");
    require(fails([] { (void)Properties::parse(std::string(Properties::max_bytes + 1, '#')); }), "bounded file");
}

CIRCUIT_TEST("server properties turn unreadable values into the recorded ones") {
    for (auto word : {"abc", "yes", "1", ""})
        for (auto key : {"allow-nether", "enable-status", "white-list", "online-mode", "spawn-monsters"})
            require(value(key, word) == "false", "any other word is false, even against a true default");
    require(value("white-list", "TRUE") == "true", "letter case of true");
    for (auto word : {"abc", "5.5", "99999999999", ""})
        require(value("max-players", word) == "20" && value("entity-broadcast-range-percentage", word) == "100",
                "default instead of an unreadable number");
    require(value("max-players", "+3") == "3" && value("max-players", "-1") == "-1" &&
            value("view-distance", "2147483647") == "2147483647", "numbers out of range are kept");
    require(value("max-tick-time", "99999999999") == "99999999999" && value("max-tick-time", "5.5") == "60000", "64-bit entry");
    require(value("max-world-size", "0") == "1" && value("max-world-size", "2147483647") == "29999984" &&
            value("entity-broadcast-range-percentage", "+3") == "10" &&
            value("entity-broadcast-range-percentage", "5000") == "1000", "the two clamped entries");
    require(value("difficulty", "0") == "peaceful" && value("difficulty", "7") == "hard" && value("difficulty", "-1") == "hard" && value("difficulty", "HARD") == "easy" &&
            value("difficulty", "") == "easy" && value("difficulty", "normal") == "normal", "difficulty names and numbers");
    require(value("gamemode", "3") == "spectator" && value("gamemode", "9") == "survival" &&
            value("gamemode", "Creative") == "survival", "game modes");
    require(value("level-type", "largeBiomes") == "largebiomes" && value("level-seed", " 12 ") == "12 " &&
            value("region-file-compression", "gzip") == "gzip" && value("motd", "").empty(), "text stays, level type in lower case");
}

CIRCUIT_TEST("a server properties file sets the server directory, the world below it and the network") {
    const Directory at;
    at.put("server-ip=\nserver-port=25960\nlevel-name=a b\nonline-mode=false\nmax-players=0\nenable-status=1\nwhite-list=true\n"
           "player-idle-timeout=7\ngamemode=1\ndifficulty=3\nmotd=\nspawn-protection=5\nrate-limit=50\n"
           "entity-broadcast-range-percentage=50\nsimulation-distance=32\npvp=false\nmax-tick-time=1000\nrcon.password=hidden word\n");
    app::PropertiesFile file(at.file());
    const auto c = file.config();
    require(c.world == at.path / "a b" && c.server_directory == at.path && c.address == "0.0.0.0" && c.port == 25960, "places");
    require(c.offline && !c.status && c.players == 0 && c.whitelist == true && c.idle_minutes == 7 && c.game_mode == 1 &&
            c.difficulty == 3 && !c.host_rules.pvp && c.host_rules.nether && c.motd.empty() && c.spawn_protection == 5 && c.rate_limit == 50 && c.broadcast_range == 50,
            "values in force");
    require(c.simulation == 8, "the largest simulated radius");
    std::string notes;
    for (const auto& note : file.notes()) notes += note + '\n';
    require(notes.contains("simulation-distance=32 is outside") && notes.contains("max-tick-time has no effect") && !notes.contains("hidden"),
            "limits are reported and the password is not");
    const auto merged = app::parse_config("white-list=false\nmotd=other\nport=1\n", c);
    require(merged.whitelist == false && merged.motd == "other" && merged.port == 1 && merged.idle_minutes == 7, "Circuit settings win");
    require(fails([&] { (void)app::parse_config("white-list=false\nwhite-list=true\n", c); }), "but only once");
}

CIRCUIT_TEST("startup names inactive RCON settings without disclosing the password") {
    const Directory at;
    at.put("simulation-distance=8\nenable-rcon=true\nrcon.port=25576\nrcon.password=hidden word\n");
    app::PropertiesFile file(at.file());
    (void)file.config();
    std::string notes;
    for (const auto& note : file.notes()) notes += note + '\n';
    require(notes.contains("enable-rcon has no effect") && notes.contains("rcon.port has no effect") &&
            notes.contains("rcon.password has no effect") && !notes.contains("hidden word"), "keys alone");
    require(file.save() && Properties::parse(at.get()).text("rcon.password") == "hidden word", "still saved");
    at.put("simulation-distance=8\nenable-rcon=false\nrcon.port=25575\nrcon.password=\n");
    app::PropertiesFile defaults(at.file());
    (void)defaults.config();
    require(defaults.notes().empty(), "the defaults are quiet");
}

CIRCUIT_TEST("Query uses the last world directory even with a trailing separator") {
    const Directory at;
    at.put("enable-query=true\nlevel-name=places/survival/\n");
    const auto c = app::PropertiesFile(at.file()).config();
    require(c.enable_query && c.query_map() == "survival", "level-name");
    require(app::parse_config("world-directory=other/Valley/.\n", c).query_map() == "Valley", "world override");
    require(app::Config{}.query_map() == "world", "no world directory");
}

CIRCUIT_TEST("a new hardcore world is one from its first checkpoint") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Directory at;
        auto c = app::parse_config("entity-namespace=943a61b5-c51a-4eec-b651-41277233ebff\nplayer-rules=v15\nhardcore=true\n"
                                   "pvp=false\nlevel-seed=4\n");
        c.version = version;
        c.world = at.path / "world";
        const auto stored = [&] {
            app::World world(c, app::World::Open::existing);
            const auto state = world.engine().dump();
            return state.time == 0 && state.host_rules == contracts::HostRules{.hardcore = true, .pvp = false} && state.difficulty == 3;
        };
        { app::World world(c, app::World::Open::play); } // killed before its first tick
        require(stored(), "the first checkpoint holds the rules");
        c.host_rules.hardcore = false;
        { app::World world(c, app::World::Open::play); world.advance(); }
        app::World world(c, app::World::Open::existing);
        require(world.engine().dump().host_rules.hardcore, "the setting cannot soften it later");
    }
}

CIRCUIT_TEST("a server properties file cannot place the world outside the server directory") {
    const Directory at;
    for (auto name : {"../up", "/tmp/up", "a/../../b", ".", "", "a/.."}) {
        at.put("level-name=" + std::string(name) + '\n');
        require(fails([&] { (void)app::PropertiesFile(at.file()).config(); }), name);
    }
    for (auto line : {"server-port=70000", "server-port=-1", "enable-query=true\nquery.port=0"}) {
        at.put(line);
        require(fails([&] { (void)app::PropertiesFile(at.file()).config(); }), line);
    }
}

CIRCUIT_TEST("writing server properties keeps the permissions, unknown keys and link of the file") {
    const Directory at;
    at.put("rcon.password=secret\nother=x\nmotd=first\n");
    require(::chmod(at.file().c_str(), 0600) == 0, "private file");
    fs::create_symlink(at.file(), at.path / "link");
    app::PropertiesFile file(at.path / "link");
    at.put("motd=edited while running\n");
    require(file.save(true, 9).has_value(), "write");
    const auto text = at.get();
    require(text.contains("\nwhite-list=true\n") && text.contains("\nplayer-idle-timeout=9\n") && text.contains("\nmotd=first\n") &&
            text.contains("\nother=x\n") && text.contains("\nrcon.password=secret\n"), "memory replaces an edit of the running file");
    struct stat info {};
    require(::stat(at.file().c_str(), &info) == 0 && (info.st_mode & 0777) == 0600 && fs::is_symlink(at.path / "link"),
            "mode and link");
    require(std::distance(fs::directory_iterator(at.path), {}) == 2, "no staging file remains");
    const Directory fresh;
    app::PropertiesFile created(fresh.file());
    require(!created.existed() && created.save() && fresh.get().contains("\nmax-players=20\n"), "defaults for a missing file");
    require(created.config().world == fresh.path / "world", "default world name");
}

CIRCUIT_TEST("an oversized rewrite leaves the original server properties readable") {
    const Directory at;
    const std::string original = "other=" + std::string(Properties::max_bytes / 2, '!');
    at.put(original);
    app::PropertiesFile file(at.file());
    require(!file.save(true, 9) && at.get() == original, "escaping the value would exceed the read limit");
    require(!file.values().flag("white-list") && !file.values().number("player-idle-timeout"),
            "the failed edit leaves both settings alone");
}

// Whether a tag is what a recording holds, {"type": ..., "value": ...}.
bool same(const protocol::nbt::Tag& tag, const std::string& type, const auth::Json& value) {
    using protocol::nbt::TagType;
    if (type == "string") return tag.type() == TagType::string && tag.text() == value.as_string();
    if (type == "byte") return tag.type() == TagType::byte_ && static_cast<double>(tag.integer()) == value.as_number();
    if (type == "compound")
        return tag.type() == TagType::compound && tag.keys().size() == value.members().size() &&
               std::ranges::all_of(value.members(), [&](const auto& member) {
                   const auto* part = tag.find(member.first);
                   return part && same(*part, member.second.find("type")->as_string(), *member.second.find("value"));
               });
    if (type != "list" || tag.type() != TagType::list) return false;
    const auto& parts = value.find("value")->items();
    if (tag.items().size() != parts.size()) return false;
    for (std::size_t i = 0; i < parts.size(); ++i)
        if (!same(tag.items()[i], value.find("type")->as_string(), parts[i])) return false;
    return true;
}

// What the official servers sent, for each way to write the prompt.
CIRCUIT_TEST("resource pack prompts reach clients like those of the official servers") {
    const auto read = [](const std::string& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const auto tried = auth::Json::parse(read("tests/fixtures/probes/join/prompts.json"));
    require(tried.has_value(), "the prompts that were tried");
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        std::istringstream recording(read("tests/fixtures/probes/join/prompts-" + version + ".jsonl"));
        std::string line, faults;
        std::size_t seen = 0;
        std::getline(recording, line);
        while (std::getline(recording, line)) {
            const auto row = auth::Json::parse(line);
            const auto name = row->find("case")->as_string();
            app::Config::ClientPack pack;
            pack.url = "https://example.invalid/offer.zip";
            pack.prompt = tried->find(name)->as_string();
            std::optional<net::ResourcePackOffer> offer;
            try {
                offer = pack.resolve(version == "1.21.4" ? 769 : 772);
            } catch (const std::invalid_argument&) {}
            auto sent = offer ? offer->component : std::nullopt;
            if (offer && offer->prompt) sent = protocol::nbt::Tag::string(*offer->prompt);
            const auto* expected = row->find("value")->items().at(0).items().at(1).find("promptMessage");
            if (bool(sent) != bool(expected) ||
                (sent && !same(*sent, expected->find("type")->as_string(), *expected->find("value")))) faults += "; " + name;
            ++seen;
        }
        require(seen == tried->members().size(), version + ": every prompt was recorded");
        require(faults.empty(), version + faults);
    }
}

CIRCUIT_TEST("bad resource pack and link properties are left out one by one") {
    const Directory at;
    at.put("resource-pack=http\\://127.0.0.1\\:1/a.zip\nresource-pack-id=xyz\nresource-pack-sha1=xyz\nresource-pack-prompt={bad\n"
           "bug-report-link=ftp\\://x.y/\nrequire-resource-pack=true\nsimulation-distance=8\n");
    app::PropertiesFile file(at.file());
    const auto offer = file.config().client_pack.resolve();
    require(offer && offer->url == "http://127.0.0.1:1/a.zip" && offer->required && offer->sha1.empty() && !offer->prompt,
            "the offer survives");
    require(file.notes().size() == 4 && file.config().bug_report_link.empty(), "one line each");
    at.put("require-resource-pack=true\n");
    require(!app::PropertiesFile(at.file()).config().client_pack.resolve(), "no address, no offer");
}

CIRCUIT_TEST("server properties describe a new world and leave a saved one alone") {
    const Directory at;
    at.put("level-type=flat\nlevel-seed=hello world\n");
    app::PropertiesFile file(at.file());
    auto c = file.config();
    file.create_world(c);
    require(c.seed == 1794106052 && c.flat_type && c.flat_layers.size() == 3, "seed text and the default layers");
    (void)c.bundle();
    fs::create_directory(at.path / "world");
    std::ofstream(at.path / "world" / "manifest") << "circuit-world 2\n";
    auto saved = file.config();
    file.create_world(saved);
    require(saved.seed_source == app::Config::SeedSource::implicit && !saved.flat_type, "values come from the world");
    fs::remove_all(at.path / "world");
    at.put("");
    app::PropertiesFile normal(at.file());
    auto stock = normal.config();
    require(fails([&] { normal.create_world(stock); }), "a normal world needs its data instead of a silent replacement");
    auto chosen = app::parse_config("floor-y=-61\nseed=7\n", normal.config());
    normal.create_world(chosen);
    require(chosen.seed == 7 && chosen.explicit_floor && chosen.density_preset.empty(), "an explicit Circuit generator");
}

constexpr auto survival =
    "player-rules=survival\nentity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\n"
    "vanilla-server-jar=server.jar\nbiome-reports=generated/reports\n";

CIRCUIT_TEST("the built-in packs of the official file enable experiments in a new world only") {
    const Directory home;
    home.put("level-type=flat\ninitial-enabled-packs=vanilla, trade_rebalance,lab,redstone_experiments\ninitial-disabled-packs=\n");
    app::PropertiesFile file(home.file());
    auto c = file.config();
    const auto named = [&](std::string_view word) {
        return std::ranges::any_of(file.notes(), [&](const auto& note) { return note.contains(word); });
    };
    require(named("no built-in pack lab") && !named("trade_rebalance") && c.builtin_pack.empty(), "only the unknown pack is reported");
    file.create_world(c);
    require(c.builtin_pack == "trade_rebalance+redstone_experiments", "the packs in their order");
    auto chosen = file.config();
    chosen.set("builtin-pack", "minecart_improvements");
    file.create_world(chosen);
    require(chosen.builtin_pack == "minecart_improvements", "another file names the packs itself");
    auto saved = file.config();
    fs::create_directories(saved.world);
    std::ofstream(saved.world / "manifest") << "x";
    file.create_world(saved);
    require(saved.builtin_pack.empty(), "a saved world keeps its own");
}

CIRCUIT_TEST("choosing terrain keeps independent server properties for a new v15 world only") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Directory at;
        at.put("level-type=flat\nspawn-monsters=false\ngenerate-structures=false\n");
        app::PropertiesFile file(at.file());
        auto c = app::parse_config(std::string(survival) + "level-type=minecraft:amplified\n", file.config());
        c.version = version;
        file.create_world(c);
        c.apply_survival_defaults();
        require(c.density_preset == "minecraft:amplified" && c.spawn_monsters == false && c.generate_structures == false,
                "a terrain override keeps both switches");

        at.put("level-type=flat\nspawn-monsters=true\ndifficulty=peaceful\n");
        app::PropertiesFile flat(at.file());
        const auto config = [&] {
            auto world = app::parse_config("player-rules=v15\nentity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\n", flat.config());
            world.version = version;
            return world;
        };
        auto explicit_choice = config();
        explicit_choice.set("spawn-monsters", "false");
        flat.create_world(explicit_choice);
        require(explicit_choice.spawn_monsters == false, "an explicit Circuit setting wins");
        auto fresh = config();
        flat.create_world(fresh);
        {
            app::World world(fresh, app::World::Open::play);
            require(world.engine().dump().spawn_monsters, "peaceful keeps the choice for later difficulties");
        }
        auto saved = config();
        flat.create_world(saved);
        require(!saved.spawn_monsters && !saved.generate_structures, "the checkpoint supplies both choices on restart");
    }
}

CIRCUIT_TEST("a survival bonus chest disables the structure default but leaves explicit choices alone") {
    const Directory at;
    const auto with_chest = [&](std::string_view text) {
        at.put(text);
        app::PropertiesFile file(at.file());
        auto c = app::parse_config(survival, file.config());
        file.create_world(c);
        c.bonus_chest = true;
        c.apply_survival_defaults();
        return c;
    };
    const auto implicit = with_chest("");
    require(implicit.generate_structures == false && implicit.bundle().rules->id == contracts::portal_rules,
            "a missing property leaves the choice to survival");
    const auto both = with_chest("generate-structures=true\n");
    require(both.generate_structures == true && fails([&] { (void)both.bundle(); }), "two explicit requests conflict");
}

CIRCUIT_TEST("survival defaults use v15 and preserve explicit properties in either order") {
    const Directory at;
    auto c = app::parse_config(survival);
    c.world = at.path / "world";
    require(c.bundle().rules->id == contracts::portal_rules && c.player_rules && c.use_v15 && !c.game_mode,
            "the existing persistent survival rules");
    require(c.density_preset.empty() && !c.spawn_monsters && !c.passive_spawning && !c.spawn_water_ambient &&
            !c.generate_structures, "on recovery the saved generator and populations win");
    c.apply_survival_defaults();
    require(c.density_preset == "minecraft:normal" && c.generate_structures == true && c.spawn_monsters == true &&
            c.passive_spawning == true && c.spawn_water_ambient == true, "a new world gets the built-in generator and populations");

    at.put("level-type=amplified\nspawn-monsters=false\ngenerate-structures=false\nlevel-seed=27\n");
    app::PropertiesFile file(at.file());
    c = app::parse_config("spawn-water-ambient=false\n" + std::string(survival) +
                          "experimental-passive-spawning=false\n", file.config());
    file.create_world(c);
    c.apply_survival_defaults();
    require(c.bundle().rules->id == contracts::portal_rules && c.density_preset == "minecraft:amplified" &&
            c.seed == 27 && c.generate_structures == false && c.spawn_monsters == false &&
            c.spawn_water_ambient == false && c.passive_spawning == false, "both files override the preset");
    c = app::parse_config(survival, file.config());
    c.set("player-rules", "v15");
    c.apply_survival_defaults();
    require(c.use_v15 && c.density_preset.empty() && !c.spawn_monsters, "a command line override cancels the shortcut");
}

CIRCUIT_TEST("survival startup names missing inputs before writing any world files") {
    const Directory at;
    const auto rejected = [&](const app::Config& config, std::string_view wanted) {
        std::string error;
        try { (void)app::World::open(config, app::World::Open::prepare); }
        catch (const std::exception& e) { error = e.what(); }
        require(error.contains(wanted) && fs::is_empty(at.path), std::format("expected {} in '{}', empty world", wanted, error));
    };
    auto c = app::parse_config(survival);
    rejected(c, "world-directory");
    c.world = at.path;
    auto missing = c;
    missing.entity_namespace.reset();
    rejected(missing, "entity-namespace");
    missing = c;
    missing.packs.vanilla_jar.clear();
    rejected(missing, "vanilla-server-jar");
    missing = c;
    missing.packs.biome_reports.clear();
    rejected(missing, "biome-reports");
    missing = c;
    missing.set("floor-y", "-61");
    rejected(missing, "floor-y");
    c.packs.vanilla_jar = at.path / "absent.jar";
    rejected(c, "absent.jar");
    const auto* jar = official_jar("CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return;
    c.packs.vanilla_jar = jar;
    c.packs.biome_reports = at.path / "absent-reports";
    rejected(c, "absent-reports");
    c.packs.packs.push_back(at.path / "absent-pack");
    rejected(c, "absent-pack");
}
} // namespace
} // namespace circuit::test
