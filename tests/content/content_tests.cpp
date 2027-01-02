// SPDX-License-Identifier: AGPL-3.0-only
// Content data that does not need a running server: the data compilers that
// turn the official jar and data packs into GameData, the synchronized
// registries, the block palette of both protocols and the login cryptography.
// Moved from server_tests when the server was removed for the restructuring.
#include "../oracle/fixture_executor.hpp"
#include "../support/check.hpp"
#include "../support/engine_run.hpp"
#include "../support/fixture_parts.hpp"
#include "../../src/server/registries.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/world_codec.hpp"
#include <circuit/auth/crypto.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/fixture_runner.hpp>
#include <circuit/evidence/trace_format.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/loot.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/recipes.hpp>
#include <circuit/gameplay/survival.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/server/data_report.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

using namespace circuit;
using namespace circuit::test;
using protocol::Writer;

namespace {
// Check both branches on the complete pack, independently of recipe IDs.
void check_displays(const server::RecipeBook& book, int protocol) {
    using Kind = server::SlotDisplay::Kind;
    std::size_t remainders{}, trims{};
    const auto visit = [&](auto&& self, const server::SlotDisplay& slot) -> void {
        if (slot.kind == Kind::with_remainder) {
            require(slot.parts.size() == 2 && slot.parts[0].kind == Kind::item && slot.parts[1].kind == Kind::item_stack,
                    "a remainder display starts with the ingredient and ends with its returned stack");
            const auto expected = gameplay::recipes::remainder(slot.parts[0].item);
            require(!expected.empty() && expected == slot.parts[1].stack, "the displayed stack is the one left in the grid");
            ++remainders;
        }
        for (const auto& child : slot.parts) self(self, child);
    };
    for (const auto& recipe : book.recipes) {
        const auto& display = recipe.display;
        for (const auto& slot : display.slots) visit(visit, slot);
        if (display.result.kind != Kind::smithing_trim) continue;
        const auto& result = display.result;
        require(display.kind == server::RecipeDisplay::Kind::smithing && display.slots.size() == 3, "three smithing inputs");
        require(result.parts.size() == (protocol == 769 ? 3u : 2u) && (result.pattern < 0) == (protocol == 769),
                "a trim has a template display on 769 and a pattern ID on 772");
        for (std::size_t i = 0; i < result.parts.size(); ++i) {
            const auto& source = display.slots[(i + 1) % 3];
            const auto& part = result.parts[i];
            require(part.kind == source.kind && part.tag == source.tag && part.parts.size() == source.parts.size(),
                    "trim preview order is base, material and any template");
        }
        ++trims;
    }
    require(remainders == 8 && trims == 18, "returning ingredients and smithing trim displays in the built-in pack");
}

std::filesystem::path temporary_directory() {
    std::string templ = (std::filesystem::temp_directory_path() / "circuit-content-XXXXXX").string();
    require(::mkdtemp(templ.data()) != nullptr, "temporary directory");
    return templ;
}
} // namespace

int main() {
    Suite suite("content_tests");

    suite.run("protocol encryption primitives", [] {
        const auto digest = [](std::string_view s) {
            return auth::minecraft_hex_digest(std::as_bytes(std::span(s.data(), s.size())));
        };
        // Documented examples (minecraft.wiki "Java Edition protocol/Encryption").
        require(digest("Notch") == "4ed1f46bbe04bc756bcb17c0c7ce3e4632f06a48", "positive digest");
        require(digest("jeb_") == "-7c9d5b0044c130109a5d7b5fb5c317c02b4e28c1", "negative digest");
        require(digest("simon") == "88e16a1019277b15d58faf0541e11910eb756f6", "leading zero dropped");
        const auto keys = auth::RsaKeyPair::generate();
        require(keys.public_der().size() > 100 && keys.public_der().size() < 200, "1024-bit SubjectPublicKeyInfo");
        const auto secret = auth::random_bytes(16);
        const auto sealed = auth::rsa_encrypt(keys.public_der(), secret);
        require(sealed && sealed->size() == 128 && keys.decrypt(*sealed).value() == secret, "RSA round trip");
        // OpenSSL rejects bad padding implicitly: garbage yields unrelated bytes,
        // never the secret, so the verify-token comparison refuses it.
        const auto garbage = keys.decrypt(auth::random_bytes(128));
        require(!garbage || *garbage != secret, "garbage does not yield the secret");
        // CFB8 is a stream cipher: chunking does not change the output.
        auto plain = auth::random_bytes(100);
        auto whole = plain, pieces = plain;
        auth::Cfb8 a(secret, auth::Cfb8::Direction::encrypt), b(secret, auth::Cfb8::Direction::encrypt);
        a.apply(whole);
        b.apply(std::span(pieces).first(7));
        b.apply(std::span(pieces).subspan(7));
        require(whole == pieces && whole != plain, "continuous stream");
        auth::Cfb8 d(secret, auth::Cfb8::Direction::decrypt);
        d.apply(whole);
        require(whole == plain, "decrypts");
    });

    suite.run("synchronized registries and game rules match the official servers", [] {
        // The tables are compiled from public lists; the official servers'
        // configuration and command trees (tests/fixtures/registries) check them.
        for (const auto* id : {"java-1.21.8", "java-1.21.4"}) {
            const auto& bundle = **contracts::BundleRegistry::find(id);
            std::map<std::string, std::vector<std::string>> observed;
            std::set<std::string> rules;
            std::ifstream in(std::format("{}/tests/fixtures/registries/{}.txt", CIRCUIT_SOURCE_DIR, id));
            for (std::string line; std::getline(in, line);) {
                std::istringstream words(line);
                std::string kind, name, entry;
                words >> kind;
                if (kind == "registry") {
                    words >> name;
                    auto& entries = observed[name];
                    while (words >> entry) entries.push_back(entry);
                } else if (kind == "game_rules") {
                    while (words >> entry) rules.insert(entry);
                }
            }
            require(!observed.empty() && !rules.empty(), "observations read");
            const auto* registries = server::synced_registries(bundle.schema.registries);
            std::set<std::string> sent;
            for (const auto& r : *registries) {
                const auto found = observed.find(std::string(r.registry));
                require(found != observed.end() && std::ranges::equal(r.entries, found->second),
                        std::format("{}: {} has the observed IDs in order", id, r.registry));
                sent.insert(std::string(r.registry));
            }
            // These registries require resources from data packs.
            std::set<std::string> missing;
            for (const auto& [name, entries] : observed)
                if (!sent.contains(name)) missing.insert(name);
            const std::set<std::string> expected_missing = std::string_view(id) == "java-1.21.8"
                ? std::set<std::string>{"minecraft:dialog", "minecraft:enchantment", "minecraft:test_environment", "minecraft:test_instance"}
                : std::set<std::string>{"minecraft:enchantment"};
            require(missing == expected_missing, std::format("{}: {} registries not sent", id, missing.size()));
            require(server::registry_index(*registries, "minecraft:worldgen/biome", "minecraft:plains") == 40,
                    "the standard biome registry need not start with plains");
            std::set<std::string> names;
            for (const auto& r : bundle.schema.game_rules)
                if (!r.experimental) names.insert(std::string(r.name));
            require(names == rules, std::format("{}: {} game rules, {} observed", id, names.size(), rules.size()));
        }
    });

    suite.run("every block state of both protocols has a palette entry", [] {
        // (Every state's collision boxes: evidence_tests, against the official servers.)
        for (const auto& [protocol, version] : {std::pair{772, "1.21.8"}, std::pair{769, "1.21.4"}}) {
            const auto& tables = *protocol::ContentTables::for_protocol(protocol);
            const auto& mapping = *evidence::ContentMapping::for_game_version(version);
            const server::BlockPalette palette(tables, mapping);
            for (std::int32_t id = 0; id < tables.state_count(); ++id) {
                const auto s = palette.reference(id);
                require(s && palette.wire(*s) == id, std::format("{}: state {} maps both ways", version, id));
                require(mapping.block(*tables.notation(id)) == *s, std::format("{}: state {} is {}", version, id, *tables.notation(id)));
            }
        }
    });


    // A data pack directory: the 42 enchantments, a block tag that makes dirt
    // need an iron pickaxe, and an enchantment tag.
    const auto make_pack = [](const std::filesystem::path& root, std::string_view extra_tag) {
        const auto file = [&](const std::filesystem::path& rel, std::string_view text) {
            std::filesystem::create_directories((root / rel).parent_path());
            std::ofstream(root / rel) << text;
        };
        file("pack.mcmeta", R"({"pack": {"pack_format": 81, "description": "test"}})");
        for (const auto e : server::enchantment_registry().entries)
            file(std::format("data/minecraft/enchantment/{}.json", e.substr(10)), "{}");
        file("data/minecraft/tags/block/mineable/pickaxe.json", R"({"values": ["minecraft:dirt"]})");
        file("data/minecraft/tags/block/needs_iron_tool.json", R"({"values": ["minecraft:dirt"]})");
        file("data/minecraft/tags/enchantment/sharp.json", std::format(R"({{"values": ["minecraft:sharpness"{}]}})", extra_tag));
    };

    suite.run("data packs give registries, tags, tools and components", [&] {
        const auto dir = temporary_directory();
        make_pack(dir / "pack", "");
        const auto& bundle = **contracts::BundleRegistry::find("java-1.21.8");
        const auto d = server::load_server_data(bundle, {{}, {dir / "pack"}});
        require(d.has_value(), d ? "" : d.error());
        require(std::ranges::any_of(d->registries, [](const auto& r) { return r.registry == "minecraft:enchantment"; }),
                "enchantments are synchronized with their tags");
        const auto& content = *protocol::ContentTables::for_protocol(772);
        const auto find_tag = [&](std::string_view registry, std::string_view name) -> std::vector<std::int32_t> {
            for (const auto& r : d->tags)
                if (r.registry == registry)
                    for (const auto& [n, ids] : r.tags)
                        if (n == name) return ids;
            return {-1};
        };
        require(find_tag("minecraft:block", "minecraft:mineable/pickaxe") == std::vector<std::int32_t>{*content.block_id("minecraft:dirt")},
                "block tags by block id");
        const auto sharpness = server::registry_index(d->registries, "minecraft:enchantment", "minecraft:sharpness");
        require(find_tag("minecraft:enchantment", "minecraft:sharp") == std::vector<std::int32_t>{*sharpness}, "enchantment tags by id");
        // Enchantments are accepted only with the data.
        const auto& codec = *protocol::ComponentCodec::for_protocol(772);
        Writer w;
        w.varint(1).varint(0).varint(*codec.type_id("enchantments")).varint(1).varint(*sharpness).varint(5);
        protocol::Reader with(w.bytes()), without(w.bytes());
        require(codec.read(with, d->components).has_value() && !codec.read(without, server::component_context(bundle)).has_value(),
                "enchantment components");
        // Dirt now needs an iron pickaxe for its drops.
        const auto dirt = gameplay::registry::find_block("1.21.8", "minecraft:dirt").value();
        const auto& tool = d->game->block_tools.at(dirt);
        require(tool.tool == gameplay::registry::Tool::pickaxe && tool.tier == 3, "tool and tier from the tags");
        const auto dirt_state = *evidence::ContentMapping::for_game_version("1.21.8")->block("minecraft:dirt");
        const contracts::ItemStack iron{gameplay::items::iron_pickaxe, 1}, stone{gameplay::items::stone_pickaxe, 1};
        require(gameplay::harvests(dirt_state, iron, d->game.get()) && !gameplay::harvests(dirt_state, stone, d->game.get()) &&
                    gameplay::harvests(dirt_state, stone),
                "harvesting follows the data");
        // The enchantments are those of the packs, also without one of vanilla.
        std::filesystem::remove(dir / "pack/data/minecraft/enchantment/mending.json");
        const auto fewer = server::load_server_data(bundle, {{}, {dir / "pack"}});
        require(fewer && !server::registry_index(fewer->registries, "minecraft:enchantment", "minecraft:mending"),
                fewer ? "an enchantment that no pack holds" : fewer.error());
        std::filesystem::remove_all(dir);
    });

    suite.run("configuration tags follow declarations, references and versioned static IDs", [] {
        const auto root = temporary_directory();
        const auto file = [&](const std::filesystem::path& rel, std::string_view text) {
            std::filesystem::create_directories((root / rel).parent_path());
            std::ofstream(root / rel) << text;
        };
        for (auto pack : {"base", "top"})
            file(std::filesystem::path(pack) / "pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})");
        file("base/data/a/tags/cat_variant/cats.json", R"({"values":["tabby","all_black"]})");
        file("base/data/a/tags/game_event/near.json", R"({"values":["drink","step","drink"]})");
        file("base/data/a/tags/game_event/seen.json", R"({"values":["eat"]})");
        file("top/data/a/tags/game_event/seen.json",
             R"({"replace":true,"values":["swim","#a:near","step","block_activate",{"id":"a:missing","required":false}]})");
        file("base/data/a/tags/point_of_interest_type/poi.json",
             R"({"values":["lightning_rod",{"id":"test_instance","required":false},"armorer"]})");
        for (auto id : {"java-1.21.4", "java-1.21.8"}) {
            const auto& bundle = **contracts::BundleRegistry::find(id);
            const auto data = server::load_server_data(bundle, {{}, {root / "base", root / "top"}});
            require(data.has_value(), data ? "" : data.error());
            const bool old = bundle.protocol == 769;
            require(data->registries.size() == (old ? 11 : 17), "tag-only packs add no named registries");
            std::map<std::string, std::vector<std::int32_t>> actual;
            for (const auto& group : data->tags)
                for (const auto& [name, entries] : group.tags)
                    actual[group.registry + "/" + name] = entries;
            require(actual.at("minecraft:cat_variant/a:cats") == (old ? std::vector{0, 10} : std::vector{9, 0}),
                    "cat variants change from static to synchronized");
            require(actual.at("minecraft:point_of_interest_type/a:poi") == (old ? std::vector{19, 0} : std::vector{20, 19, 0}),
                    "test instance is a point of interest only on the newer version");
            require(actual.at("minecraft:game_event/a:seen") == std::vector{42, 11, 41, 0},
                    "replace, first occurrence after expansion and optional missing ID");
        }
        std::filesystem::remove_all(root);
    });

    suite.run("configuration tag and registry filters cannot advertise missing or rewritten core resources", [] {
        const auto* jar = official_jar("CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) return;
        const auto& bundle = **contracts::BundleRegistry::find("java-1.21.8");
        const auto root = temporary_directory();
        std::filesystem::create_directories(root / "data/minecraft/dialog");
        std::ofstream(root / "pack.mcmeta") << R"({"pack":{"pack_format":81},
            "filter":{"block":[{"namespace":"minecraft","path":"^dialog/custom_options[.]json$"},
                               {"namespace":"minecraft","path":"^tags/dialog/"},
                               {"namespace":"minecraft","path":"^test_instance/"}]}})";
        const auto filtered = server::load_server_data(bundle, {jar, {root}});
        require(filtered.has_value(), filtered ? "" : filtered.error());
        require(!server::registry_index(filtered->registries, "minecraft:test_instance", "minecraft:always_pass")
                && !server::registry_index(filtered->registries, "minecraft:dialog", "minecraft:custom_options")
                && server::registry_index(filtered->registries, "minecraft:dialog", "minecraft:quick_actions") == 0
                && std::ranges::none_of(filtered->tags, [](const auto& group) { return group.registry == "minecraft:dialog"; }),
                "the effective resource stack decides the transmitted registries, IDs and tags");
        std::ofstream(root / "data/minecraft/dialog/custom_options.json") << "{}";
        const auto changed = server::load_server_data(bundle, {jar, {root}});
        require(!changed && changed.error().contains("custom_options"), "a modified definition cannot use the client's core entry");
        std::filesystem::remove(root / "data/minecraft/dialog/custom_options.json");
        std::ofstream(root / "data/minecraft/dialog/new_dialog.json") << "{}";
        const auto added = server::load_server_data(bundle, {{}, {root}});
        require(!added && added.error().contains("new_dialog"), "malformed new dialogs cannot be sent by name or with data");
        std::filesystem::remove_all(root);
    });

    suite.run("format overlays drive both tool checks and synchronized block tags", [&] {
        const auto root = temporary_directory();
        make_pack(root, "");
        std::ofstream(root / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81]},
            "overlays":{"entries":[{"formats":81,"directory":"newer"}]}})";
        const auto tags = std::filesystem::path("data/minecraft/tags/block");
        std::ofstream(root / tags / "mineable/pickaxe.json") << R"({"values":["dirt","sand"]})";
        std::filesystem::create_directories(root / "newer" / tags);
        std::ofstream(root / "newer" / tags / "needs_iron_tool.json") << R"({"values":["sand"]})";
        for (auto id : {"java-1.21.4", "java-1.21.8"}) {
            const auto& bundle = **contracts::BundleRegistry::find(id);
            const auto data = server::load_server_data(bundle, {{}, {root}});
            require(data.has_value(), data ? "" : data.error());
            const auto& content = *protocol::ContentTables::for_protocol(bundle.protocol);
            const auto* mapping = evidence::ContentMapping::for_game_version(bundle.game_version);
            const std::string_view needs_iron = bundle.game_version == "1.21.4" ? "minecraft:dirt" : "minecraft:sand";
            std::vector<std::int32_t> synced;
            for (const auto& r : data->tags)
                if (r.registry == "minecraft:block")
                    for (const auto& [tag, ids] : r.tags)
                        if (tag == "minecraft:needs_iron_tool") synced = ids;
            require(synced == std::vector{*content.block_id(needs_iron)}, "only the selected layer's block ID is synchronized");
            for (auto name : {"minecraft:dirt", "minecraft:sand"}) {
                const auto state = *mapping->block(name);
                require(gameplay::harvests(state, {gameplay::items::iron_pickaxe, 1}, data->game.get()), "iron harvests both");
                require(gameplay::harvests(state, {gameplay::items::stone_pickaxe, 1}, data->game.get()) == (name != needs_iron),
                        "the selected tag controls the tool tier");
            }
        }
        std::filesystem::remove_all(root);
    });

    suite.run("recipes of several namespaces in the official order: by path, then namespace", [&] {
        const auto dir = temporary_directory();
        make_pack(dir / "pack", "");
        const auto recipe = [&](std::string_view id, std::string_view json) {
            const auto colon = id.find(':');
            const auto rel = std::filesystem::path("data") / id.substr(0, colon) / "recipe" / std::format("{}.json", id.substr(colon + 1));
            std::filesystem::create_directories((dir / "pack" / rel).parent_path());
            std::ofstream(dir / "pack" / rel) << json;
        };
        // The test pack of client/ns_crafting and client/ns_book, with two special recipes.
        const auto shapeless = [](std::string_view a, std::string_view b, std::string_view result) {
            return std::format(R"({{"type": "minecraft:crafting_shapeless", "ingredients": ["minecraft:{}", "minecraft:{}"], "result": {{"id": "minecraft:{}"}}}})",
                               a, b, result);
        };
        const auto smelt = [](std::string_view result) {
            return std::format(R"({{"type": "minecraft:smelting", "ingredient": "minecraft:dirt", "result": {{"id": "minecraft:{}"}}, "cookingtime": 40}})", result);
        };
        recipe("aaa:zzz_mix", shapeless("stick", "dirt", "oak_planks"));
        recipe("zzz:aaa_mix", shapeless("stick", "dirt", "cobblestone"));
        recipe("bbb:same_mix", shapeless("stick", "cobblestone", "birch_log"));
        recipe("aaa:same_mix", shapeless("stick", "cobblestone", "oak_log"));
        recipe("example:rocket", shapeless("paper", "gunpowder", "stick"));
        recipe("test:a_rocket", R"({"type": "minecraft:crafting_shapeless", "ingredients": ["minecraft:paper", "minecraft:gunpowder", "minecraft:gunpowder"], "result": {"id": "minecraft:bone"}})");
        recipe("aaa:zzz_smelt", smelt("oak_planks"));
        recipe("zzz:aaa_smelt", smelt("cobblestone"));
        recipe("minecraft:firework_rocket", R"({"type": "minecraft:crafting_special_firework_rocket"})");
        recipe("aaa:repair", R"({"type": "minecraft:crafting_special_repairitem"})");
        const auto& bundle = **contracts::BundleRegistry::find("java-1.21.8");
        const auto d = server::load_server_data(bundle, {{}, {dir / "pack"}});
        require(d.has_value() && d->recipe_book, d ? "" : d.error());
        const auto ids = [](const auto& list) {
            std::vector<std::string> out;
            for (const auto& r : list) out.push_back(r.id);
            return out;
        };
        require(ids(d->game->crafting) == std::vector<std::string>{"test:a_rocket", "zzz:aaa_mix", "example:rocket", "aaa:same_mix", "bbb:same_mix", "aaa:zzz_mix"},
                "crafting recipes by path, then namespace");
        require(ids(d->game->cooking) == std::vector<std::string>{"zzz:aaa_smelt", "aaa:zzz_smelt"}, "cooking recipes too");
        require(ids(d->game->special) == std::vector<std::string>{"minecraft:firework_rocket", "aaa:repair"}, "special recipes too");
        auto book = ids(d->recipe_book->recipes);
        std::erase_if(book, [](const std::string& id) { return id == "minecraft:firework_rocket" || id == "aaa:repair"; });
        require(book == std::vector<std::string>{"test:a_rocket", "zzz:aaa_mix", "zzz:aaa_smelt", "example:rocket", "aaa:same_mix", "bbb:same_mix", "aaa:zzz_mix", "aaa:zzz_smelt"},
                "the recipe book numbers them in that order (client/ns_book)");
        // The grids make the first in that order (client/ns_crafting).
        std::array<contracts::ItemStack, 4> grid{};
        grid[0] = {gameplay::items::stick, 1};
        grid[1] = {gameplay::items::dirt, 1};
        require(gameplay::crafted(*d->game, {2, 2, grid}) == contracts::ItemStack{gameplay::items::cobblestone, 1}, "zzz:aaa_mix before aaa:zzz_mix");
        grid[0] = {*gameplay::items::by_name("minecraft:paper"), 1};
        grid[1] = {*gameplay::items::by_name("minecraft:gunpowder"), 1};
        const auto rockets = gameplay::crafted(*d->game, {2, 2, grid});
        require(rockets.item == *gameplay::items::by_name("minecraft:firework_rocket") && rockets.count == 3, "minecraft:firework_rocket before example:rocket");
        grid[2] = grid[1];
        require(gameplay::crafted(*d->game, {2, 2, grid}) == contracts::ItemStack{*gameplay::items::by_name("minecraft:bone"), 1},
                "test:a_rocket before minecraft:firework_rocket");
        std::filesystem::remove_all(dir);
    });

    suite.run("data packs give block loot tables and recipes", [&] {
        const auto dir = temporary_directory();
        make_pack(dir / "pack", "");
        const auto file = [&](const std::filesystem::path& rel, std::string_view text) {
            std::filesystem::create_directories((dir / "pack" / rel).parent_path());
            std::ofstream(dir / "pack" / rel) << text;
        };
        const auto table = [&](std::string_view block, std::string_view pool) {
            file(std::format("data/minecraft/loot_table/blocks/{}.json", block),
                 std::format(R"({{"type": "minecraft:block", "pools": [{{"rolls": 1, "bonus_rolls": 0, {}}}]}})", pool));
        };
        table("bookshelf", R"("entries": [{"type": "minecraft:alternatives", "children": [
            {"type": "minecraft:item", "name": "minecraft:bookshelf", "conditions": [{"condition": "minecraft:match_tool",
              "predicate": {"predicates": {"minecraft:enchantments": [{"enchantments": "minecraft:silk_touch", "levels": {"min": 1}}]}}}]},
            {"type": "minecraft:item", "name": "minecraft:book", "functions": [{"function": "minecraft:set_count", "count": 3, "add": false},
              {"function": "minecraft:explosion_decay"}]}]}], "conditions": [{"condition": "minecraft:survives_explosion"}])");
        table("coal_ore", R"("entries": [{"type": "minecraft:item", "name": "minecraft:coal", "functions": [{"function": "minecraft:apply_bonus",
            "enchantment": "minecraft:fortune", "formula": "minecraft:ore_drops"}]}])");
        table("lilac", R"("entries": [{"type": "minecraft:item", "name": "minecraft:lilac", "conditions": [{"condition":
            "minecraft:block_state_property", "block": "minecraft:lilac", "properties": {"half": "lower"}}]}])");
        table("glowstone", R"("entries": [{"type": "minecraft:item", "name": "minecraft:glowstone_dust", "functions": [{"function":
            "minecraft:set_count", "count": {"type": "minecraft:uniform", "min": 2, "max": 4}}]}])");
        table("gravel", R"("entries": [{"type": "minecraft:item", "name": "minecraft:flint", "conditions": [{"condition": "minecraft:table_bonus",
            "enchantment": "minecraft:fortune", "chances": [0.1, 0.14]}]}])");
        table("clay", R"("entries": [{"type": "minecraft:dynamic", "name": "minecraft:contents"}])");
        // Names in nested folders have no limit of their own.
        const std::string nested = std::string(200, 'a') + "/" + std::string(200, 'b') + "/long";
        file("data/minecraft/loot_table/blocks/packed_ice.json", std::format(R"({{"type": "minecraft:block", "random_sequence": "test:{}",
            "pools": [{{"rolls": 1, "entries": [{{"type": "minecraft:item", "name": "minecraft:packed_ice"}}]}}]}})", nested));
        file("data/minecraft/loot_table/blocks/blue_ice.json", R"({"type": "minecraft:block", "random_sequence": "Not A Name", "pools": []})");
        file("data/minecraft/tags/item/test_logs.json", R"({"values": ["minecraft:oak_log", "minecraft:birch_log"]})");
        const auto recipe = [&](std::string_view name, std::string_view json) { file(std::format("data/test/recipe/{}.json", name), json); };
        recipe("planks", R"({"type": "minecraft:crafting_shapeless", "ingredients": ["#minecraft:test_logs"], "result": {"id": "minecraft:oak_planks", "count": 4}})");
        recipe("shears", R"({"type": "minecraft:crafting_shaped", "category": "equipment", "pattern": [" #", "# "], "key": {"#": "minecraft:iron_ingot"},
            "result": {"id": "minecraft:shears"}})");
        recipe("box", R"({"type": "minecraft:crafting_transmute", "input": "minecraft:shulker_box", "material": "minecraft:red_dye",
            "result": {"id": "minecraft:red_shulker_box"}})");
        recipe("repair", R"({"type": "minecraft:crafting_special_repairitem", "category": "equipment"})");
        recipe("stew", R"({"type": "minecraft:crafting_shapeless", "ingredients": ["minecraft:bowl", ["minecraft:poppy", "minecraft:dandelion"]],
            "result": {"id": "minecraft:suspicious_stew", "components": {"minecraft:suspicious_stew_effects": []}}})");
        recipe("blade", R"({"type": "minecraft:smithing_transform", "base": "minecraft:iron_sword", "addition": "minecraft:diamond",
            "result": {"id": "minecraft:diamond_sword", "components": {"minecraft:custom_name": {"text": "x"}, "minecraft:repair_cost": 3}}})");
        recipe("bad_component", R"({"type": "minecraft:crafting_shapeless", "ingredients": ["minecraft:stick"], "result": {"id": "minecraft:stick",
            "components": {"minecraft:no_such_component": 1}}})");
        recipe("smelt", R"({"type": "minecraft:smelting", "category": "food", "ingredient": "minecraft:porkchop", "result": {"id": "minecraft:cooked_porkchop"},
            "experience": 0.35, "cookingtime": 200})");
        recipe(nested, R"({"type": "minecraft:smelting", "ingredient": "minecraft:beef", "result": {"id": "minecraft:cooked_beef"}})");
        recipe("Upper", R"({"type": "minecraft:smelting", "ingredient": "minecraft:beef", "result": {"id": "minecraft:cooked_beef"}})");
        recipe("cut", R"({"type": "minecraft:stonecutting", "ingredient": "minecraft:stone", "result": {"id": "minecraft:stone_slab", "count": 2}})");
        recipe("widths", R"({"type": "minecraft:crafting_shaped", "pattern": ["##", "#"], "key": {"#": "minecraft:stick"}, "result": {"id": "minecraft:ladder"}})");
        recipe("unused", R"({"type": "minecraft:crafting_shaped", "pattern": ["#"], "key": {"#": "minecraft:stick", "X": "minecraft:coal"}, "result": {"id": "minecraft:torch"}})");
        recipe("unknown_item", R"({"type": "minecraft:crafting_shapeless", "ingredients": ["minecraft:no_such_item"], "result": {"id": "minecraft:stick"}})");
        recipe("unknown_tag", R"({"type": "minecraft:crafting_shapeless", "ingredients": ["#minecraft:no_such_tag"], "result": {"id": "minecraft:stick"}})");
        recipe("unknown_type", R"({"type": "minecraft:crafting_magic", "result": {"id": "minecraft:stick"}})");
        recipe("too_many", R"({"type": "minecraft:crafting_shapeless", "ingredients": ["minecraft:stick"], "result": {"id": "minecraft:shears", "count": 2}})");
        recipe("air", R"({"type": "minecraft:crafting_shapeless", "ingredients": ["minecraft:air"], "result": {"id": "minecraft:stick"}})");
        recipe("trim", R"({"type": "minecraft:smithing_trim", "template": "minecraft:coast_armor_trim_smithing_template",
            "base": "#minecraft:test_logs", "addition": "minecraft:iron_ingot"})");
        const auto& bundle = **contracts::BundleRegistry::find("java-1.21.8");
        const auto d = server::load_server_data(bundle, {{}, {dir / "pack"}});
        require(d.has_value(), d ? "" : d.error());
        // Loot: six tables compile; the others name why not.
        require(d->loot.blocks == 8 && d->game->block_loot.size() == 6, std::format("{} tables, {} used", d->loot.blocks, d->game->block_loot.size()));
        require(d->loot.refused == std::map<std::string, std::size_t>{{"entry minecraft:dynamic", 1}, {"invalid random sequence", 1}}, "loot refusals by reason");
        require(std::ranges::any_of(d->game->block_loot, [&](const auto& t) { return t.second.sequence == "test:" + nested; }), "a long sequence name");
        require(d->game->cooking.size() == 2 && std::ranges::any_of(d->game->cooking, [&](const auto& r) { return r.id == "test:" + nested; }),
                "a long recipe name");
        // Recipes: every type checked; crafting recipes compiled; invalid ones skipped with a reason.
        std::vector<std::string> crafted;
        for (const auto& r : d->game->crafting) crafted.push_back(r.id);
        require(crafted == std::vector<std::string>{"test:box", "test:planks", "test:shears", "test:stew"}, "crafting recipes in id order");
        require(d->recipes.not_crafted.empty(), "every valid recipe is crafted");
        // What a recipe gives its result lies over what the base brought along.
        require(d->game->smithing.size() == 1 && d->game->smithing[0].result.components.added().size() == 2, "a smithed name and repair cost");
        const auto& blade = d->game->smithing[0].result;
        contracts::ItemStack sword{*gameplay::items::by_name("minecraft:iron_sword"), 1};
        sword.damage = 7;
        sword.components = contracts::ComponentPatch::make(bundle.schema.component_schema, {blade.components.added()[0]}, {}, {});
        const auto smithed = gameplay::recipes::made_from(sword, blade);
        require(smithed.item == blade.item && smithed.damage == 7 && smithed.components == blade.components, "over the sword's own");
        require((d->game->special == std::vector<gameplay::recipes::Special>{{gameplay::recipes::Special::Kind::repair_item, "test:repair"}}), "the special recipe");
        require(d->recipes.invalid == std::map<std::string, std::size_t>{{"air", 1}, {"invalid identifier", 1}, {"key symbol not in the pattern", 1}, {"no trim pattern", 1},
                                                                         {"result: unknown component minecraft:no_such_component", 1},
                                                                         {"pattern rows of different widths", 1}, {"result count above the item's stack size", 1},
                                                                         {"unknown item", 1}, {"unknown item tag", 1}, {"unknown type minecraft:crafting_magic", 1}},
                "invalid recipes by reason");
        std::size_t valid = 0;
        for (const auto& [type, n] : d->recipes.valid) valid += n;
        require(valid == 9, "nine valid recipes");
        // The compiled shapeless recipe takes either log.
        std::array<contracts::ItemStack, 4> grid{};
        grid[3] = {gameplay::items::birch_log, 1};
        const auto made = gameplay::recipes::match(d->game->crafting, {2, 2, grid});
        require(made && made->result == contracts::ItemStack{gameplay::items::oak_planks, 4}, "planks from a tag");
        require(server::describe(*d).find("crafting recipes the rules match: 4") != std::string::npos, "the data report counts them");
        // 1.21.4 (data pack format 61): a transmute result is an item id.
        const auto old = dir / "old";
        std::filesystem::create_directories(old / "data/test/recipe");
        std::ofstream(old / "pack.mcmeta") << R"({"pack": {"pack_format": 61, "description": "test"}})";
        std::ofstream(old / "data/test/recipe/box.json")
            << R"({"type": "minecraft:crafting_transmute", "input": "minecraft:shulker_box", "material": "minecraft:red_dye", "result": "minecraft:red_shulker_box"})";
        std::ofstream(old / "data/test/recipe/box2.json")
            << R"({"type": "minecraft:crafting_transmute", "input": "minecraft:shulker_box", "material": "minecraft:red_dye", "result": {"id": "minecraft:red_shulker_box"}})";
        const auto d4 = server::load_server_data(**contracts::BundleRegistry::find("java-1.21.4"), {{}, {old}});
        require(d4 && d4->game->crafting.size() == 1 && d4->recipes.invalid.contains("result is not an item id"), "1.21.4 transmute results");
        std::filesystem::remove_all(dir);
    });

    suite.run("official suspicious stews are crafted with the effect of their flower", [] {
        for (const auto& [id, variable] : {std::pair{"java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8"}, std::pair{"java-1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4"}}) {
            const char* jar = official_jar(variable);
            if (!jar) continue;
            const auto d = server::load_server_data(**contracts::BundleRegistry::find(id), {jar, {}});
            require(d.has_value(), d ? "" : d.error());
            const auto item = [](const char* name) { return contracts::ItemStack{gameplay::items::by_name(name).value(), 1}; };
            std::size_t stews{};
            for (const auto& recipe : d->game->crafting) {
                if (recipe.result.item != gameplay::items::suspicious_stew) continue;
                ++stews;
                require(recipe.result.count == 1 && recipe.result.components.added().size() == 1, recipe.id);
            }
            require(stews == 16, std::format("{} stews", stews));
            const auto brew = [&](const char* flower) {
                std::array<contracts::ItemStack, 9> grid{};
                grid[0] = item("minecraft:brown_mushroom"), grid[1] = item("minecraft:red_mushroom");
                grid[4] = item("minecraft:bowl"), grid[8] = item(flower);
                const auto made = gameplay::recipes::match(d->game->crafting, {3, 3, grid});
                require(made && made->result.item == gameplay::items::suspicious_stew, flower);
                return made->result.components;
            };
            require(brew("minecraft:dandelion") == brew("minecraft:blue_orchid") && brew("minecraft:dandelion") != brew("minecraft:poppy"),
                    "saturation from two flowers, and night vision");
        }
    });

    suite.run("built-in experiments are confined to data reports", [] {
        for (const auto& [id, variable] : {std::pair{"java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8"}, std::pair{"java-1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4"}}) {
            const auto& b = **contracts::BundleRegistry::find(id);
            require(!server::data_report(b, {}, "trade_rebalance"), "inspection cannot silently use public tables only");
            const char* jar = official_jar(variable);
            if (!jar) continue;
            const data::PackOptions options{jar, {}};
            const auto trade = server::data_report(b, options, "trade_rebalance");
            require(trade.has_value(), trade ? "" : trade.error());
            require(trade->contains("experimental feature minecraft:trade_rebalance") && trade->contains("pack trade_rebalance:"),
                    "report identifies the experiment and its data");
            const auto game = server::load_server_data(b, options).value();
            require(game.experiment().empty() && !game.experiment_protocol() && game.packs && game.packs->packs().size() == 1 &&
                        !game.packs->tag("enchantment", "trades/desert_common"),
                    "a report does not opt a server into the experiment");
            require(!trade->contains(game.fingerprint()) && server::data_report(b, options) == server::describe(game),
                    "only the selected report receives a different data fingerprint");
        }
    });

    suite.run("experimental server loading rejects ambiguous selections and incompatible bundles", [] {
        constexpr auto load = server::load_experimental_server_data;
        for (bool modern : {false, true}) {
            const auto& b = **contracts::BundleRegistry::find(modern ? "java-1.21.8" : "java-1.21.4");
            require(!load(b, {}, "trade_rebalance"), "an experiment requires an operator jar");
            const char* jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
            if (!jar) continue;
            const data::PackOptions options{jar, {}};
            for (const auto name : {"", "vanilla", "unknown", "../trade_rebalance", "minecraft:trade_rebalance",
                                    "trade_rebalance,redstone_experiments"})
                require(!load(b, options, name), "only one named built-in experiment may be selected");
            auto changed = b;
            changed.id = "unknown";
            require(!load(changed, options, "trade_rebalance"), "unknown bundle cannot reuse a known jar");
            changed = b;
            changed.protocol = modern ? 769 : 772;
            require(!load(changed, options, "trade_rebalance"), "protocol mismatch refused");
            changed = b;
            changed.schema.content_release = "unknown";
            require(!load(changed, options, "trade_rebalance"), "content mismatch refused");
            const auto& other = **contracts::BundleRegistry::find(modern ? "java-1.21.4" : "java-1.21.8");
            require(!load(other, options, "trade_rebalance"), "jar from the other release refused");
        }
    });

    // With the operator's jars (CIRCUIT_VANILLA_JAR_1_21_8, _1_21_4), the
    // rules run as a server with them does: every trace of the version
    // passes, those of loot tables among them, and their skeletons record
    // as the committed reference recordings. One case per version and part of
    // its directory (tests/support/fixture_parts.hpp); the first part of each
    // version also counts the directory.
    for (const auto& [variable_name, bundle_name, directory_name] : {std::tuple{"CIRCUIT_VANILLA_JAR_1_21_8", "java-1.21.8", "harness"},
                                                                    std::tuple{"CIRCUIT_VANILLA_JAR_1_21_4", "java-1.21.4", "harness-1.21.4"}})
      for (std::size_t part = 0; part < fixture_parts; ++part) {
        const char* const variable = variable_name;
        const char* const bundle_id = bundle_name;
        const char* const directory = directory_name;
        suite.run(std::format("every official trace passes with the official data packs ({}, part {} of {})", bundle_id, part + 1, fixture_parts),
                  [variable, bundle_id, directory, part] {
            namespace fs = std::filesystem;
            const fs::path fixtures = std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures";
            const char* jar = official_jar(variable);
            if (!jar || !*jar) return;
            const auto& bundle = **contracts::BundleRegistry::find(bundle_id);
            const auto loaded = server::load_server_data(bundle, {jar, {}});
            require(loaded.has_value(), loaded ? "" : loaded.error());
            const evidence::DataSource packs = [&bundle, game = loaded->game](const contracts::VersionBundle& requested) {
                require(requested.id == bundle.id && game, "data packs must match the fixture bundle");
                return game;
            };
            const auto text = [](const fs::path& p) {
                std::ifstream in(p, std::ios::binary);
                return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
            };
            const auto of_loot = [](const evidence::Fixture& f) { return std::ranges::find(f.mechanisms, "loot") != f.mechanisms.end(); };
            const auto all = sorted_entries({fixtures / directory});
            for (const auto& entry : part_of(all, part, fixture_parts)) {
                const auto trace = evidence::parse_fixture(text(entry.path()));
                require(trace.has_value(), entry.path().string());
                const auto check = [&](const evidence::Fixture& f, const fs::path& path, const SelectedEngine& engine) {
                    EngineRun run;
                    evidence::FixtureOptions options;
                    if (f.source == contracts::EvidenceSource::harness_trace) options.late_loading = loading_delay(path);
                    const auto r = evidence::evaluate_fixture(f, evidence::engine_executor(run.factory(engine), packs), options);
                    require(r.outcome == evidence::FixtureReport::Outcome::passed, std::format("{} {}: {}", engine.name, path.string(), r.detail));
                    run.finish((path.parent_path().filename() / path.filename()).generic_string());
                };
                for (const auto& engine : harness_engines()) check(*trace, entry.path(), engine);
                if (!of_loot(*trace)) continue;
                if (std::string_view(bundle_id) != "java-1.21.8") continue;
                const auto skeleton = evidence::parse_fixture(text(fixtures / "skeletons" / entry.path().filename()));
                require(skeleton.has_value(), entry.path().string());
                const auto recorded = evidence::record_fixture(*skeleton, oracle::oracle_executor(packs));
                const auto reference = fixtures / "reference" / entry.path().filename();
                require(recorded && evidence::write_fixture(*recorded) == text(reference),
                        std::format("{}: the reference recording no longer matches", entry.path().filename().string()));
                check(*recorded, reference, selected_engine());
            }
            if (part == 0) {
                const auto loot = std::ranges::count_if(all, [&](const fs::directory_entry& e) {
                    const auto trace = evidence::parse_fixture(text(e.path()));
                    return trace && of_loot(*trace);
                });
                require(all.size() >= 140 && loot >= 3, std::format("{}: {} traces, {} of loot", bundle_id, all.size(), loot));
            }
        });
      }

    suite.run("a packed leaves decay run detects an engine ignoring its data", [] {
        const auto* jar = official_jar("CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) return;
        const auto& bundle = **contracts::BundleRegistry::find("java-1.21.8");
        const auto loaded = server::load_server_data(bundle, {jar, {}});
        require(loaded && loaded->game, "official data");
        std::ifstream in(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/harness/leaves_decay.ctrace");
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        const auto trace = evidence::parse_fixture(text);
        require(trace.has_value(), "leaves_decay fixture");
        // The harness still has the pack. Only the engine loses it.
        const auto selected = engine_under_test();
        bool injected = false;
        const runtime::EngineFactory faulty = [&](const auto& b, auto seed, auto options, const auto* state) {
            require(options.data == loaded->game && b.id == bundle.id, "the selected engine received the correct pack");
            injected = true;
            options.data.reset();
            return selected(b, seed, options, state);
        };
        const auto report = evidence::evaluate_fixture(*trace, evidence::engine_executor(faulty, [&](const auto&) { return loaded->game; }));
        require(injected && report.outcome == evidence::FixtureReport::Outcome::failed,
                "the packed observation must detect the missing loot: " + report.detail);
    });

    suite.run("loot tables and recipes of the official packs agree with the official servers", [] {
        // The operator's jars, when given (CIRCUIT_VANILLA_JAR_1_21_8, _1_21_4).
        struct Expected {
            const char* variable;
            const char* bundle;
            std::string_view release;
            std::size_t loot_blocks, loot_used, recipes, crafted;
        };
        std::size_t checked = 0;
        // Tables of blocks with rules of their own are not counted: since
        // rules v11 also the redstone torch's, the 14 buttons', the 16
        // pressure plates', the target block's, the 54 doors', trapdoors'
        // and fence gates', the honey block's, the daylight detector's, the
        // note block's, the four rails', the ten coral fans', the
        // dispenser's and dropper's, the furnace's, smoker's and blast
        // furnace's, the crafter's, the brewing stand's, the lectern's and the
        // beacon's (whose table copies components, so it was never used); but wheat's,
        // which its rules use. The 49
        // wall torches, signs, hanging signs, banners and heads count with the
        // standing ones' tables (the banners' are refused: they copy
        // components; so do the enchanting table's and the player head's,
        // whose names and owners the rules give back).
        // The crafted recipes include the 16 stews with the effect of a flower.
        for (const auto& e : {Expected{"CIRCUIT_VANILLA_JAR_1_21_8", "java-1.21.8", "1.21.8", 925, 890, 1407, 1000},
                              Expected{"CIRCUIT_VANILLA_JAR_1_21_4", "java-1.21.4", "1.21.4", 917, 882, 1370, 964}}) {
            const char* jar = official_jar(e.variable);
            if (!jar || !*jar) continue;
            const auto& bundle = **contracts::BundleRegistry::find(e.bundle);
            auto d = server::load_server_data(bundle, {jar, {}});
            require(d.has_value(), d ? "" : d.error());
            require(d->recipe_book != nullptr, "recipe displays available");
            check_displays(*d->recipe_book, bundle.protocol);
            std::size_t valid = 0;
            for (const auto& [type, n] : d->recipes.valid) valid += n;
            require(d->loot.blocks == e.loot_blocks && d->game->block_loot.size() == e.loot_used && valid == e.recipes &&
                        d->recipes.invalid.empty() && d->game->crafting.size() == e.crafted,
                    std::format("{}: {} tables, {} used; {} recipes, {} invalid, {} crafted", e.bundle, d->loot.blocks,
                                d->game->block_loot.size(), valid, d->recipes.invalid.size(), d->game->crafting.size()));
            // Saved positions are older than the sixteen stews of the flowers.
            const auto crafting = std::span(d->game->crafting);
            const auto early = crafting.first(crafting.size() - d->game->late_crafting);
            const auto sorted = [](auto list) {
                return std::ranges::is_sorted(list, [](const auto& a, const auto& b) { return gameplay::recipes::id_before(a.id, b.id); });
            };
            require(d->game->late_crafting == 16 && sorted(early) && sorted(crafting.last(16)) &&
                        std::ranges::all_of(early, [](const auto& r) { return r.result.components.empty(); }),
                    "recipes with components follow the others");
            // The order of the ids still decides between two that match.
            auto both = *d->game;
            both.crafting = {both.crafting.front(), crafting.back()};
            both.late_crafting = 1;
            const contracts::ItemStack one{gameplay::items::stone, 1};
            for (auto& r : both.crafting) {
                r.kind = gameplay::recipes::Recipe::Kind::shapeless;
                r.ingredients = {gameplay::recipes::Ingredient{{one.item}}};
            }
            both.crafting.front().id = "t:b";
            both.crafting.back().id = "t:a";
            require(gameplay::crafted(both, {1, 1, std::span(&one, 1)}) == both.crafting.back().result, "the earlier id makes it");
            // Block drops (tests/fixtures/loot): what the rules drop (drops.cpp)
            // for each block and tool the official servers were shown.
            const auto& mapping = *evidence::ContentMapping::for_game_version(e.release);
            const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.schema.component_schema);
            std::ifstream drops_in(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/loot/block-drops.tsv");
            std::size_t exact = 0, random = 0;
            for (std::string line; std::getline(drops_in, line);) {
                if (line.empty() || line[0] == '#') continue;
                std::vector<std::string> f;
                for (std::size_t i = 0;;) {
                    const auto tab = line.find('\t', i);
                    f.push_back(line.substr(i, tab == std::string::npos ? std::string::npos : tab - i));
                    if (tab == std::string::npos) break;
                    i = tab + 1;
                }
                if (f.size() != 6 || f[0] != e.release) continue;
                const auto state = mapping.block(f[1]);
                require(state.has_value(), f[1]);
                contracts::ItemStack tool{};
                if (f[2] != "-") tool = {gameplay::items::by_name(f[2]).value(), 1};
                if (f[3] != "-") {
                    const auto eq = f[3].find('=');
                    const auto id = server::registry_index(d->registries, "minecraft:enchantment", f[3].substr(0, eq)).value();
                    Writer w;
                    w.varint(1).varint(id).varint(std::stoi(f[3].substr(eq + 1)));
                    if (bundle.schema.component_schema == 769) w.boolean(true); // 1.21.4: shown in the tooltip
                    tool.components = contracts::ComponentPatch::make(bundle.schema.component_schema,
                                                                      {{*codec.type_id("enchantments"), w.take()}}, {}, {});
                }
                // A block with rules of its own (an ender chest) by the registry state it stands for.
                const auto registered = gameplay::physics::registry_state_of(*state);
                const auto block = registered ? gameplay::registry::block_of(*registered) : std::nullopt;
                const auto table = block ? d->game->block_loot.find(*block) : d->game->block_loot.end();
                const bool harvest = gameplay::harvests(*state, tool, d->game.get());
                const auto roll = [&](gameplay::RandomSequence* sequence) {
                    const gameplay::loot::BreakContext context{gameplay::registry::properties(*registered), tool,
                        [&](std::uint32_t en) { return d->game->enchantment_level(tool, en); }, sequence, {}, true};
                    const auto made = gameplay::loot::drops(table->second, context);
                    require(made.has_value(), "unresolved drops for " + f[1]);
                    std::string got;
                    for (const auto& stack : *made)
                        got += std::format("{}{}*{}", got.empty() ? "" : " ", gameplay::items::info(stack.item)->name, stack.count);
                    return got.empty() ? std::string("-") : got;
                };
                if (f[5] == "random") {
                    // The recording has no initial random state. Check reachability
                    // of its complete answer, not equality at an invented seed.
                    require(harvest && table != d->game->block_loot.end() && !table->second.sequence.empty(),
                            "harvest and resolve the random table for " + f[1]);
                    // Shears select the leaves directly. With no stream a
                    // requested draw fails the roll, even if its result is ignored.
                    if (f[2] == "minecraft:shears") require(roll(nullptr) == f[4], "sheared leaves without a draw");
                    bool seen = false;
                    for (int seed = 0; seed < 128; ++seed) {
                        auto sequence = gameplay::RandomSequence::create(seed, table->second.sequence_hash, {});
                        const auto got = roll(&sequence);
                        if (got == f[4]) seen = true;
                    }
                    require(seen, std::format("{} {}: never produced {}", f[0], f[1], f[4]));
                    ++random;
                } else {
                    require(f[5] == "deterministic", f[5]);
                    const auto got = harvest && table != d->game->block_loot.end() ? roll(nullptr) : "-";
                    require(got == f[4], std::format("{} {} {} {}: {} (official {})", f[0], f[1], f[2], f[3], got, f[4]));
                    ++exact;
                }
            }
            require(exact == 19 && random == 4, std::format("{} exact and {} random drop cases", exact, random));
            ++checked;
        }
        if (checked == 0) std::puts("  (no official server jar given: the official loot and recipe checks did not run)");
    });

    return suite.finish();
}
