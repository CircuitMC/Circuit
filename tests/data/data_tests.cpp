// SPDX-License-Identifier: AGPL-3.0-only
// ZIP archives and data packs: reading, precedence, tag merging and
// flattening, format checks and refusals.
#include "../support/check.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/data/zip.hpp>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>
#include <zlib.h>

using circuit::test::require;
using circuit::test::Suite;
namespace fs = std::filesystem;
namespace data = circuit::data;

namespace {
void put(std::vector<std::byte>& out, std::uint32_t v, int n) {
    for (int i = 0; i < n; ++i) out.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xFF));
}
// A ZIP archive of `files`, each stored or deflated.
std::vector<std::byte> make_zip(const std::vector<std::pair<std::string, std::string>>& files, bool compress) {
    std::vector<std::byte> out, central;
    for (const auto& [name, text] : files) {
        std::vector<std::byte> body(text.size() + 64);
        std::uint32_t size = static_cast<std::uint32_t>(text.size());
        if (compress) {
            z_stream z{};
            deflateInit2(&z, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
            z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(text.data()));
            z.avail_in = static_cast<uInt>(text.size());
            z.next_out = reinterpret_cast<Bytef*>(body.data());
            z.avail_out = static_cast<uInt>(body.size());
            ::deflate(&z, Z_FINISH);
            body.resize(z.total_out);
            deflateEnd(&z);
        } else {
            body.assign(reinterpret_cast<const std::byte*>(text.data()), reinterpret_cast<const std::byte*>(text.data()) + text.size());
        }
        const auto crc = static_cast<std::uint32_t>(crc32(0L, reinterpret_cast<const Bytef*>(text.data()), static_cast<uInt>(text.size())));
        const auto offset = static_cast<std::uint32_t>(out.size());
        const std::uint32_t method = compress ? 8 : 0;
        put(out, 0x04034b50, 4); put(out, 20, 2); put(out, 0, 2); put(out, method, 2); put(out, 0, 4);
        put(out, crc, 4); put(out, static_cast<std::uint32_t>(body.size()), 4); put(out, size, 4);
        put(out, static_cast<std::uint32_t>(name.size()), 2); put(out, 0, 2);
        for (const auto c : name) out.push_back(static_cast<std::byte>(c));
        out.insert(out.end(), body.begin(), body.end());
        put(central, 0x02014b50, 4); put(central, 20, 2); put(central, 20, 2); put(central, 0, 2); put(central, method, 2);
        put(central, 0, 4); put(central, crc, 4); put(central, static_cast<std::uint32_t>(body.size()), 4); put(central, size, 4);
        put(central, static_cast<std::uint32_t>(name.size()), 2); put(central, 0, 2); put(central, 0, 2); put(central, 0, 2);
        put(central, 0, 2); put(central, 0, 4); put(central, offset, 4);
        for (const auto c : name) central.push_back(static_cast<std::byte>(c));
    }
    const auto cd_offset = static_cast<std::uint32_t>(out.size());
    out.insert(out.end(), central.begin(), central.end());
    put(out, 0x06054b50, 4); put(out, 0, 2); put(out, 0, 2);
    put(out, static_cast<std::uint32_t>(files.size()), 2); put(out, static_cast<std::uint32_t>(files.size()), 2);
    put(out, static_cast<std::uint32_t>(central.size()), 4); put(out, cd_offset, 4); put(out, 0, 2);
    return out;
}

struct TempDir {
    TempDir() {
        std::string pattern = (fs::temp_directory_path() / "circuit-data-XXXXXX").string();
        path = mkdtemp(pattern.data());
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    fs::path path;
};

void write(const fs::path& p, std::string_view text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

std::string meta(int format, std::string extra = "") {
    return std::format(R"({{"pack": {{"pack_format": {}, "description": "test"{}}}}})", format, extra);
}

const circuit::contracts::VersionBundle& bundle() { return **circuit::contracts::BundleRegistry::select_for_simulation("java-1.21.8"); }

// Blocks and items the tags in these tests may list.
const data::RegistryLookup lookup = [](std::string_view registry, std::string_view entry) -> std::optional<bool> {
    static const std::set<std::string_view> blocks{"minecraft:stone", "minecraft:dirt", "minecraft:oak_log", "minecraft:sand"};
    static const std::set<std::string_view> items{"minecraft:stick", "minecraft:diamond"};
    if (registry == "block") return entry.empty() || blocks.contains(entry);
    if (registry == "item") return entry.empty() || items.contains(entry);
    return std::nullopt;
};
} // namespace

int main() {
    Suite suite("data_tests");

    suite.run("ZIP archives stored and deflated", [] {
        for (const bool compress : {false, true}) {
            const auto bytes = make_zip({{"a.txt", "hello"}, {"dir/b.json", std::string(1000, 'x')}}, compress);
            const auto zip = data::ZipArchive::open(bytes).value();
            require(zip.entries().size() == 2 && zip.find("dir/b.json"), "entries");
            const auto b = zip.read(*zip.find("dir/b.json")).value();
            require(b.size() == 1000 && std::to_integer<char>(b[999]) == 'x', "contents");
            require(!zip.read(*zip.find("dir/b.json"), 10).has_value(), "size limit");
        }
        auto bad = make_zip({{"a.txt", "hello"}}, false);
        bad[30 + 5] = std::byte{'H'}; // the stored data: the CRC no longer matches
        const auto zip = data::ZipArchive::open(bad).value();
        require(zip.read(zip.entries()[0]).error().find("CRC") != std::string::npos, "CRC checked");
        const std::vector<std::byte> junk(100, std::byte{7});
        require(!data::ZipArchive::open(junk).has_value(), "not an archive");
        for (std::size_t cut = 1; cut < 40; ++cut) {
            const auto whole = make_zip({{"a.txt", "hello"}}, true);
            const std::span<const std::byte> part(whole.data(), whole.size() - cut);
            if (const auto z = data::ZipArchive::open(part); z)
                for (const auto& e : z->entries()) (void)z->read(e);
        }
    });

    suite.run("pack reload compares effective generator files and the tag lookups of the compiler", [] {
        for (auto version : {"java-1.21.4", "java-1.21.8"}) {
            TempDir dir;
            const auto low = dir.path / "low", high = dir.path / "high";
            for (const auto& root : {low, high})
                write(root / "pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})");
            const auto& b = **circuit::contracts::BundleRegistry::select_for_simulation(version);
            const auto load = [&] { return data::DataPacks::load(b, {{}, {low, high}}, lookup).value(); };
            write(low / "data/t/worldgen/noise/low.json", "{}");
            write(high / "data/t/worldgen/noise/low.json", "{ }");
            write(low / "data/t/tags/block/first.json", R"({"values":["minecraft:dirt","minecraft:stone"]})");
            write(low / "data/t/tags/block/outer.json", R"({"values":["#t:first"]})");
            const auto active = load();
            data::DataPacks::TagReads reads;
            {
                const data::DataPacks::ObserveTags observe(active, reads);
                require(active.ordered_tag("block", "t:outer") && !active.tag("block", "missing"),
                        "record a nested ordered tag and an absent default");
            }
            const auto changed = [&] { return active.changed_generator_input(load(), reads); };
            write(low / "data/t/worldgen/noise/low.json", "{  }");
            write(low / "data/t/tags/block/live.json", R"({"values":["minecraft:dirt"]})");
            require(!changed(), "a shadowed definition and an unrelated block tag may change");
            const auto refused = [&](const std::string& path, std::string_view text, std::string_view reason) {
                write(high / path, text);
                const auto result = changed();
                require(result && result->contains(reason), path);
                fs::remove(high / path);
            };
            refused("data/t/tags/block/first.json", R"({"replace":true,"values":["minecraft:stone","minecraft:dirt"]})", "t:outer");
            refused("data/minecraft/tags/block/missing.json", R"({"values":[]})", "minecraft:missing");
            for (const auto kind : {"dimension", "dimension_type", "worldgen/biome", "worldgen/placed_feature",
                                    "worldgen/configured_feature", "worldgen/structure_set", "worldgen/noise_settings"})
                refused(std::string("data/t/") + kind + "/new.json", "{}", kind);
            refused("data/t/structure/new.nbt", "bytes", "structure");
            fs::remove(high / "data/t/worldgen/noise/low.json");
            require(changed() == "worldgen/noise", "removing the winning definition");
        }
    });

    suite.run("packs merge by precedence and tags flatten", [] {
        TempDir dir;
        const auto a = dir.path / "a", b = dir.path / "b";
        write(a / "pack.mcmeta", meta(81));
        write(a / "data/minecraft/tags/block/soft.json", R"({"values": ["minecraft:dirt", "#minecraft:sandy"]})");
        write(a / "data/minecraft/tags/block/sandy.json", R"({"values": ["minecraft:sand", {"id": "minecraft:gravel", "required": false}]})");
        write(a / "data/minecraft/recipe/stick.json", R"({"type": "a"})");
        write(a / "data/minecraft/tags/item/gems.json", R"({"values": ["minecraft:diamond"]})");
        write(a / "data/minecraft/tags/game_event/loud.json", R"({"values": ["minecraft:x"]})");
        write(b / "pack.mcmeta", meta(80, R"(, "supported_formats": [80, 90])"));
        write(b / "data/minecraft/tags/block/soft.json", R"({"values": ["minecraft:oak_log"]})");
        write(b / "data/minecraft/tags/item/gems.json", R"({"replace": true, "values": ["minecraft:stick"]})");
        write(b / "data/minecraft/recipe/stick.json", R"({"type": "b"})");
        // An archive pack after both.
        const auto zip = make_zip({{"pack.mcmeta", meta(81)}, {"data/custom/tags/block/hard.json", R"({"values": ["stone"]})"}}, true);
        std::ofstream(dir.path / "c.zip", std::ios::binary).write(reinterpret_cast<const char*>(zip.data()), static_cast<std::streamsize>(zip.size()));
        const auto packs = data::DataPacks::load(bundle(), {{}, {a, b, dir.path / "c.zip"}}, lookup);
        require(packs.has_value(), packs ? "" : packs.error());
        require(packs->packs().size() == 3 && packs->packs()[2].name == "c.zip", "three packs in order");
        require(*packs->tag("block", "minecraft:soft") == std::vector<std::string>{"minecraft:dirt", "minecraft:oak_log", "minecraft:sand"},
                "merged, flattened, optional entry skipped");
        require(*packs->ordered_tag("block", "minecraft:soft") == std::vector<std::string>{"minecraft:dirt", "minecraft:sand", "minecraft:oak_log"},
                "in the files' order, a referenced tag's entries in its place");
        require(*packs->tag("item", "gems") == std::vector<std::string>{"minecraft:stick"}, "replace");
        require(*packs->tag("block", "custom:hard") == std::vector<std::string>{"minecraft:stone"}, "namespace defaults");
        require(packs->resources("recipe")->at("minecraft:stick") == R"({"type": "b"})", "a later pack replaces files");
        require(!packs->tag("game_event", "loud") && packs->notes().size() == 1 && packs->notes()[0].find("game_event") != std::string::npos,
                "registries Circuit cannot list are noted, not loaded");
        const auto again = data::DataPacks::load(bundle(), {{}, {a, b, dir.path / "c.zip"}}, lookup).value();
        require(again.fingerprint() == packs->fingerprint() && packs->fingerprint().starts_with("data-"), "fingerprint is stable");
        write(b / "data/minecraft/recipe/stick.json", R"({"type": "c"})");
        require(data::DataPacks::load(bundle(), {{}, {a, b, dir.path / "c.zip"}}, lookup)->fingerprint() != packs->fingerprint(),
                "fingerprint follows the contents");
        require(data::DataPacks::load(bundle(), {}, lookup)->fingerprint() == "none", "no packs");
    });

    suite.run("structure tags bind the filtered final registry and remain separate from other tag spaces", [] {
        TempDir dir;
        const auto low = dir.path / "low", high = dir.path / "high";
        write(low / "pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})");
        write(high / "pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]},
            "filter":{"block":[{"namespace":"lab","path":"worldgen/structure/hidden\\.json"}]}})");
        constexpr auto where = "data/lab/tags/worldgen/structure/all.json";
        write(low / "data/lab/worldgen/structure/a.json", "{}");
        write(low / "data/lab/worldgen/structure/hidden.json", "{}");
        write(high / "data/lab/worldgen/structure/b.json", "{}");
        write(low / where, R"({"values":["#lab:inner","lab:a",{"id":"lab:hidden","required":false}]})");
        write(low / "data/lab/tags/worldgen/structure/inner.json", R"({"values":["lab:old"]})");
        write(high / "data/lab/tags/worldgen/structure/inner.json", R"({"replace":true,"values":["lab:b"]})");
        write(low / "data/lab/tags/function/all.json", R"({"values":["lab:f"]})");
        write(low / "data/lab/function/f.mcfunction", "# independent");
        write(low / "data/lab/tags/block/all.json", R"({"values":["minecraft:stone"]})");
        write(low / "data/lab/tags/worldgen/biome/all.json", R"({"values":["minecraft:plains"]})");
        write(low / "data/lab/worldgen/biome/all.json", "{}");
        write(low / "data/lab/worldgen/placed_feature/all.json", "{}");
        write(low / "data/lab/worldgen/configured_feature/all.json", "{}");
        const data::RegistryLookup available = [](std::string_view key, std::string_view id) -> std::optional<bool> {
            if (key == "worldgen/biome") return id.empty() || id == "minecraft:plains";
            return lookup(key, id);
        };
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **circuit::contracts::BundleRegistry::select_for_simulation(version);
            const auto load = [&] { return data::DataPacks::load(b, {{}, {low, high}}, available); };
            write(high / where, R"({"values":["lab:b"]})");
            const auto packs = load().value();
            const auto* order = packs.ordered_tag("worldgen/structure", "lab:all");
            const auto* list = packs.tag("worldgen/structure", "lab:all");
            require(order && list && *order == std::vector<std::string>{"lab:b", "lab:a"} &&
                    *list == std::vector<std::string>{"lab:a", "lab:b"}, "replacement and first membership order");
            for (auto kind : {"worldgen/biome", "worldgen/placed_feature", "worldgen/configured_feature"})
                require(packs.resources(kind) && packs.resources(kind)->contains("lab:all"), "two-part resource kind");
            for (auto kind : {"worldgen/biome", "function", "block"})
                require(packs.tag(kind, "lab:all") && packs.tag(kind, "lab:all")->size() == 1, "distinct registry");
            write(high / where, R"({"values":["lab:hidden"]})");
            require(!load(), "filters apply to required structure targets");
            write(high / where, R"({"values":["lab:all"]})");
            require(!load(), "a matching biome or feature cannot satisfy a required structure");
            write(high / where, R"({"values":[{"id":"#lab:all","required":false}]})");
            require(!load(), "optional tags do not hide cycles");
        }
    });

    suite.run("function tags merge final stack entries in order without an external registry", [] {
        TempDir dir;
        const auto low = dir.path / "low", top = dir.path / "top", archive = dir.path / "top.zip";
        constexpr auto manifest = R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})";
        write(low / "pack.mcmeta", manifest);
        write(low / "data/probe/function/early.mcfunction", "# first");
        write(low / "data/probe/function/hidden.mcfunction", "# filtered");
        write(low / "data/minecraft/function/late.mcfunction", "# last");
        write(low / "data/probe/tags/function/inner.json", R"({"values":["probe:missing"]})");
        write(low / "data/probe/tags/function/all.json", R"({"values":["probe:early","#probe:inner",
            {"id":"probe:hidden","required":false},{"id":"#missing","required":false}]})");
        const std::vector<std::pair<std::string, std::string>> files{
            {"pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]},
                "filter":{"block":[{"namespace":"probe","path":"function/hidden\\.mcfunction"}]}})"},
            {"data/probe/function/added.mcfunction", "# middle"},
            {"data/probe/tags/function/inner.json", R"({"replace":true,"values":["probe:added","probe:early"]})"},
            {"data/probe/tags/function/all.json", R"({"values":["late","#probe:inner","late"]})"}};
        for (const auto& [name, text] : files) write(top / name, text);
        const auto zip = make_zip(files, true);
        std::ofstream(archive, std::ios::binary).write(reinterpret_cast<const char*>(zip.data()),
                                                        static_cast<std::streamsize>(zip.size()));
        for (auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **circuit::contracts::BundleRegistry::select_for_simulation(version);
            for (const auto& high : {top, archive}) {
                const auto packs = data::DataPacks::load(b, {{}, {low, high}}, {}).value();
                const auto* members = packs.ordered_tag("function", "probe:all");
                require(members && *members == std::vector<std::string>{"probe:early", "probe:added", "minecraft:late"},
                        "merge, replace, optional and repeated nested entries retain only their first occurrences");
                require(*packs.tag("function", "probe:all") ==
                            std::vector<std::string>{"minecraft:late", "probe:added", "probe:early"},
                        "the sorted accessor remains independent of invocation order");
            }
        }
        write(low / "data/probe/tags/function/all.json", R"({"values":["probe:hidden"]})");
        const auto missing = data::DataPacks::load(bundle(), {{}, {low, top}}, lookup).value();
        require(!missing.tag("function", "probe:all") && missing.tag("function", "probe:inner") &&
                std::ranges::contains(missing.notes(), "Couldn't load tag probe:all as it is missing following references: "
                                                       "probe:hidden (from file/low)"),
                "a filtered required function is absent");
    });

    suite.run("function tags with missing dependencies, cycles and malformed declarations are left out", [] {
        TempDir dir;
        const auto root = dir.path / "pack", path = root / "data/probe/tags/function/demo.json";
        write(root / "pack.mcmeta", meta(81));
        const auto load = [&] { return data::DataPacks::load(bundle(), {{}, {root}}, lookup); };
        write(path, R"({"values":[{"id":"#probe:later","required":false}]})");
        const auto ok = load().value();
        const auto* empty = ok.tag("function", "probe:demo");
        require(empty && empty->empty(), "an optional absent tag does not require source files");
        for (const auto* bad : {R"({"values":["#probe:later"]})", R"({"values":["probe:demo"]})",
                               R"({"values":[{"id":"#probe:demo","required":false}]})",
                               R"({"values":[{"id":"##probe:bogus","required":false}]})",
                               R"({"values":[{"id":"probe:../bad","required":false}]})",
                               R"({"values":[{"id":"probe:demo","required":"false"}]})",
                               R"({"values":[],"replace":0})"}) {
            write(path, bad);
            const auto packs = load().value();
            require(!packs.tag("function", "probe:demo") && packs.notes().size() == 1, bad);
        }
        write(path, R"({"values":["#probe:other"]})");
        write(path.parent_path() / "other.json", R"({"values":["#probe:demo"]})");
        const auto cycle = load().value();
        require(!cycle.tag("function", "probe:demo") && !cycle.tag("function", "probe:other") &&
                cycle.notes() == std::vector<std::string>{
                    "Couldn't load tag probe:other as it is missing following references: #probe:demo (from file/pack)",
                    "Couldn't load tag probe:demo as it is missing following references: #probe:other (from file/pack)"},
                "two tags that reference each other are both left out");
    });

    suite.run("a missing reference removes a whole tag of a fixed registry and refuses one the packs define", [] {
        // phase3-20261223/packs/broken_packs, both versions: "tag: missing
        // element", "tag: vanilla tag broken by an addition", "start with tag:
        // enchantment tag missing element".
        TempDir dir;
        const auto low = dir.path / "low", high = dir.path / "high";
        for (const auto& root : {low, high})
            write(root / "pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})");
        write(low / "data/minecraft/tags/block/soft.json", R"({"values":["minecraft:dirt"]})");
        write(low / "data/minecraft/tags/block/outer.json", R"({"values":["minecraft:stone","#minecraft:soft"]})");
        write(low / "data/minecraft/tags/block/loose.json",
              R"({"values":["minecraft:stone",{"id":"#minecraft:soft","required":false}]})");
        write(low / "data/minecraft/tags/block/apart.json", R"({"values":["minecraft:sand"]})");
        write(low / "data/minecraft/tags/item/gems.json", R"({"values":["minecraft:diamond"]})");
        const data::RegistryLookup available = [](std::string_view key, std::string_view id) -> std::optional<bool> {
            if (key == "enchantment") return id.empty() || id == "minecraft:sharpness";
            return lookup(key, id);
        };
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **circuit::contracts::BundleRegistry::select_for_simulation(version);
            const auto load = [&] { return data::DataPacks::load(b, {{}, {low, high}}, available); };
            write(high / "data/minecraft/tags/block/soft.json", R"({"values":["minecraft:nope"]})");
            write(high / "data/minecraft/tags/item/gems.json", "{");
            const auto packs = load().value();
            require(!packs.tag("block", "soft") && !packs.tag("block", "outer"), "with the tags that require it");
            require(*packs.tag("block", "loose") == std::vector<std::string>{"minecraft:stone"} && packs.tag("block", "apart"),
                    "and nothing else");
            require(*packs.tag("item", "gems") == std::vector<std::string>{"minecraft:diamond"}, "an unreadable file adds nothing");
            require(std::ranges::contains(packs.notes(), "Couldn't load tag minecraft:soft as it is missing following "
                                                         "references: minecraft:nope (from file/high)"), "the reason");
            write(high / "data/t/tags/enchantment/x.json", R"({"values":["minecraft:sharpness"]})");
            require(load().value().tag("enchantment", "t:x"), "a whole tag of a registry of the packs");
            write(high / "data/t/tags/enchantment/x.json", R"({"values":["t:nope"]})");
            require(!load(), "the server does not start");
            fs::remove(high / "data/t/tags/enchantment/x.json");
        }
    });

    suite.run("function tags bound both forward and already resolved nesting and cumulative source references", [] {
        for (bool reverse : {false, true}) {
            TempDir dir;
            const auto root = dir.path / "pack", tags = root / "data/probe/tags/function";
            write(root / "pack.mcmeta", meta(81));
            const auto load = [&] { return data::DataPacks::load(bundle(), {{}, {root}}, lookup); };
            const auto name = [&](int i) { return std::format("t{:02}", reverse ? i : 32 - i); };
            write(tags / (name(0) + ".json"), R"({"values":[]})");
            for (int i = 1; i <= 32; ++i) {
                write(tags / (name(i) + ".json"), std::format(R"({{"values":["#probe:{}"]}})", name(i - 1)));
                if (i == 31) require(load().has_value(), "32 levels fit");
            }
            const auto deep = load();
            require(!deep && deep.error().contains("nesting"), "33 levels refused in either order");
        }
        TempDir dir;
        const auto root = dir.path / "pack";
        write(root / "pack.mcmeta", meta(81));
        write(root / "data/minecraft/function/x.mcfunction", "# valid");
        std::string body = R"({"values":["x")";
        for (int i = 0; i < 65536; ++i) body += R"(,"x")";
        write(root / "data/probe/tags/function/demo.json", body + "]}");
        const auto large = data::DataPacks::load(bundle(), {{}, {root}}, lookup);
        require(!large && large.error().contains("function tag limit"), "duplicates count before deduplication");
    });

    suite.run("external structures preserve binary bytes through overlays, filters and replacements", [] {
        TempDir dir;
        const auto low = dir.path / "low", middle = dir.path / "middle", top = dir.path / "top";
        const auto archive = dir.path / "middle.zip";
        const auto manifest = R"({"pack":{"pack_format":61,"supported_formats":[61,81]},
            "overlays":{"entries":[{"directory":"eight","formats":81}]}})";
        write(low / "pack.mcmeta", manifest);
        write(low / "data/probe/structure/demo.nbt", "replaced");
        write(low / "data/probe/structure/hide.nbt", "filtered");
        write(low / "data/probe/structures/old.nbt", "ignored");
        write(low / "data/probe/worldgen/structure/demo.json", "{}");
        write(top / "pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]},
            "filter":{"block":[{"namespace":"probe","path":"structure/hide\\.nbt"}]}})");
        write(top / "data/probe/structure/demo.json", "decoy");
        write(top / "data/other/structure/hide.nbt", "kept");
        // Hand-written NBT compounds with one byte field. The pack loader is
        // responsible only for transporting the original binary content.
        const std::string first("\x0a\0\0\x01\0\x01x\xff\0", 9), second("\x0a\0\0\x01\0\x01x\x80\0", 9);
        const std::vector<std::pair<std::string, std::string>> files{
            {"pack.mcmeta", manifest},
            {"data/probe/structure/demo.nbt", first},
            {"data/probe/structure/path/child.nbt", second},
            {"eight/data/probe/structure/path/child.nbt", first},
            {"data/probe/recipe/other.nbt", "ignored"}};
        for (const auto& [name, value] : files) write(middle / name, value);
        for (bool compressed : {false, true}) {
            const auto bytes = make_zip(files, compressed);
            std::ofstream(archive, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                            static_cast<std::streamsize>(bytes.size()));
            for (auto version : {"java-1.21.4", "java-1.21.8"}) {
                const auto& b = **circuit::contracts::BundleRegistry::select_for_simulation(version);
                for (const auto& src : {middle, archive}) {
                    const auto result = data::DataPacks::load(b, {{}, {low, src, top}}, lookup).value();
                    const auto* found = result.resources("structure");
                    require(found && found->size() == 3 && found->at("probe:demo") == first &&
                            found->at("probe:path/child") == (b.protocol == 772 ? first : second) &&
                            found->at("other:hide") == "kept", "filters, namespace, path and binary body");
                    const auto* json = result.resources("worldgen/structure");
                    require(json && json->at("probe:demo") == "{}" && !result.resources("structures") &&
                            result.packs().at(1).files == 2, "independent worldgen registry and singular directory");
                }
            }
        }
    });

    suite.run("legacy directory digests stay stable without structure templates", [] {
        TempDir dir;
        write(dir.path / "pack.mcmeta", meta(81));
        write(dir.path / "data/probe/recipe/kept.json", "{}");
        const auto load = [&] { return data::DataPacks::load(bundle(), {{}, {dir.path}}, lookup).value(); };
        const auto plain = load();
        require(!plain.resources("structure") &&
                plain.packs().front().sha256 == "9f453e99ceac4bb77508d8c9d3d51ab8e00b0299a11f4d61f757c18ec1dcbb8b",
                "unchanged JSON-only identity");
        write(dir.path / "data/probe/function/read.mcfunction", "# legacy\n");
        require(load().packs().front().sha256 == "4587dc73ce37d5c477d7091e174a5c419e9a82d1c92bd16da6507483e8cfa81e",
                "unchanged function identity");
    });

    suite.run("external structures have framed directory fingerprints", [] {
        TempDir dir;
        write(dir.path / "pack.mcmeta", meta(81));
        write(dir.path / "data/probe/recipe/kept.json", "{}");
        const auto load = [&] { return data::DataPacks::load(bundle(), {{}, {dir.path}}, lookup).value(); };
        const auto file = dir.path / "data/probe/structure/a.nbt";
        const std::string body("A\0\xff", 3), other = "data/probe/structure/b.nbt";
        write(file, body);
        const auto first = load();
        require(first.packs().front().sha256 == "de441ecdf42d848caccdfa702352c81f930a9925e42f919017f3b375b17d4a04",
                "path and complete length-prefixed payload");
        write(file, body + '\0' + other + '\0' + "B");
        const auto joined = load().fingerprint();
        write(file, body);
        write(dir.path / other, "B");
        require(first.fingerprint() != joined && joined != load().fingerprint(), "embedded NUL cannot imitate another file");
    });

    suite.run("external structures reject ambiguous names and directory links", [] {
        TempDir dir;
        const auto archive = dir.path / "names.zip";
        const auto reject = [&](const std::string& name) {
            const auto bytes = make_zip({{"pack.mcmeta", meta(81)}, {"data/probe/structure/a.nbt", "a"}, {name, "b"}}, false);
            std::ofstream(archive, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                            static_cast<std::streamsize>(bytes.size()));
            const auto loaded = data::DataPacks::load(bundle(), {{}, {archive}}, lookup);
            require(!loaded && loaded.error().contains("structure path"), name);
        };
        for (auto name : {"data/probe/structure/a.nbt", "data/probe/structure/.nbt", "data/probe/structure/./a.nbt",
                          "data/probe/structure/../a.nbt", "data/probe/structure/a//b.nbt", "data/probe/structure/A.nbt",
                          "data/probe/structure/a:b.nbt", "data//structure/a.nbt", "data/../structure/a.nbt"})
            reject(name);
        reject("data/probe/structure/" + std::string(251, 'a') + ".nbt");
        const auto root = dir.path / "source", link = root / "data/probe/structure/link.nbt";
        write(root / "pack.mcmeta", meta(81));
        write(dir.path / "outside", "hidden");
        fs::create_directories(link.parent_path());
        fs::create_symlink(dir.path / "outside", link);
        const auto result = data::DataPacks::load(bundle(), {{}, {root}}, lookup);
        require(!result && result.error().contains("symlink"), "reject template symlinks");
    });

    suite.run("external structures bound individual files and totals across pack replacements", [] {
        TempDir dir;
        const auto archive = dir.path / "large.zip", root = dir.path / "root";
        const std::string full(2u << 20, 'x'), key = "data/probe/structure/0.nbt";
        const auto store = [&](const std::vector<std::pair<std::string, std::string>>& files) {
            const auto bytes = make_zip(files, true);
            std::ofstream(archive, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                            static_cast<std::streamsize>(bytes.size()));
        };
        write(root / "pack.mcmeta", meta(81));
        write(root / key, full + 'x');
        store({{"pack.mcmeta", meta(81)}, {key, full + 'x'}});
        for (const auto& source : {root, archive}) {
            const auto result = data::DataPacks::load(bundle(), {{}, {source}}, lookup);
            require(!result && result.error().contains("2097152"), "2 MiB per file after ZIP decompression");
        }
        write(root / key, full);
        std::vector<std::pair<std::string, std::string>> files{{"pack.mcmeta", meta(81)}};
        for (int i = 0; i < 7; ++i) files.emplace_back(std::format("data/probe/structure/{}.nbt", i), full);
        store(files);
        const auto stack = [&] { return data::DataPacks::load(bundle(), {{}, {archive, root}}, lookup); };
        const auto result = stack().value();
        const auto* entries = result.resources("structure");
        require(entries && entries->size() == 7 && entries->at("probe:0") == full, "16 MiB including the replaced entry");
        write(root / "data/probe/structure/extra.nbt", "x");
        const auto over = stack();
        require(!over && over.error().contains("structure source budget"), "aggregate stack limit");
    });

    suite.run("external structures count small files across the entire stack", [] {
        TempDir dir;
        const auto archive = dir.path / "many.zip", root = dir.path / "root";
        std::vector<std::pair<std::string, std::string>> files{{"pack.mcmeta", meta(81)}};
        for (int i = 0; i < 4096; ++i) files.emplace_back(std::format("data/p/structure/{}.nbt", i), "x");
        const auto bytes = make_zip(files, false);
        std::ofstream(archive, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                        static_cast<std::streamsize>(bytes.size()));
        const auto loaded = data::DataPacks::load(bundle(), {{}, {archive}}, lookup).value();
        const auto* found = loaded.resources("structure");
        require(found && found->size() == 4096, "full file count accepted");
        write(root / "pack.mcmeta", meta(81));
        write(root / "data/p/structure/0.nbt", "x");
        const auto over = data::DataPacks::load(bundle(), {{}, {archive, root}}, lookup);
        require(!over && over.error().contains("structure source budget"), "file count cannot reset at a pack boundary");
    });

    suite.run("external function files select one text through overlays, filters and pack order", [] {
        TempDir dir;
        const auto low = dir.path / "low", pack = dir.path / "middle", top = dir.path / "top";
        const auto archive = dir.path / "middle.zip";
        const auto manifest = R"({"pack":{"pack_format":61,"supported_formats":[61,81]},
            "overlays":{"entries":[{"directory":"eight","formats":81}]}})";
        write(low / "pack.mcmeta", manifest);
        write(low / "data/probe/function/demo.mcfunction", "# replaced");
        write(low / "data/probe/function/hide.mcfunction", "# filtered");
        write(low / "data/probe/functions/legacy.mcfunction", "# not the function directory");
        write(top / "pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]},
            "filter":{"block":[{"namespace":"probe","path":"function/hide\\.mcfunction"}]}})");
        write(top / "data/probe/function/demo.json", "setblock 1 0 0 air");
        const std::vector<std::pair<std::string, std::string>> files{
            {"pack.mcmeta", manifest},
            {"data/probe/function/demo.mcfunction", "function probe:dir/child\n"},
            {"data/probe/function/dir/child.mcfunction", "setblock 1 1 1 stone\n"},
            {"eight/data/probe/function/dir/child.mcfunction", "setblock 1 1 1 dirt\n"}};
        for (const auto& [name, text] : files) write(pack / name, text);
        const auto bytes = make_zip(files, true);
        std::ofstream(archive, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                        static_cast<std::streamsize>(bytes.size()));
        for (auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **circuit::contracts::BundleRegistry::select_for_simulation(version);
            for (const auto& middle : {pack, archive}) {
                const auto result = data::DataPacks::load(b, {{}, {low, middle, top}}, lookup).value();
                const auto* found = result.resources("function");
                require(found && found->size() == 2 && found->at("probe:demo") == "function probe:dir/child\n" &&
                        found->at("probe:dir/child") == (b.protocol == 772 ? "setblock 1 1 1 dirt\n" : "setblock 1 1 1 stone\n"),
                        "the selected function text is independent of the container");
            }
        }
    });

    suite.run("external function sources change directory identity and obey read limits", [] {
        TempDir dir;
        const auto root = dir.path / "plain", file = root / "data/probe/function/test.mcfunction";
        write(root / "pack.mcmeta", meta(81));
        const auto load = [&] { return data::DataPacks::load(bundle(), {{}, {root}}, lookup); };
        const auto empty = load().value();
        write(file, "setblock 1 1 1 stone\n");
        const auto first = load().value();
        write(file, "setblock 1 1 1 dirt\n");
        require(!empty.resources("function") && empty.fingerprint() != first.fingerprint() &&
                first.fingerprint() != load().value().fingerprint(), "identity covers function content");
        const std::string part = "setblock 1 1 1 stone";
        const std::string tail = "setblock 1 1 1 air";
        const std::string other = "data/probe/function/zz.mcfunction";
        write(file, part + '\0' + other + '\0' + tail);
        const auto joined = load().value().fingerprint();
        write(file, part);
        write(root / other, tail);
        require(joined != load().value().fingerprint(), "NUL in a disabled function cannot imitate a second file");
        const std::string large((16u << 20) + 1, '#');
        write(file, large);
        require(!load(), "refuse oversized directory source");
        const auto archive = dir.path / "too-large.zip";
        const auto bytes = make_zip({{"pack.mcmeta", meta(81)}, {"data/probe/function/test.mcfunction", large}}, true);
        std::ofstream(archive, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                        static_cast<std::streamsize>(bytes.size()));
        require(!data::DataPacks::load(bundle(), {{}, {archive}}, lookup), "refuse oversized ZIP source");
    });

    suite.run("skipping a winning resource names its pack and overlay and keeps the stack identity", [] {
        TempDir dir;
        const auto base = dir.path / "base", high = dir.path / "high", archive = dir.path / "high.zip";
        write(base / "pack.mcmeta", meta(81));
        const std::string path = "data/t/loot_table/sub/gift.json";
        write(base / path, "{}");
        const std::vector<std::pair<std::string, std::string>> files{
            {"pack.mcmeta", R"({"pack":{"pack_format":81},"overlays":{"entries":[{"formats":81,"directory":"extra"}]}})"},
            {path, "{}"}, {"extra/" + path, "{"}, {"data/t/loot_table/keep.json", "{}"}};
        for (const auto& [file, text] : files) write(high / file, text);
        const auto zip = make_zip(files, true);
        std::ofstream(archive, std::ios::binary).write(reinterpret_cast<const char*>(zip.data()), static_cast<std::streamsize>(zip.size()));
        for (const auto& pack : {high, archive}) {
            auto stack = data::DataPacks::load(bundle(), {{}, {base, pack}}, lookup).value();
            const auto fingerprint = stack.fingerprint();
            stack.skip_resource("loot_table", "t:sub/gift", "invalid JSON");
            const auto& tables = *stack.resources("loot_table");
            require(!tables.contains("t:sub/gift") && tables.contains("t:keep"), "neither lower file returns");
            require(stack.fingerprint() == fingerprint && stack.packs().back().files == 2, "source identity");
            require(stack.notes() == std::vector{std::format("Skipping file/{} (extra/{}): invalid JSON",
                                                             pack.filename().string(), path)}, "actual file");
        }
    });

    suite.run("format overlays select one file per path before merging directory and ZIP packs", [] {
        // The two releases pick different top layers. Multiple matching layers,
        // partial layers and pack order are observable through loot and block tags.
        TempDir dir;
        const auto before = dir.path / "before", middle = dir.path / "middle", after = dir.path / "after";
        const auto archive = dir.path / "middle.zip";
        const auto base = meta(61, R"(, "supported_formats": [61, 81])");
        const auto manifest = R"({"pack":{"pack_format":61,"description":"test","supported_formats":[61,81]},
            "overlays":{"entries":[
                {"formats":{"min_inclusive":61,"max_inclusive":81},"directory":"common"},
                {"formats":[61,81],"directory":"ordered"},
                {"formats":61,"directory":"four"},
                {"formats":81,"directory":"eight"},
                {"formats":[61,81],"directory":"absent"}
            ]}})";
        write(before / "pack.mcmeta", base);
        write(after / "pack.mcmeta", base);
        for (auto tag : {"stack", "reset"}) {
            const auto path = std::format("data/probe/tags/block/{}.json", tag);
            write(before / path, R"({"values":["copper_block"]})");
            write(after / path, R"({"values":["clay"]})");
        }
        write(after / "data/probe/loot_table/tail_wins.json", R"({"marker":"clay"})");
        std::vector<std::pair<std::string, std::string>> files{{"pack.mcmeta", manifest}};
        // ZIP order deliberately differs from priority.
        const auto layer = [&](std::string prefix, std::string marker, bool versioned) {
            const auto path = prefix + "data/probe/";
            const auto loot = std::format(R"({{"marker":"{}"}})", marker);
            const auto tag = std::format(R"({{"values":["{}"]}})", marker);
            files.emplace_back(path + "loot_table/stack.json", loot);
            files.emplace_back(path + "loot_table/tail_wins.json", loot);
            files.emplace_back(path + "tags/block/stack.json", tag);
            files.emplace_back(path + "tags/block/reset.json", std::format(R"({{"replace":{},"values":["{}"]}})", versioned, marker));
            if (versioned) files.emplace_back(path + "tags/block/layer_only.json", tag);
            else files.emplace_back(path + "tags/block/ordered.json", tag);
            if (prefix.empty() || prefix == "common/") files.emplace_back(path + "tags/block/fallback.json", tag);
            if (prefix.empty()) files.emplace_back(path + "tags/block/root_only.json", tag);
        };
        layer("eight/", "iron_block", true);
        layer("four/", "gold_block", true);
        layer("ordered/", "diamond_block", false);
        layer("common/", "dirt", false);
        layer("", "stone", false);
        for (const auto& [path, text] : files) write(middle / path, text);
        const auto zip = make_zip(files, true);
        std::ofstream(archive, std::ios::binary).write(reinterpret_cast<const char*>(zip.data()), static_cast<std::streamsize>(zip.size()));
        const auto all = [](std::string_view, std::string_view) -> std::optional<bool> { return true; };
        for (auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **circuit::contracts::BundleRegistry::find(version);
            const std::string top = b.game_version == "1.21.4" ? "gold_block" : "iron_block";
            for (const auto& path : {middle, archive}) {
                const auto packs = data::DataPacks::load(b, {{}, {before, path, after}}, all);
                require(packs.has_value(), packs ? "" : packs.error());
                require(packs->packs().size() == 3 && packs->packs()[1].files == 8, "effective files count once");
                const auto check = [&](std::string name, std::vector<std::string> expected) {
                    const auto* values = packs->ordered_tag("block", "probe:" + name);
                    require(values && *values == expected, std::format("{} {} {}", version, path.string(), name));
                };
                check("stack", {"minecraft:copper_block", "minecraft:" + top, "minecraft:clay"});
                check("reset", {"minecraft:" + top, "minecraft:clay"});
                check("ordered", {"minecraft:diamond_block"});
                check("fallback", {"minecraft:dirt"});
                check("root_only", {"minecraft:stone"});
                check("layer_only", {"minecraft:" + top});
                const auto* loot = packs->resources("loot_table");
                require(loot && loot->at("probe:stack") == std::format(R"({{"marker":"{}"}})", top), "versioned resource wins");
                require(loot->at("probe:tail_wins") == R"({"marker":"clay"})", "later packs keep precedence");
            }
        }
    });

    suite.run("overlay-only packs skip inactive files and fingerprint the effective directory", [] {
        TempDir dir;
        write(dir.path / "pack.mcmeta", R"({"pack":{"pack_format":81},"overlays":{"entries":[
            {"formats":61,"directory":"old"},{"formats":81,"directory":"current"}]}})");
        const auto load = [&] { return data::DataPacks::load(bundle(), {{}, {dir.path}}, lookup); };
        const auto path = "data/minecraft/tags/block/one.json";
        write(dir.path / "old" / path, "invalid");
        write(dir.path / "current" / path, R"({"values":["stone"]})");
        const auto first = load().value();
        require(first.packs()[0].files == 1 && first.tag("block", "one"), "no base data directory required");
        write(dir.path / path, "invalid");
        require(load().value().fingerprint() == first.fingerprint(), "a shadowed file is not parsed or hashed");
        write(dir.path / "current" / path, R"({"values":["sand"]})");
        require(load().value().fingerprint() != first.fingerprint(), "selected data affects the directory digest");
        fs::create_directory_symlink(dir.path / "old", dir.path / "current/data/loop");
        const auto linked = load();
        require(!linked && linked.error().contains("symlink in overlay"), "refuse symlinks in overlays");
    });

    suite.run("pack filters search namespaces and paths independently across lower packs", [] {
        TempDir dir;
        const auto before = dir.path / "before", by_name = dir.path / "name", by_path = dir.path / "path.zip";
        const auto middle = dir.path / "joint", after = dir.path / "after";
        const auto header = R"({"pack":{"pack_format":61,"supported_formats":[61,81]},
            "overlays":{"entries":[{"directory":"layer","formats":[61,81]}]})";
        write(before / "pack.mcmeta", std::string(header) + "}");
        write(after / "pack.mcmeta", std::string(header) + "}");
        const auto filter = [&](std::string_view rules) {
            return std::string(header) + R"(,"filter":{"block":[)" + std::string(rules) + "]}}";
        };
        write(by_name / "pack.mcmeta", filter(R"({"namespace":"^hide$"})"));
        const auto zip = make_zip({{"pack.mcmeta", filter(R"({"path":"tags/block/only\\.json$"})")}}, true);
        std::ofstream(by_path, std::ios::binary).write(reinterpret_cast<const char*>(zip.data()), static_cast<std::streamsize>(zip.size()));
        write(middle / "pack.mcmeta", filter(R"(
            {"namespace":"probe","path":"^tags/block/c.t\\.json$"},
            {"namespace":"other","path":"^loot_table/ot.+\\.json$"},
            {"namespace":"other","path":"part"},
            {"namespace":"other","path":".*/simm?\\.json$"}
        )"));
        for (auto name : {"probe", "probeextra", "other", "hide", "outside"}) {
            for (auto key : {"cut", "other", "partial", "sim", "simm", "only", "keep"}) {
                const auto base = before / "layer/data" / name;
                write(base / "tags/block" / std::format("{}.json", key), R"({"values":["stone"]})");
                write(base / "loot_table" / std::format("{}.json", key), "{}");
            }
        }
        write(middle / "layer/data/probe/tags/block/sim.json", R"({"values":["dirt"]})");
        write(after / "layer/data/probe/tags/block/sim.json", R"({"values":["sand"]})");
        write(before / "data/probe/tags/block/part.json", "invalid hidden tag");
        for (auto id : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **circuit::contracts::BundleRegistry::find(id);
            const auto load = [&] { return data::DataPacks::load(b, {{}, {before, by_name, by_path, middle, after}}, lookup); };
            const auto packs = load();
            require(packs.has_value(), packs ? "" : packs.error());
            require(packs->resources("loot_table") != nullptr, "unfiltered loot resources remain");
            const auto& loot = *packs->resources("loot_table");
            for (std::string name : {"probe:", "probeextra:", "other:"}) {
                require(!packs->tag("block", name + "cut") && loot.contains(name + "cut"), "path starts after namespace");
                require(!loot.contains(name + "other") && packs->tag("block", name + "other"), "matches may cross rules");
                require(!packs->tag("block", name + "partial") && !loot.contains(name + "partial"), "unanchored substring search");
                require(!packs->tag("block", name + "simm") && !loot.contains(name + "sim"), "optional and repeated terms");
            }
            require(packs->tag("block", "outside:cut") && loot.contains("outside:other"), "unmatched namespace");
            require(!packs->tag("block", "hide:keep") && !loot.contains("hide:keep"), "omitted path matches all paths");
            require(!packs->tag("block", "outside:only") && loot.contains("outside:only"), "omitted namespace in ZIP filter");
            const auto* sim = packs->ordered_tag("block", "probe:sim");
            require(sim && *sim == std::vector<std::string>{"minecraft:dirt", "minecraft:sand"}, "own and later tag layers survive");
            write(by_name / "pack.mcmeta", filter("")); // Empty rule list does nothing.
            const auto again = load().value();
            require(again.tag("block", "hide:keep") && again.fingerprint() != packs->fingerprint(), "filter-only pack affects the fingerprint");
            write(by_name / "pack.mcmeta", filter(R"({"namespace":"^hide$"})"));
        }
    });

    suite.run("pack filters match character classes against both releases' resources", [] {
        TempDir dir;
        const auto lower = dir.path / "lower", upper = dir.path / "upper.zip";
        write(lower / "pack.mcmeta", meta(61, R"(, "supported_formats":[61,81])"));
        // Both servers were probed with block tags and loot of the same names.
        struct Observation { std::string_view name; bool visible_tag, visible_loot; };
        constexpr Observation cases[] = {
            {"num1", false, false}, {"num3", true, false}, {"num12", false, false},
            {"not2", true, true}, {"not5", false, true}, {"notx", false, false},
            {"word9", false, true}, {"word-", true, false}, {"word_", false, true},
            {"punct.", false, false}, {"punct-", false, false}, {"punctx", true, true},
            {"sub/a", false, true}, {"sub/a/b", true, true}, {"sep_4", false, true},
            {"sepz", true, false}, {"space3", true, false}, {"hex4", false, true}, {"u8", true, false},
        };
        constexpr std::string_view namespaces[]{"dir9", "der4", "zip9", "zipx", "dira", "zipa"};
        for (const auto ns : namespaces)
            for (const auto& c : cases) {
                write(lower / std::format("data/{}/tags/block/{}.json", ns, c.name), R"({"values":["stone"]})");
                write(lower / std::format("data/{}/loot_table/{}.json", ns, c.name), "{}");
            }
        const auto filters = R"({"pack":{"pack_format":61,"supported_formats":[61,81]},"filter":{"block":[
            {"namespace":"^d[ie]r\\d$","path":"^tags/block/num[0-2]+\\.json$"},
            {"namespace":"^zip[^a-c]$","path":"^loot_table/num\\d+\\.json$"},
            {"namespace":"^dir9$","path":"^tags/block/not[^0-2]\\.json$"},
            {"namespace":"^dir9$","path":"^loot_table/not\\D\\.json$"},
            {"namespace":"^dir9$","path":"^tags/block/word\\w+\\.json$"},
            {"namespace":"^dir9$","path":"^loot_table/word[\\W]+\\.json$"},
            {"namespace":"^dir9$","path":"^tags/block/punct[.\\-]+[.]json$"},
            {"namespace":"^dir9$","path":"^loot_table/punct[-.]+\\.json$"},
            {"namespace":"^dir9$","path":"^tags/block/sub/[^/]+\\.json$"},
            {"namespace":"^dir9$","path":"^tags/block/sep[\\d_a-c]+\\.json$"},
            {"namespace":"^dir9$","path":"^loot_table/sep[^_\\d]+\\.json$"},
            {"namespace":"^dir9$","path":"^tags/block/space\\s\\.json$"},
            {"namespace":"^dir9$","path":"^loot_table/space\\S\\.json$"},
            {"namespace":"^dir9$","path":"^tags/block/hex[\\x31-\\x35]\\.json$"},
            {"namespace":"^dir9$","path":"^loot_table/u\\u0038\\.json$"}
        ]}})";
        const auto zip = make_zip({{"pack.mcmeta", filters}}, true);
        std::ofstream(upper, std::ios::binary).write(reinterpret_cast<const char*>(zip.data()), static_cast<std::streamsize>(zip.size()));
        for (auto id : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **circuit::contracts::BundleRegistry::find(id);
            const auto packs = data::DataPacks::load(b, {{}, {lower, upper}}, lookup);
            require(packs.has_value(), packs ? "" : packs.error());
            const auto* loot = packs->resources("loot_table");
            require(loot != nullptr, "unfiltered entries remain");
            for (const auto ns : namespaces)
                for (const auto& c : cases) {
                    const bool filtered = ns == "dir9" || ns == "der4" || ns == "zip9" || ns == "zipx";
                    const auto key = std::format("{}:{}", ns, c.name);
                    require(bool(packs->tag("block", key)) == (!filtered || c.visible_tag), "tag " + key);
                    require(loot->contains(key) == (!filtered || c.visible_loot), "loot " + key);
                }
        }
    });

    suite.run("configuration tags bind dialog names only after filters and overrides", [] {
        TempDir dir;
        const auto base = dir.path / "base", cut = dir.path / "cut", extra = dir.path / "extra";
        write(base / "pack.mcmeta", meta(81));
        write(cut / "pack.mcmeta", R"({"pack":{"pack_format":81},"filter":{"block":[{"path":"^dialog/"}]}})");
        write(extra / "pack.mcmeta", meta(81));
        const auto dialog = "data/minecraft/dialog/quick_actions.json", tag = "data/a/tags/dialog/choices.json";
        write(base / dialog, "{}");
        write(base / tag, R"({"values":["quick_actions"]})");
        const data::RegistryLookup dialogs = [](auto registry, auto entry) -> std::optional<bool> {
            return registry == "dialog" && (entry.empty() || entry == "minecraft:quick_actions");
        };
        const auto load = [&] { return data::DataPacks::load(bundle(), {{}, {base, cut, extra}}, dialogs); };
        const auto required = load();
        require(!required && required.error().contains("minecraft:quick_actions"), "a filtered required entry fails resolution");
        write(base / tag, R"({"values":[{"id":"quick_actions","required":false}]})");
        const auto optional = load();
        require(optional && optional->ordered_tag("dialog", "a:choices") && optional->ordered_tag("dialog", "a:choices")->empty(),
                "a filtered optional entry is absent");
        write(extra / dialog, "{}");
        const auto restored = load();
        require(restored && restored->ordered_tag("dialog", "a:choices") &&
                *restored->ordered_tag("dialog", "a:choices") == std::vector<std::string>{"minecraft:quick_actions"},
                "a later pack can restore a known resource");
        write(extra / "data/minecraft/dialog/unknown.json", "{}");
        write(base / tag, R"({"values":["unknown"]})");
        const auto added = load();
        require(added && added->ordered_tag("dialog", "a:choices") &&
                *added->ordered_tag("dialog", "a:choices") == std::vector<std::string>{"minecraft:unknown"},
                "a pack adds entries to the dialog registry, whatever the static lookup lists");
        write(base / tag, R"({"values":["missing"]})");
        const auto unknown = load();
        require(!unknown && unknown.error().contains("minecraft:missing"), "no pack defines the entry");
    });

    suite.run("pack filters search with groups, alternatives, counts and nested classes", [] {
        TempDir dir;
        const auto upper = dir.path / "upper";
        const std::vector<std::string> names{"a", "ab", "abc", "aabb", "stone_axe", "iron_axe", "gold_hoe", "x1", "x12", "x123", "deep/stone"};
        for (const auto& name : names) write(dir.path / "low/data/lab/recipe" / (name + ".json"), "{}");
        write(dir.path / "low/pack.mcmeta", meta(81));
        struct Case { std::string pattern; std::vector<std::string> hidden; };
        for (const auto& [pattern, hidden] : std::vector<Case>{
                 {"recipe/(stone|iron)_axe", {"stone_axe", "iron_axe"}},
                 {"/(stone|gold)", {"stone_axe", "gold_hoe", "deep/stone"}},
                 {R"(^recipe/x[0-9]{2}\\.)", {"x12"}},
                 {"^recipe/x[0-9]{2,}", {"x12", "x123"}},
                 {R"(/x[0-9]{1,2}\\.json$)", {"x1", "x12"}},
                 {R"(/(?:a|ab)\\.)", {"a", "ab"}},
                 {R"(/(a+b+)+\\.)", {"ab", "aabb"}},
                 {R"(/(a*)*c?b*?\\.)", {"a", "ab", "aabb"}},
                 {R"(/[a-c&&[^c]]+\\.)", {"a", "ab", "aabb"}},
                 {R"(/[a[bc]]+\\.)", {"a", "ab", "abc", "aabb"}},
                 {"(^recipe/a|hoe).json", {"a", "gold_hoe"}},
                 {"q||b", names},
                 {"$^", {}}}) {
            write(upper / "pack.mcmeta", R"({"pack":{"pack_format":81},"filter":{"block":[{"path":")" + pattern + R"("}]}})");
            const auto packs = data::DataPacks::load(bundle(), {{}, {dir.path / "low", upper}}, lookup);
            require(packs.has_value(), packs ? "" : pattern + ": " + packs.error());
            const auto* recipes = packs->resources("recipe");
            for (const auto& name : names)
                require((recipes && recipes->contains("lab:" + name)) != std::ranges::contains(hidden, name), pattern + " and " + name);
        }
    });

    suite.run("pack filters reject malformed rules, unsupported expressions and excess work", [] {
        TempDir dir;
        const auto lower = dir.path / "lower.zip", upper = dir.path / "upper";
        const auto zip = make_zip({{"pack.mcmeta", meta(81)}, {"data/test/loot_table/" + std::string(2300, 'a') + ".json", "{}"}}, false);
        std::ofstream(lower, std::ios::binary).write(reinterpret_cast<const char*>(zip.data()), static_cast<std::streamsize>(zip.size()));
        const auto refused = [&](std::string rules, std::string_view why) {
            write(upper / "pack.mcmeta", R"({"pack":{"pack_format":81},"filter":{"block":)" + rules + "}}");
            const auto r = data::DataPacks::load(bundle(), {{}, {lower, upper}}, lookup);
            require(!r && r.error().contains(why), r ? "unexpected filter acceptance" : r.error());
        };
        refused("{}", "must be an array");
        refused("[null]", "must be an object");
        refused(R"([{"typo":"a"}])", "unknown filter.block field");
        refused(R"([{"path":42}])", "pattern must be a string");
        const auto rule = [](std::string expr) { return R"({"path":")" + expr + R"("})"; };
        for (auto pattern : {"[]", "[^]", "[abc", "[z-a]", "[a&&]", "[&&a]", "[a[b]", R"([a-\\d])", R"([\\w-z])", R"(\\x80)", R"(\\u00gg)",
                             R"(\\x4)", R"(\\p{Digit})", R"([\\q])", "[ab]++", "a{2", "a{3,2}", "a**", "(a", "a)", "(", "*a", R"(\\1)", "(?=a)", "(?>a)"})
            refused("[" + rule(pattern) + "]", "unsupported filter pattern");
        refused("[" + rule(std::string(257, 'x')) + "]", "exceeds 256 bytes");
        refused("[" + rule("(a{100}){100}") + "]", "too long with its repetitions");
        std::string rules = "[";
        for (int i = 0; i < 128; ++i) rules += (i ? "," : "") + rule(std::string(256, 'x'));
        refused(rules + ",{}]", "exceeds 128 entries");
        refused(rules + "]", "filter matching budget exceeded");

        // The same byte length in a class compiles to one atom per rule.
        const auto one_class = rule("[" + std::string(254, 'x') + "]");
        rules = "[";
        for (int i = 0; i < 128; ++i) rules += (i ? "," : "") + one_class;
        write(upper / "pack.mcmeta", R"({"pack":{"pack_format":81},"filter":{"block":)" + rules + "]}}");
        const auto loaded = data::DataPacks::load(bundle(), {{}, {lower, upper}}, lookup);
        require(loaded && loaded->resources("loot_table"), "class length is bounded separately from matching work");
        refused("[" + rule("[" + std::string(255, 'x') + "]") + "]", "exceeds 256 bytes");
    });

    suite.run("a pack of another format loads with a note and a broken description is told apart", [] {
        TempDir dir;
        write(dir.path / "old/pack.mcmeta", meta(4));
        write(dir.path / "old/data/lab/recipe/x.json", "{}");
        const auto packs = data::DataPacks::load(bundle(), {{}, {dir.path / "old"}}, lookup);
        require(packs && packs->resources("recipe")->contains("lab:x") && std::ranges::any_of(packs->notes(), [](const auto& note) {
            return note.contains("data pack format 4 does not include 1.21.8's format 81");
        }), "the official servers only warn in the pack list");
        write(dir.path / "torn/pack.mcmeta", "{");
        write(dir.path / "bare/pack.mcmeta", "{}");
        require(data::readable_pack(dir.path / "old", bundle()) && !data::readable_pack(dir.path / "torn", bundle()) &&
                !data::readable_pack(dir.path / "bare", bundle()) && !data::readable_pack(dir.path / "none", bundle()), "readable");
    });

    suite.run("invalid packs are refused", [] {
        TempDir dir;
        const auto refused = [&](std::string_view what, const std::vector<std::pair<std::string, std::string>>& files) {
            const auto p = dir.path / std::format("p{}", std::hash<std::string_view>{}(what));
            for (const auto& [path, text] : files) write(p / path, text);
            const auto r = data::DataPacks::load(bundle(), {{}, {p}}, lookup);
            require(!r && r.error().find(what) != std::string::npos, std::format("expected `{}`, got `{}`", what, r ? "loaded" : r.error()));
        };
        refused("no pack.mcmeta", {{"data/minecraft/tags/block/x.json", R"({"values": []})"}});
        refused("overlays.entries must be an array", {{"pack.mcmeta", R"({"pack":{"pack_format":81},"overlays":{}})"}});
        for (auto name : {"", ".", "..", "../x", "/absolute", "sub/path"})
            refused("invalid overlay directory", {{"pack.mcmeta", std::format(
                R"({{"pack":{{"pack_format":81}},"overlays":{{"entries":[{{"formats":81,"directory":"{}"}}]}}}})", name)}});
        for (auto range : {"[81,61]", "[81]", "[61,true]", "{}", "81.2", "1e25", "null"})
            refused("invalid formats for overlay", {{"pack.mcmeta", std::format(
                R"({{"pack":{{"pack_format":81}},"overlays":{{"entries":[{{"formats":{},"directory":"other"}}]}}}})", range)}});
        // Both official servers start with these and leave the tags out
        // (phase3-20261223/packs/broken_packs, "start with tag: ...").
        const auto left_out = [&](std::string_view what, const std::string& text) {
            const auto p = dir.path / std::format("t{}", std::hash<std::string_view>{}(what));
            write(p / "pack.mcmeta", meta(81));
            write(p / "data/minecraft/tags/block/x.json", text);
            const auto r = data::DataPacks::load(bundle(), {{}, {p}}, lookup);
            require(r && !r->tag("block", "x") && r->notes().size() == 1 && r->notes().front().contains(what),
                    r ? "not left out" : r.error());
        };
        left_out("missing following references: minecraft:bedrock", R"({"values": ["minecraft:bedrock"]})");
        left_out("missing following references: #minecraft:x", R"({"values": ["#minecraft:x"]})");
        left_out("missing following references: #minecraft:none", R"({"values": ["#minecraft:none"]})");
        left_out("invalid JSON", R"({"values": [)");
        // A jar that is not the official one is refused by its SHA-1.
        const auto jar = make_zip({{"version.json", "{}"}}, false);
        std::ofstream(dir.path / "server.jar", std::ios::binary).write(reinterpret_cast<const char*>(jar.data()), static_cast<std::streamsize>(jar.size()));
        const auto r = data::DataPacks::load(bundle(), {dir.path / "server.jar", {}}, lookup);
        require(!r && r.error().find("is not the official 1.21.8 server jar") != std::string::npos, r ? "loaded" : r.error());
    });

    suite.run("built-in experiments require an official jar and a plain name", [] {
        TempDir dir;
        write(dir.path / "pack.mcmeta", meta(81));
        const auto no_jar = data::DataPacks::load(bundle(), {{}, {dir.path}}, lookup, "trade_rebalance");
        require(!no_jar && no_jar.error().contains("requires the official server jar"), "external pack cannot stand in for jar");
        const auto invalid = data::DataPacks::load(bundle(), {dir.path, {}}, lookup, "../trade_rebalance");
        require(!invalid && invalid.error().contains("invalid built-in pack name"), "refuse paths before reading the jar");
    });

    suite.run("tag diagnostics distinguish external files named after built-in packs", [] {
        TempDir dir;
        const auto vanilla = dir.path / "vanilla", trade = dir.path / "trade_rebalance";
        for (const auto& root : {vanilla, trade}) write(root / "pack.mcmeta", meta(81));
        write(vanilla / "data/test/tags/block/bad.json", "{");
        write(trade / "data/test/tags/block/missing.json", R"({"values":["#test:absent"]})");
        const auto check = [](const data::DataPacks& packs) {
            require(std::ranges::any_of(packs.notes(), [](const auto& line) {
                return line.starts_with("Couldn't read tag list test:bad in data pack file/vanilla:");
            }), "malformed file names its external pack");
            require(std::ranges::any_of(packs.notes(), [](const auto& line) {
                return line.contains("#test:absent (from file/trade_rebalance)");
            }), "missing reference names its external pack");
        };
        const auto ordinary = data::DataPacks::load(bundle(), {{}, {vanilla, trade}}, lookup).value();
        require(!ordinary.has_vanilla() && ordinary.builtin_experiment().empty(), "external names enable no features");
        check(ordinary);
        if (const auto* jar = circuit::test::official_jar("CIRCUIT_VANILLA_JAR_1_21_8")) {
            const auto all = [](std::string_view, std::string_view) -> std::optional<bool> { return true; };
            check(data::DataPacks::load(bundle(), {jar, {vanilla, trade}}, all, "trade_rebalance").value());
        }
    });

    suite.run("built-in experiments isolate each release and preserve pack precedence", [] {
        for (const auto& [id, variable] : {std::pair{"java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8"}, std::pair{"java-1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4"}}) {
            const char* jar = circuit::test::official_jar(variable);
            if (!jar) continue;
            const auto& b = **circuit::contracts::BundleRegistry::find(id);
            const auto all = [](std::string_view, std::string_view) -> std::optional<bool> { return true; };
            const auto base = data::DataPacks::load(b, {jar, {}}, all).value();
            require(base.packs().size() == 1 && !base.resources("datapacks") && base.builtin_experiment().empty(),
                    "nested packs are not vanilla resources");
            require(!base.tag("enchantment", "trades/desert_common"), "vanilla has no experimental trade tag");
            const auto* village = base.tag("worldgen/structure", "on_desert_village_maps");
            require(bool(village) == (b.game_version == "1.21.8"), "structure tag moved to vanilla after 1.21.4");
            const auto* chest = "minecraft:chests/abandoned_mineshaft";
            const auto& loot = base.resources("loot_table")->at(chest);
            std::set<std::string> fingerprints{base.fingerprint()};
            std::set<std::string> digests;
            for (std::string_view name : {"minecart_improvements", "redstone_experiments", "trade_rebalance"}) {
                const auto packs = data::DataPacks::load(b, {jar, {}}, all, name);
                require(packs.has_value(), packs ? "" : packs.error());
                require(packs->builtin_experiment() == name, "the verified nested pack is identified separately");
                require(packs->packs().size() == 2 && packs->packs()[0].sha256 == base.packs()[0].sha256 &&
                            packs->packs()[1].name == name, "exactly one selected built-in pack after vanilla");
                require(digests.insert(packs->packs()[1].sha256).second && fingerprints.insert(packs->fingerprint()).second,
                        "identity includes the feature declaration even without data files");
                if (name == "trade_rebalance") {
                    require(packs->tag("enchantment", "trades/desert_common") && packs->tag("worldgen/structure", "on_desert_village_maps"),
                            "trade tags visible in both versions");
                    const auto* providers = packs->resources("enchantment_provider");
                    require(providers && providers->contains("minecraft:trades/desert_armorer_boots_4"), "trade provider");
                    require(packs->resources("loot_table")->at(chest) != loot, "trade pack overrides vanilla loot");
                } else {
                    require(packs->packs()[1].files == 0 && packs->tags() == base.tags() &&
                                *packs->resources("loot_table") == *base.resources("loot_table"), "feature-only experiment");
                }
            }
            TempDir dir;
            write(dir.path / "pack.mcmeta", meta(b.schema.data_pack_format));
            write(dir.path / "data/minecraft/loot_table/chests/abandoned_mineshaft.json", "{}");
            write(dir.path / "data/minecraft/tags/enchantment/trades/desert_common.json", R"({"replace":true,"values":[]})");
            const auto user = data::DataPacks::load(b, {jar, {dir.path}}, all, "trade_rebalance").value();
            require(user.packs().size() == 3 && user.packs()[1].name == "trade_rebalance" && user.packs()[2].name == dir.path.filename(),
                    "external pack follows the built-in experiment");
            require(user.builtin_experiment() == "trade_rebalance", "inspection retains the underlying experiment with overrides");
            const auto* tag = user.tag("enchantment", "trades/desert_common");
            require(tag && tag->empty() && user.resources("loot_table")->at(chest) == "{}", "external pack has the last word");
            // Recorded by experiments/trade_rails and its neighbors: clients get the features in one order of their own.
            using Flags = std::vector<std::string>;
            for (const auto* selected : {"trade_rebalance+minecart_improvements", "minecart_improvements+trade_rebalance"})
                require(data::feature_flags(selected) == Flags{"minecraft:vanilla", "minecraft:trade_rebalance", "minecraft:minecart_improvements"}, selected);
            require(data::feature_flags("minecart_improvements+redstone_experiments") ==
                    Flags{"minecraft:redstone_experiments", "minecraft:vanilla", "minecraft:minecart_improvements"}, "dust before vanilla");
            const auto both = data::DataPacks::load(b, {jar, {dir.path}}, all, "trade_rebalance+minecart_improvements").value();
            require(both.packs().size() == 4 && both.packs()[1].name == "trade_rebalance" && both.packs()[2].name == "minecart_improvements" &&
                    both.packs()[3].name == dir.path.filename() && fingerprints.insert(both.fingerprint()).second,
                    "two built-in packs in their chosen order below the external one");
            require(both.resources("enchantment_provider")->contains("minecraft:trades/desert_armorer_boots_4"), "both packs are read");
            for (const auto* wrong : {"trade_rebalance+trade_rebalance", "trade_rebalance+", "+trade_rebalance", "trade_rebalance+unknown"})
                require(!data::DataPacks::load(b, {jar, {}}, all, wrong), "each known name once");
            const auto missing = data::DataPacks::load(b, {jar, {}}, all, "unknown");
            require(!missing && missing.error().contains("unknown built-in pack"), "unknown pack refused");
        }
    });

    // With the operator's official jars (optional: CIRCUIT_VANILLA_JAR_1_21_8,
    // CIRCUIT_VANILLA_JAR_1_21_4), the built-in pack loads.
    suite.run("the official built-in pack, when a jar is given", [] {
        for (const auto& [id, variable] : {std::pair{"java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8"}, std::pair{"java-1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4"}}) {
            const char* jar = circuit::test::official_jar(variable);
            if (!jar) {
                std::cout << std::format("  {} not set: the official {} pack is not checked\n", variable, id);
                continue;
            }
            const auto& b = **circuit::contracts::BundleRegistry::find(id);
            const auto all = [](std::string_view, std::string_view) -> std::optional<bool> { return true; };
            const auto packs = data::DataPacks::load(b, {jar, {}}, all);
            require(packs.has_value(), packs ? "" : packs.error());
            require(packs->resources("enchantment")->size() == 42 && packs->tag("block", "minecraft:mineable/pickaxe"), "contents");
            // The official server sends as many tags of each registry Circuit numbers (tests/fixtures/registries).
            std::ifstream in(std::format("{}/tests/fixtures/registries/{}.txt", CIRCUIT_SOURCE_DIR, id));
            std::size_t compared = 0;
            for (std::string line; std::getline(in, line);) {
                if (!line.starts_with("tags ")) continue;
                const auto first = line.find(' ', 5);
                const auto registry = line.substr(15, first - 15); // after "tags minecraft:"
                const auto count = std::stoul(line.substr(first + 1));
                const auto it = packs->tags().find(registry);
                if (it == packs->tags().end()) continue; // not a registry the server can number
                require(it->second.size() == count, std::format("{}: {} tags of {}, the official server sends {}", id, it->second.size(), registry, count));
                ++compared;
            }
            require(compared >= 10, std::format("{} tag registries compared", compared));
            std::cout << std::format("  {}: {} files, {} tag registries\n", id, packs->packs()[0].files, packs->tags().size());
        }
    });

    return suite.finish();
}
