// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/config.hpp"
#include "../../src/server/registries.hpp"
#include "../support/check.hpp"

namespace {
using namespace circuit;
using test::require;

const std::string type = "level-type=minecraft:flat\n";
const std::string grass =
    R"({"biome":"minecraft:plains","lakes":false,"features":false,"structure_overrides":[],)"
    R"("layers":[{"block":"minecraft:bedrock","height":1},{"block":"minecraft:dirt","height":2},)"
    R"({"block":"minecraft:grass_block","height":1}]})";
const std::string gap =
    R"({ "layers" : [{"height":1,"block":"minecraft:bedrock"},{"height":13,"block":"minecraft:stone"},)"
    R"({"height":3,"block":"minecraft:air"},{"block":"minecraft:sandstone","height":2},)"
    R"({"block":"minecraft:glass","height":1}], "features": false, "structure_overrides": [],)"
    R"("lakes":false, "biome":"minecraft:plains" })";

std::string generator(const std::string& json) { return "generator-settings=" + json + "\n"; }

void reject(const std::string& input) {
    try {
        (void)app::parse_config(input).bundle();
    } catch (const std::invalid_argument&) {
        return;
    }
    require(false, input);
}

CIRCUIT_TEST("server config selects explicit flat layers after reading all version and generator options") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto release = std::string("game-version=") + version + "\n";
        const auto old = app::parse_config(release);
        const auto floor = app::parse_config(release + "floor-y=-61\n");
        require(!old.explicit_floor && !old.flat_type && old.flat_layers.empty() && floor.explicit_floor &&
                !floor.flat_type && floor.flat_layers.empty() && floor.floor_y == old.floor_y, "opt-in only");
        const auto a = app::parse_config(release + type + generator(grass));
        const auto b = app::parse_config(generator(gap) + type + release);
        require(a.flat_type && b.flat_type && !a.explicit_floor && !b.explicit_floor &&
                a.bundle().protocol == old.bundle().protocol && b.bundle().protocol == old.bundle().protocol,
                "the final game version selects the registry");
        require(a.flat_layers == gameplay::FlatLayers{{"minecraft:bedrock", 1}, {"minecraft:dirt", 2},
                                                       {"minecraft:grass_block", 1}}, "grass surface");
        require(b.flat_layers == gameplay::FlatLayers{{"minecraft:bedrock", 1}, {"minecraft:stone", 13},
                {"minecraft:air", 3}, {"minecraft:sandstone", 2}, {"minecraft:glass", 1}}, "gap spans sections");
    }
}

CIRCUIT_TEST("server config validates registered layer families even below the surface") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto terrain = [&](const std::string& name) {
            auto json = grass;
            json.replace(json.find("minecraft:dirt"), std::string_view("minecraft:dirt").size(), name);
            return std::string("game-version=") + id + "\n" + type + generator(json);
        };
        for (const auto* name : {"minecraft:amethyst_block", "minecraft:waxed_cut_copper", "minecraft:dead_horn_coral_block",
                                 "minecraft:yellow_wool", "minecraft:polished_tuff", "minecraft:iron_block"}) {
            const auto config = app::parse_config(terrain(name));
            require(config.bundle().id == id && config.flat_layers.at(1) == gameplay::FlatLayer{name, 2}, "keep name and height");
        }
        for (const auto* name : {"amethyst_block", "minecraft:cut_copper", "minecraft:horn_coral_block", "minecraft:sand"})
            reject(terrain(name));
    }
}

CIRCUIT_TEST("the final release validates each fixed biome name independently of the flat layer order") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto release = std::string("game-version=") + game + "\n";
        const auto cfg = app::parse_config(release);
        const auto* tables = server::synced_registries(cfg.bundle().schema.registries);
        require(tables && cfg.flat_biome == "minecraft:plains", "legacy biome");
        std::size_t count = 0;
        for (const auto& table : *tables) {
            if (table.registry != "minecraft:worldgen/biome") continue;
            for (auto name : table.entries) {
                auto json = grass;
                json.replace(json.find("minecraft:plains"), 16, name);
                const auto settings = app::parse_config(generator(json) + release + type);
                require(settings.flat_biome == name && settings.bundle().id == game, "explicit release biome");
                ++count;
            }
        }
        require(count == 65, "every standard biome");
        auto legacy = cfg;
        legacy.flat_biome = "minecraft:desert";
        bool rejected = false;
        try { (void)legacy.bundle(); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "no alternate biome for a single floor");
    }
}

CIRCUIT_TEST("server config bounds generator settings while allowing escaped JSON strings") {
    auto json = grass;
    json.replace(json.find("height"), 6, R"(h\u0065ight)");
    json.replace(json.find("minecraft:bedrock"), 17, R"(minecraft:bedro\u0063k)");
    json.resize(128 * 1024, ' ');
    const auto settings = app::parse_config(type + generator(json));
    require(settings.flat_layers == app::parse_config(type + generator(grass)).flat_layers &&
            settings.bundle().protocol == 772, "valid escapes and inclusive input limit");
    reject(type + generator(json + " "));
    reject(type + generator(R"({"layers":[[[[null]]]]})"));
}

CIRCUIT_TEST("built-in noise selection requires v15, the vanilla pack and both biome reports") {
    const std::string player = "entity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\nplayer-rules=v15\n";
    const std::string jar = "vanilla-server-jar=worldgen.jar\n";
    const std::string reports = "biome-reports=generated/reports\n";
    for (auto name : {"minecraft:normal", "minecraft:large_biomes", "minecraft:amplified"}) {
        const auto selection = std::string("level-type=") + name + '\n';
        const auto settings = selection + player + jar + reports;
        for (auto game : {"java-1.21.4", "java-1.21.8"}) {
            auto config = app::parse_config(settings + "generate-structures=false\n");
            config.version = game;
            require(config.bundle().rules->id == contracts::portal_rules && config.density_preset == name &&
                    config.preset_source(name), "explicit type and resources are bound at selection");
        }
        reject(selection + player + jar);
        reject(selection + player + reports);
        reject(selection + jar + reports);
        const auto layered = app::parse_config(settings + "data-pack=local\ndata-pack=other\ngenerate-structures=true\n");
        require(layered.bundle().rules->id == contracts::portal_rules && layered.preset_source(name) &&
                layered.packs.packs.size() == 2, "external packs lie above the built-in archive");
        reject(settings + "floor-y=5\n");
        for (const std::string flag : {"", "trade_rebalance", "redstone_experiments", "minecart_improvements"}) {
            const auto choice = flag.empty() ? settings : settings + "builtin-pack=" + flag + "\n";
            auto c = app::parse_config(choice + "generate-structures=true\n");
            require(c.bundle().rules->id == contracts::portal_rules && c.preset_source(name) && c.generate_structures == true,
                    "built-in structures use the selected original archive");
            if (flag.empty()) continue;
            c = app::parse_config(choice + "data-pack=local\n");
            require(c.builtin_pack == flag && c.packs.packs.size() == 1, "external packs lie above a built-in one");
            reject(choice + "builtin-pack=" + flag + "\n");
            reject(choice + "builtin-pack=\n");
        }
        require(app::parse_config(settings + "builtin-pack=trade_rebalance\nbuiltin-pack=minecart_improvements\n").builtin_pack ==
                "trade_rebalance+minecart_improvements", "several built-in packs in order");
        reject(settings + "builtin-pack=other\n");
        reject(settings + generator(grass));
    }
    reject("level-type=minecraft:overworld\n" + player + jar + reports);
}

CIRCUIT_TEST("server config rejects ambiguous terrain and unsupported generator options") {
    const auto settings = generator(grass);
    reject(type);
    reject(settings);
    reject("level-type=flat\n" + settings);
    reject("level-type=minecraft:normal\n" + settings);
    reject(type + settings + "floor-y=-61\n");
    reject("floor-y=0\n" + settings + type);
    reject(type + type + settings);
    reject(type + settings + generator(gap));
    for (auto json : {"null", "{}", "[]", "{", "false", "1"}) reject(type + generator(json));
    reject(type + generator(grass + " true"));
    const auto invalid = [](std::string_view find, std::string_view replacement) {
        auto json = grass;
        json.replace(json.find(find), find.size(), replacement);
        reject(type + generator(json));
    };
    invalid(R"("lakes":false,)", "");
    invalid(R"("lakes":false)", R"("lakes":0)");
    invalid(R"("lakes":false)", R"("lakes":true)");
    invalid(R"("features":false)", R"("features":"false")");
    invalid(R"("features":false)", R"("features":true)");
    invalid(R"("features":false)", R"("features":false,"features":true)");
    invalid("features", "lakes");
    for (const auto* name : {"", "desert", "minecraft:Desert", "minecraft:absent", "custom:desert", "minecraft:desert "})
        invalid("minecraft:plains", name);
    invalid(R"("minecraft:plains")", "null");
    invalid("[]", "null");
    invalid("[]", R"(["minecraft:villages"])");
    invalid("structure_overrides", "structures");
    invalid("{", R"({"extra":false,)");
    invalid("layers", "other");
    invalid(R"("height":1)", R"("height":1,"extra":false)");
    invalid(R"("height":1)", R"("height":1,"height":2)");
    invalid(R"("height":1)", R"("block":"minecraft:stone")");
    invalid(R"("minecraft:bedrock")", "false");
}

CIRCUIT_TEST("empty void settings keep optional structures separate from a positive layer of the same biome") {
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto release = std::string("game-version=") + id + "\n";
        for (const bool explicit_list : {false, true}) {
            const auto preset = std::string(R"({"biome":"minecraft:the_void","lakes":false,"features":false,)") +
                (explicit_list ? R"("structure_overrides":[],)" : "") + R"("layers":[]})";
            const auto source = generator(preset) + type + release;
            const auto c = app::parse_config(source);
            require(c.bundle().id == id && c.flat_type && c.flat_layers.empty() && c.flat_biome == "minecraft:the_void" &&
                    c.void_preset == gameplay::VoidPreset{explicit_list}, "explicitly empty generator");
            reject(source + "floor-y=-61\n");
            reject(source + generator(grass));
            reject(source + generator(preset));
            reject(generator(preset) + release);
            reject(type + generator(grass) + generator(preset));
            const auto invalid = [&](std::string_view old, std::string_view value) {
                auto changed = preset;
                changed.replace(changed.find(old), old.size(), value);
                reject(type + generator(changed) + release);
            };
            invalid("minecraft:the_void", "minecraft:plains");
            invalid("minecraft:the_void", "minecraft:desert");
            invalid(R"("lakes":false,)", "");
            auto platform = preset;
            platform.replace(platform.find(R"("features":false)"), 16, R"("features":true)");
            const auto with_feature = app::parse_config(type + generator(platform) + release);
            require(with_feature.bundle().id == id && with_feature.void_preset == gameplay::VoidPreset{explicit_list, true},
                    "features enable the start platform for empty layers");
            platform.insert(platform.rfind(']'), R"({"height":1,"block":"minecraft:stone"})");
            reject(type + generator(platform) + release);
            invalid(R"("features":false)", R"("features":1)");
            invalid(R"("features":false)", R"("features":"true")");
            invalid(R"("layers":[])", R"("layers":null)");
            invalid(R"("layers":[])", R"("layers":[],"layers":[])");
            invalid(R"("layers":[])", R"("layers":[],"other":[])");
            if (explicit_list) {
                invalid(R"("structure_overrides":[])", R"("structure_overrides":null)");
                invalid(R"("structure_overrides":[])", R"("structure_overrides":["minecraft:villages"])");
            }
            auto layered = preset;
            layered.insert(layered.rfind(']'), R"({"height":1,"block":"minecraft:stone"})");
            if (explicit_list) {
                const auto b = app::parse_config(type + generator(layered) + release);
                require(!b.void_preset && b.flat_biome == c.flat_biome && b.flat_layers.size() == 1,
                        "the biome alone does not erase the floor");
            } else reject(type + generator(layered) + release);
        }
    }
}

CIRCUIT_TEST("server config validates flat layer heights, names and spawn clearance for both versions") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto input = [&](const std::string& layers) {
            auto json = grass;
            const auto at = json.rfind('[') + 1;
            json.replace(at, json.rfind(']') - at, layers);
            return type + generator(json) + "game-version=" + version + "\n";
        };
        reject(input(""));
        reject(input("null"));
        reject(input("{}"));
        const auto stone = [](const std::string& height) { return R"({"block":"minecraft:stone","height":)" + height + "}"; };
        for (auto height : {"0", "-1", "1.2", "1.0000000000000000001", "1e2", "2147483648", "1e999",
                            "true", "null", R"("1")", "[]", "{}"})
            reject(input(stone(height)));
        for (auto block : {"stone", "minecraft:air", "minecraft:water", "minecraft:chest", "minecraft:grass_block[snowy=true]"})
            reject(input(std::string(R"({"height":1,"block":")") + block + R"("})"));
        const auto max = app::parse_config(input(stone("1"))).bundle().world.height - 2;
        (void)app::parse_config(input(stone(std::to_string(max)))).bundle();
        auto rows = stone("1");
        for (int i = 1; i < max; ++i) rows += "," + stone("1");
        const auto repeated = app::parse_config(input(rows));
        require(repeated.flat_layers.size() == static_cast<std::size_t>(max), "one layer per row");
        (void)repeated.bundle();
        reject(input(rows + "," + stone("1")));
        reject(input(stone(std::to_string(max)) + "," + stone("1")));
    }
}
} // namespace
