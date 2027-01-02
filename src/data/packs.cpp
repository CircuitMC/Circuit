// SPDX-License-Identifier: AGPL-3.0-only
#include "pack_filter.hpp"
#include "structure_archive.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/data/zip.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <fstream>
#include <limits>
#include <openssl/evp.h>
#include <ranges>
#include <set>

namespace circuit::data {
namespace fs = std::filesystem;
using auth::Json;

// The ZIP directory holds offsets and a nonowning span. Moving the exact
// byte vector that backed open() preserves that span. There is no second
// open by filename and no retained decompressed NBT.
struct BuiltinStructures {
    std::vector<std::byte> storage;
    ZipArchive directory;
    std::map<std::string, std::size_t, std::less<>> paths;
    std::string release, digest;
    std::int32_t protocol{}, data_version{};
    BuiltinStructures(std::vector<std::byte>&& bytes, ZipArchive&& zip,
                      const contracts::VersionBundle& bundle, std::string_view sha)
        : storage(std::move(bytes)), directory(std::move(zip)), release(bundle.id), digest(sha),
          protocol(bundle.protocol), data_version(bundle.data_version) {}
    BuiltinStructures(const BuiltinStructures&) = delete;
    BuiltinStructures& operator=(const BuiltinStructures&) = delete;
};

namespace {
constexpr std::array<std::string_view, 15> known_tag_registries{
    "block", "item", "entity_type", "fluid", "game_event", "damage_type", "enchantment", "banner_pattern",
    "instrument", "painting_variant", "point_of_interest_type", "cat_variant", "dialog", "function", "worldgen/structure",
};

std::string hex_digest(std::span<const std::byte> bytes, const EVP_MD* md) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    EVP_Digest(bytes.data(), bytes.size(), out, &length, md, nullptr);
    std::string hex;
    for (unsigned i = 0; i < length; ++i) hex += std::format("{:02x}", out[i]);
    return hex;
}

std::expected<std::vector<std::byte>, std::string> read_file(const fs::path& p, std::size_t max = std::size_t{512} << 20) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return std::unexpected(std::format("cannot read {}", p.string()));
    in.seekg(0, std::ios::end);
    const auto size = static_cast<std::size_t>(in.tellg());
    if (size > max) return std::unexpected(std::format("{} is larger than {} bytes", p.string(), max));
    in.seekg(0);
    std::vector<std::byte> out(size);
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
    if (!in) return std::unexpected(std::format("cannot read {}", p.string()));
    return out;
}

std::string text_of(std::span<const std::byte> b) { return std::string(reinterpret_cast<const char*>(b.data()), b.size()); }

// The files of one pack: path under the pack root ("data/...") -> contents.
struct PackFiles {
    PackInfo info;
    PackFilter filter;
    std::shared_ptr<BuiltinStructures> templates{};
    std::map<std::string, std::string> files;
    std::map<std::string, std::string> overlays; // effective path -> layer directory
    std::string language; // the jar's English language file (JSON), when it has one
    std::string note{};
};

// Digest a pack directory in path order. Built-in experiments include
// pack.mcmeta so two feature-only experiments cannot share a digest.
std::string digest(const std::map<std::string, std::string>& files, bool framed = false) {
    std::vector<std::byte> all;
    // Preserve historical JSON-only digests. Function sources and structure
    // files may contain NUL bytes. Separate this format with an
    // impossible path start and frame each value with a big-endian length.
    if (framed) all.push_back(std::byte{0});
    for (const auto& [path, text] : files) {
        for (const auto c : path) all.push_back(static_cast<std::byte>(c));
        all.push_back(std::byte{0});
        if (framed) {
            const std::uint64_t size = text.size();
            for (int shift = 56; shift >= 0; shift -= 8)
                all.push_back(static_cast<std::byte>((size >> shift) & 0xff));
        }
        for (const auto c : text) all.push_back(static_cast<std::byte>(c));
        all.push_back(std::byte{0});
    }
    return hex_digest(all, EVP_sha256());
}

std::optional<int> format_number(const Json* value) {
    if (!value || value->kind() != Json::Kind::number) return std::nullopt;
    const auto n = value->as_number();
    if (!(n >= 0 && n <= std::numeric_limits<int>::max()) || n != static_cast<int>(n)) return std::nullopt;
    return static_cast<int>(n);
}

std::optional<bool> includes_format(const Json* formats, int want) {
    if (!formats) return std::nullopt;
    if (auto one = format_number(formats)) return *one == want;
    std::optional<int> lo, hi;
    if (formats->kind() == Json::Kind::array && formats->items().size() == 2) {
        lo = format_number(&formats->items()[0]);
        hi = format_number(&formats->items()[1]);
    } else if (formats->kind() == Json::Kind::object) {
        lo = format_number(formats->find("min_inclusive"));
        hi = format_number(formats->find("max_inclusive"));
    }
    if (!lo || !hi || *lo > *hi) return std::nullopt;
    return *lo <= want && want <= *hi;
}

// Resolve a pack's layers from highest to lowest priority. Within a pack
// each path contributes just one file, even when the file is a tag.
std::expected<std::vector<std::string>, std::string> check_meta(std::string_view text, const contracts::VersionBundle& bundle,
                                                                 const std::string& origin, PackFilter& filter,
                                                                 std::string_view experiment = {}, std::string* description = nullptr,
                                                                 std::string* note = nullptr) {
    const auto meta = Json::parse(text);
    if (!meta || meta->kind() != Json::Kind::object) return std::unexpected(std::format("{}: invalid pack.mcmeta", origin));
    const auto* pack = meta->find("pack");
    const auto format = format_number(pack ? pack->find("pack_format") : nullptr);
    if (!format) return std::unexpected(std::format("{}: pack.mcmeta has no valid pack_format", origin));
    if (description)
        if (const auto* value = pack->string("description"); value && value->size() <= 8192) *description = *value;
    if (const auto* section = meta->find("filter")) {
        auto parsed = PackFilter::parse(*section);
        if (!parsed) return std::unexpected(std::format("{}: {}", origin, parsed.error()));
        filter = std::move(*parsed);
    }
    if (!experiment.empty()) {
        const auto* features = meta->find("features");
        const auto* enabled = features ? features->find("enabled") : nullptr;
        if (!enabled || enabled->kind() != Json::Kind::array || enabled->items().size() != 1 ||
            enabled->items()[0].kind() != Json::Kind::string ||
            enabled->items()[0].as_string() != std::format("minecraft:{}", experiment))
            return std::unexpected(std::format("{}: pack.mcmeta does not enable minecraft:{}", origin, experiment));
    }
    const int want = bundle.schema.data_pack_format;
    if (*format != want && !includes_format(pack->find("supported_formats"), want).value_or(false)) {
        auto text = std::format("{}: data pack format {} does not include {}'s format {}", origin, *format, bundle.game_version, want);
        // Official servers load such a pack all the same.
        if (!note) return std::unexpected(std::move(text));
        *note = std::move(text);
    }

    std::vector<std::string> layers;
    if (const auto* overlays = meta->find("overlays")) {
        if (!experiment.empty()) return std::unexpected(std::format("{}: unexpected built-in overlays", origin));
        const auto* entries = overlays->find("entries");
        if (!entries || entries->kind() != Json::Kind::array)
            return std::unexpected(std::format("{}: overlays.entries must be an array", origin));
        std::set<std::string_view> seen;
        for (auto it = entries->items().rbegin(); it != entries->items().rend(); ++it) {
            const auto* name = it->string("directory");
            constexpr auto allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-";
            if (!name || name->empty() || *name == "." || *name == ".." || name->find_first_not_of(allowed) != std::string::npos)
                return std::unexpected(std::format("{}: invalid overlay directory", origin));
            const auto active = includes_format(it->find("formats"), want);
            if (!active.has_value()) return std::unexpected(std::format("{}: invalid formats for overlay {}", origin, *name));
            if (*active && seen.insert(*name).second) layers.push_back(*name);
        }
    }
    layers.emplace_back(); // Base data/ is the fallback for every path.
    return layers;
}

constexpr std::string_view experiments = "data/minecraft/datapacks/";

std::expected<std::vector<PackFiles>, std::string> vanilla_packs(const fs::path& jar, const contracts::VersionBundle& bundle,
                                                                 std::string_view selection) {
    auto bytes = read_file(jar);
    if (!bytes) return std::unexpected(bytes.error());
    const auto sha1 = hex_digest(*bytes, EVP_sha1());
    if (sha1 != bundle.schema.server_jar_sha1)
        return std::unexpected(std::format("{}: SHA-1 {} is not the official {} server jar ({})", jar.string(), sha1, bundle.game_version,
                                           bundle.schema.server_jar_sha1));
    auto outer = ZipArchive::open(*bytes);
    if (!outer) return std::unexpected(std::format("{}: {}", jar.string(), outer.error()));
    // The server jar bundles the game in META-INF/versions/<id>/server-<id>.jar.
    const auto inner_name = std::format("META-INF/versions/{0}/server-{0}.jar", bundle.game_version);
    const auto* inner_entry = outer->find(inner_name);
    if (!inner_entry) return std::unexpected(std::format("{}: no {}", jar.string(), inner_name));
    auto inner_bytes = outer->read(*inner_entry);
    if (!inner_bytes) return std::unexpected(inner_bytes.error());
    auto inner = ZipArchive::open(*inner_bytes);
    if (!inner) return std::unexpected(std::format("{}: {}", inner_name, inner.error()));
    // version.json must name the bundle's version, protocol, save version and pack format.
    const auto* version_entry = inner->find("version.json");
    if (!version_entry) return std::unexpected(std::format("{}: no version.json", inner_name));
    const auto version_text = inner->read(*version_entry);
    const auto version = version_text ? Json::parse(text_of(*version_text)) : std::unexpected(std::string("unreadable"));
    const auto number = [&](std::string_view key) {
        const auto* v = version ? version->find(key) : nullptr;
        return v && v->kind() == Json::Kind::number ? static_cast<int>(v->as_number()) : -1;
    };
    const auto* packs = version ? version->find("pack_version") : nullptr;
    const auto* data_format = packs ? packs->find("data") : nullptr;
    const auto* id = version ? version->string("id") : nullptr;
    if (!id || *id != bundle.game_version || number("protocol_version") != bundle.protocol || number("world_version") != bundle.data_version
        || !data_format || static_cast<int>(data_format->as_number()) != bundle.schema.data_pack_format)
        return std::unexpected(std::format("{}: version.json does not describe {}", jar.string(), bundle.id));
    std::vector<PackFiles> out(1);
    out.front().info = {"vanilla", jar.string(), hex_digest(*bytes, EVP_sha256()), 0};
    std::vector<std::string> prefixes;
    for (const auto experiment : split_experiments(selection)) {
        const auto& prefix = prefixes.emplace_back(std::format("{}{}/", experiments, experiment));
        const auto* entry = inner->find(prefix + "pack.mcmeta");
        if (!entry) return std::unexpected(std::format("{}: unknown built-in pack '{}'", bundle.id, experiment));
        const auto metadata = inner->read(*entry, 1 << 20);
        if (!metadata) return std::unexpected(metadata.error());
        auto& selected = out.emplace_back();
        selected.info.name = experiment;
        selected.info.origin = jar.string() + "!/" + prefix;
        auto text = text_of(*metadata);
        if (auto ok = check_meta(text, bundle, selected.info.origin, selected.filter, experiment); !ok) return std::unexpected(ok.error());
        selected.files.emplace("pack.mcmeta", std::move(text));
    }
    for (const auto& e : inner->entries()) {
        if (!e.name.starts_with("data/") || !e.name.ends_with(".json")) continue;
        std::size_t pack = 0;
        std::string_view path = e.name;
        if (e.name.starts_with(experiments)) {
            const auto prefix = std::ranges::find_if(prefixes, [&](const auto& p) { return e.name.starts_with(p); });
            if (prefix == prefixes.end()) continue;
            pack = static_cast<std::size_t>(prefix - prefixes.begin()) + 1;
            path.remove_prefix(prefix->size());
        }
        if (!path.starts_with("data/")) continue;
        auto content = inner->read(e, std::size_t{16} << 20);
        if (!content) return std::unexpected(content.error());
        out[pack].files.emplace(path, text_of(*content));
    }
    for (auto& selected : out | std::views::drop(1)) {
        selected.info.sha256 = digest(selected.files);
        selected.files.erase("pack.mcmeta");
    }
    for (auto& pack : out) pack.info.files = pack.files.size();
    if (const auto* lang = inner->find("assets/minecraft/lang/en_us.json"))
        if (auto content = inner->read(*lang, std::size_t{16} << 20)) out.front().language = text_of(*content);
    if (bundle.rules && bundle.rules->id == contracts::portal_rules) {
        auto source = std::make_shared<BuiltinStructures>(std::move(*inner_bytes), std::move(*inner), bundle, sha1);
        const auto& entries = source->directory.entries();
        std::size_t left = 16u << 20;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            if (!e.name.starts_with("data/minecraft/structure/") || !e.name.ends_with(".nbt")) continue;
            if (!e.size || e.size > (2u << 20) || e.size > left || source->paths.size() == 4096 ||
                !source->paths.emplace(e.name, i).second)
                return std::unexpected("invalid built-in structure directory");
            left -= e.size;
        }
        if (!source->paths.empty()) out.front().templates = std::move(source);
    }
    return out;
}

constexpr std::string_view function_suffix = ".mcfunction";

bool function_file(std::string_view key) {
    if (!key.starts_with("data/") || !key.ends_with(function_suffix)) return false;
    const auto slash = key.find('/', 5);
    return slash != std::string_view::npos && key.substr(slash).starts_with("/function/");
}

bool function_tag_file(std::string_view key) {
    if (!key.starts_with("data/") || !key.ends_with(".json")) return false;
    const auto slash = key.find('/', 5);
    return slash != std::string_view::npos && key.substr(slash).starts_with("/tags/function/");
}

bool structure_tag_file(std::string_view key) {
    if (!key.starts_with("data/") || !key.ends_with(".json")) return false;
    const auto slash = key.find('/', 5);
    return slash != std::string_view::npos && key.substr(slash).starts_with("/tags/worldgen/structure/");
}

constexpr std::string_view structure_suffix = ".nbt";
constexpr std::size_t structure_limit = 2u << 20;

bool structure_file(std::string_view key) {
    if (!key.starts_with("data/") || !key.ends_with(structure_suffix)) return false;
    const auto slash = key.find('/', 5);
    return slash != std::string_view::npos && key.substr(slash).starts_with("/structure/");
}

// Charge the independent limits before merging packs or applying
// filters. Within a pack, charge each selected overlay path only once.
struct SourceBudget {
    std::size_t files{4096}, bytes{8 << 20};

    bool charge(std::size_t size) {
        if (!files || size > bytes) return false;
        --files;
        bytes -= size;
        return true;
    }
};

struct ExternalBudget {
    SourceBudget programs{65536, 64u << 20}, tags, structure_tags, structures{4096, 16u << 20};
    // All other resources of the packs together.
    SourceBudget resources{1u << 18, 256u << 20};
};

std::expected<PackFiles, std::string> archive_pack(const fs::path& path, const contracts::VersionBundle& bundle,
                                                  ExternalBudget& budget) {
    auto bytes = read_file(path);
    if (!bytes) return std::unexpected(bytes.error());
    auto zip = ZipArchive::open(*bytes);
    if (!zip) return std::unexpected(std::format("{}: {}", path.string(), zip.error()));
    const auto* meta = zip->find("pack.mcmeta");
    if (!meta) return std::unexpected(std::format("{}: no pack.mcmeta", path.string()));
    const auto meta_text = zip->read(*meta, 1u << 20);
    if (!meta_text) return std::unexpected(meta_text.error());
    PackFiles out;
    std::string description;
    const auto layers = check_meta(text_of(*meta_text), bundle, path.string(), out.filter, {}, &description, &out.note);
    if (!layers) return std::unexpected(layers.error());
    out.info = {path.filename().string(), path.string(), hex_digest(*bytes, EVP_sha256()), 0, std::move(description)};
    // Index the central directory once, independent of the number of overlays.
    std::map<std::string_view, std::vector<const ZipEntry*>> entries;
    for (const auto& e : zip->entries()) {
        const std::string_view name = e.name;
        if (!name.ends_with(".json") && !name.ends_with(function_suffix) && !name.ends_with(structure_suffix)) continue;
        if (name.starts_with("data/")) entries[{}].push_back(&e);
        const auto slash = name.find('/');
        if (slash != std::string_view::npos && slash > 0 && name.substr(slash + 1).starts_with("data/"))
            entries[name.substr(0, slash)].push_back(&e);
    }
    for (const auto& layer : *layers) {
        std::set<std::string_view> templates;
        for (const auto* e : entries[layer]) {
            auto key = e->name.substr(layer.empty() ? 0 : layer.size() + 1);
            const bool function = function_file(key);
            const bool structure = structure_file(key);
            if (structure && !templates.insert(e->name).second)
                return std::unexpected(std::format("{}: duplicate structure path", key));
            if ((!function && !structure && !key.ends_with(".json")) || out.files.contains(key)) continue;
            const bool tag = function_tag_file(key);
            if (function && !budget.programs.charge(e->size)) return std::unexpected("function source budget exceeded");
            if (tag && !budget.tags.charge(e->size)) return std::unexpected("function tag source budget exceeded");
            if (structure_tag_file(key) && !budget.structure_tags.charge(e->size))
                return std::unexpected("structure tag source budget exceeded");
            if (structure && !budget.structures.charge(e->size)) return std::unexpected("structure source budget exceeded");
            if (!function && !tag && !structure && !structure_tag_file(key) && !budget.resources.charge(e->size))
                return std::unexpected("resource budget exceeded");
            const auto limit = structure ? structure_limit : (tag || structure_tag_file(key) ? 1u << 20 : 16u << 20);
            auto content = zip->read(*e, limit);
            if (!content) return std::unexpected(content.error());
            if (!layer.empty()) out.overlays.emplace(key, layer);
            out.files.emplace(std::move(key), text_of(*content));
        }
    }
    out.info.files = out.files.size();
    return out;
}

std::expected<PackFiles, std::string> directory_pack(const fs::path& root, const contracts::VersionBundle& bundle,
                                                    ExternalBudget& budget) {
    const auto meta = read_file(root / "pack.mcmeta", 1 << 20);
    if (!meta) return std::unexpected(std::format("{}: no pack.mcmeta", root.string()));
    PackFiles out;
    std::string description;
    const auto layers = check_meta(text_of(*meta), bundle, root.string(), out.filter, {}, &description, &out.note);
    if (!layers) return std::unexpected(layers.error());
    try {
        for (const auto& layer : *layers) {
            const auto folder = root / layer;
            const auto data = folder / "data";
            if (!layer.empty() && (fs::is_symlink(folder) || fs::is_symlink(data)))
                return std::unexpected(std::format("{}: symlink in overlay {}", root.string(), layer));
            if (!fs::exists(data)) continue;
            for (const auto& entry : fs::recursive_directory_iterator(data)) {
                if (!layer.empty() && entry.is_symlink())
                    return std::unexpected(std::format("{}: symlink in overlay {}", root.string(), layer));
                if (!entry.is_regular_file()) continue;
                const bool function = entry.path().extension() == ".mcfunction";
                const bool structure = entry.path().filename().string().ends_with(structure_suffix);
                if (!function && !structure && entry.path().extension() != ".json") continue;
                auto key = entry.path().lexically_relative(folder).generic_string();
                if (!function && !structure && !function_tag_file(key) && !structure_tag_file(key)) key = fs::relative(entry.path(), folder).generic_string();
                if (function_file(key) != function || structure_file(key) != structure || out.files.contains(key)) continue;
                const bool tag = function_tag_file(key);
                if ((function || tag) && (entry.is_symlink() || fs::is_symlink(data)))
                    return std::unexpected("symlink in function source");
                if ((structure || structure_tag_file(key)) && (entry.is_symlink() || fs::is_symlink(data)))
                    return std::unexpected("symlink in structure source");
                const auto limit = structure ? structure_limit : (tag || structure_tag_file(key) ? 1u << 20 : 16u << 20);
                auto content = read_file(entry.path(), limit);
                if (!content) return std::unexpected(content.error());
                if (function && !budget.programs.charge(content->size())) return std::unexpected("function source budget exceeded");
                if (tag && !budget.tags.charge(content->size())) return std::unexpected("function tag source budget exceeded");
                if (structure_tag_file(key) && !budget.structure_tags.charge(content->size()))
                    return std::unexpected("structure tag source budget exceeded");
                if (structure && !budget.structures.charge(content->size())) return std::unexpected("structure source budget exceeded");
                if (!function && !tag && !structure && !structure_tag_file(key) && !budget.resources.charge(content->size()))
                    return std::unexpected("resource budget exceeded");
                if (!layer.empty()) out.overlays.emplace(key, layer);
                out.files.emplace(std::move(key), text_of(*content));
            }
        }
    } catch (const fs::filesystem_error& e) {
        return std::unexpected(e.what());
    }
    // A filter changes the stack even if this directory contributes no files.
    if (!out.filter.empty()) out.files.emplace("pack.mcmeta", text_of(*meta));
    const bool framed = std::ranges::any_of(out.files, [](const auto& entry) {
        return function_file(entry.first) || structure_file(entry.first);
    });
    auto hash = digest(out.files, framed);
    out.files.erase("pack.mcmeta");
    out.info = {root.filename().string(), root.string(), std::move(hash), out.files.size(), std::move(description)};
    return out;
}

// Only filters above a file can hide it. Remove hidden files before parsing
// tags or merging resources. Hashes still identify the individual packs.
std::expected<void, std::string> filter_files(std::vector<PackFiles>& packs) {
    std::size_t budget = 64 * 1024 * 1024;
    std::vector<const PackFiles*> higher;
    const auto hidden = [&](std::string_view path) -> std::expected<bool, std::string> {
        if (!path.starts_with("data/")) return false;
        path.remove_prefix(5);
        const auto slash = path.find('/');
        if (slash == std::string_view::npos) return false;
        if (!std::ranges::all_of(path, [](unsigned char c) { return c >= 32 && c < 127; }))
            return std::unexpected("filter requires printable ASCII resource paths");
        for (const auto* upper : higher) {
            auto blocked = upper->filter.blocks(path.substr(0, slash), path.substr(slash + 1), budget);
            if (!blocked) return std::unexpected(std::format("{}: {}", upper->info.origin, blocked.error()));
            if (*blocked) return true;
        }
        return false;
    };
    for (auto pack = packs.rbegin(); pack != packs.rend(); ++pack) {
        if (!higher.empty()) {
            if (auto& source = pack->templates) {
                for (auto file = source->paths.begin(); file != source->paths.end();) {
                    const auto blocked = hidden(file->first);
                    if (!blocked) return std::unexpected(blocked.error());
                    if (*blocked) file = source->paths.erase(file);
                    else ++file;
                }
                if (source->paths.empty()) source.reset();
            }
            for (auto file = pack->files.begin(); file != pack->files.end();) {
                const auto blocked = hidden(file->first);
                if (!blocked) return std::unexpected(blocked.error());
                if (*blocked) file = pack->files.erase(file);
                else ++file;
            }
        }
        if (!pack->filter.empty()) higher.push_back(&*pack);
    }
    return {};
}

std::string with_namespace(std::string_view id) {
    return id.find(':') == std::string_view::npos ? "minecraft:" + std::string(id) : std::string(id);
}

// Split a resource path into its registry and ID.
struct Located {
    bool tag{};
    std::string kind; // tag registry, or resource kind
    std::string id;
};
std::optional<Located> locate(std::string_view path) {
    const bool function = function_file(path);
    const bool structure = structure_file(path);
    if (!path.starts_with("data/") || (!function && !structure && !path.ends_with(".json"))) return std::nullopt;
    path.remove_prefix(5);
    path.remove_suffix(function ? function_suffix.size() : (structure ? structure_suffix.size() : 5));
    const auto slash = path.find('/');
    if (slash == std::string_view::npos) return std::nullopt;
    const auto ns = path.substr(0, slash);
    auto rest = path.substr(slash + 1);
    Located out;
    if (rest.starts_with("tags/")) {
        out.tag = true;
        rest.remove_prefix(5);
    }
    // Worldgen registries have two segments ("worldgen/biome").
    std::size_t kind_end = rest.find('/');
    if (kind_end != std::string_view::npos && rest.substr(0, kind_end) == "worldgen") kind_end = rest.find('/', kind_end + 1);
    if (kind_end == std::string_view::npos) return std::nullopt;
    out.kind = std::string(rest.substr(0, kind_end));
    // A similarly named JSON file cannot supply source text or template bytes.
    if (!out.tag && ((out.kind == "function" && !function) || (out.kind == "structure" && !structure)))
        return std::nullopt;
    out.id = std::string(ns) + ":" + std::string(rest.substr(kind_end + 1));
    return out;
}

// Function references and template names use bounded, unambiguous IDs.
// Even an optional reference must be well formed.
bool bounded_id(std::string_view id) {
    constexpr std::string_view alphabet = "abcdefghijklmnopqrstuvwxyz0123456789._-";
    const auto colon = id.find(':');
    if (colon == 0 || (colon != id.npos && id.substr(0, colon).find_first_not_of(alphabet) != id.npos)) return false;
    if (id.size() + (colon == id.npos ? std::string_view{"minecraft:"}.size() : 0) > 256) return false;
    if (colon != id.npos) id.remove_prefix(colon + 1);
    while (!id.empty()) {
        const auto slash = id.find('/');
        const auto part = id.substr(0, slash);
        if (part.empty() || part == "." || part == ".." || part.find_first_not_of(alphabet) != id.npos) return false;
        if (slash == id.npos) return true;
        id.remove_prefix(slash + 1);
    }
    return false;
}

// An external file may have the same name as a built-in pack.
std::string pack_label(const std::string& name, bool builtin) {
    return builtin ? name : "file/" + name;
}

// A tag file's values, before flattening: entries and "#tag" references,
// each required or not.
struct TagValue {
    std::string id;
    bool required{true};
    std::size_t pack{}; // the stack's index of the pack that lists it
};

// The registries a server builds before it reads any pack. Their tags, and
// the functions', cannot keep it from starting: a tag that lists what is
// absent is left out as a whole, as after a reload. A registry read from the
// packs at the start refuses such a tag (phase3-20261223/packs/broken_packs).
bool fixed_registry(std::string_view kind, std::int32_t protocol) {
    return kind == "block" || kind == "item" || kind == "entity_type" || kind == "fluid" || kind == "game_event" ||
           kind == "point_of_interest_type" || kind == "function" || (kind == "cat_variant" && protocol == 769);
}
std::expected<std::pair<bool, std::vector<TagValue>>, std::string> parse_tag(
    const std::string& text, const std::string& where, bool strict) {
    const auto json = Json::parse(text);
    if (!json || json->kind() != Json::Kind::object) return std::unexpected(std::format("{}: invalid JSON", where));
    const auto* values = json->find("values");
    if (!values || values->kind() != Json::Kind::array) return std::unexpected(std::format("{}: no values", where));
    const auto* replace = json->find("replace");
    if (strict && replace && replace->kind() != Json::Kind::boolean)
        return std::unexpected(std::format("{}: replace must be boolean", where));
    std::vector<TagValue> out;
    for (const auto& v : values->items()) {
        if (v.kind() == Json::Kind::string) {
            out.push_back({v.as_string(), true});
        } else if (v.kind() == Json::Kind::object && v.string("id")) {
            const auto* required = v.find("required");
            if (strict && required && required->kind() != Json::Kind::boolean)
                return std::unexpected(std::format("{}: required must be boolean", where));
            out.push_back({*v.string("id"), !required || required->as_bool()});
        } else {
            return std::unexpected(std::format("{}: invalid tag value", where));
        }
        if (strict) {
            std::string_view id = out.back().id;
            if (id.starts_with('#')) id.remove_prefix(1);
            if (!bounded_id(id))
                return std::unexpected(std::format("{}: invalid tag member", where));
        }
    }
    return std::pair{replace && replace->kind() == Json::Kind::boolean && replace->as_bool(), std::move(out)};
}
} // namespace

namespace {
constexpr std::string_view builtin = "minecraft:";
std::string template_path(std::string_view id) {
    return std::format("data/minecraft/structure/{}.nbt", id.substr(builtin.size()));
}
bool verified(const auto& archive, const contracts::VersionBundle& bundle) {
    return archive && bundle.rules && bundle.rules->id == contracts::portal_rules &&
           archive->protocol == bundle.protocol && archive->data_version == bundle.data_version &&
           archive->release == bundle.id && archive->digest == bundle.schema.server_jar_sha1;
}
} // namespace

std::vector<std::string> StructureArchive::names(const DataPacks& packs, const contracts::VersionBundle& bundle) {
    std::vector<std::string> names;
    const auto& archive = packs.templates_;
    if (!verified(archive, bundle)) return names;
    names.reserve(archive->paths.size());
    for (const auto& [path, index] : archive->paths) {
        std::string_view id(path);
        id.remove_prefix(std::string_view("data/minecraft/structure/").size());
        id.remove_suffix(std::string_view(".nbt").size());
        names.emplace_back("minecraft:" + std::string(id));
    }
    return names;
}

bool StructureArchive::lacks(const DataPacks& packs, const contracts::VersionBundle& bundle, std::string_view id) {
    const auto& archive = packs.templates_;
    return verified(archive, bundle) && id.starts_with(builtin) && bounded_id(id) &&
           !archive->paths.contains(template_path(id));
}

std::expected<std::string, std::string> StructureArchive::read(
    const DataPacks& packs, const contracts::VersionBundle& bundle, std::string_view id) {
    const auto& archive = packs.templates_;
    if (!verified(archive, bundle)) return std::unexpected("no verified structure archive for this release");
    if (!id.starts_with(builtin) || !bounded_id(id))
        return std::unexpected("invalid built-in structure identifier");
    const auto found = archive->paths.find(template_path(id));
    if (found == archive->paths.end()) return std::unexpected("missing built-in structure template");
    const auto& entry = archive->directory.entries()[found->second];
    auto bytes = archive->directory.read(entry, structure_limit);
    if (!bytes) return std::unexpected(bytes.error());
    return text_of(*bytes);
}

std::expected<std::map<std::string, std::string>, std::string> structure_sources(
    const contracts::VersionBundle& bundle, const fs::path& root, const PackInfo& expected, bool subset) {
    ExternalBudget budget;
    auto files = directory_pack(root, bundle, budget);
    if (!files) return std::unexpected(files.error());
    if (files->info.name != expected.name || files->info.sha256 != expected.sha256 ||
        files->files.empty() || files->files.size() != expected.files || !files->filter.empty())
        return std::unexpected("structure pack changed after selection or has a filter");
    std::size_t remaining = 8u << 20;
    std::map<std::string, std::string> selected;
    for (auto& [path, content] : files->files) {
        const auto entry = locate(path);
        if (!entry || !bounded_id(entry->id) || entry->id.starts_with(".:") || entry->id.starts_with("..:") ||
            entry->id.ends_with('/') || content.empty() || content.size() > remaining)
            return std::unexpected("invalid structure source path or size");
        remaining -= content.size();
        const auto& kind = entry->kind;
        // A spatial processor can protect a block tag. Keep its exact
        // source and all of its local references with the processor list.
        if (entry->tag ? (kind != "worldgen/structure" && kind != "worldgen/biome" && !(subset && kind == "block"))
                       : (kind != "worldgen/structure" && kind != "worldgen/structure_set" &&
                          kind != "worldgen/template_pool" && kind != "structure" &&
                          !(subset && kind == "worldgen/processor_list"))) {
            if (subset) continue;
            return std::unexpected("unsupported companion resource in structure pack: " + path);
        }
        if (kind != "structure" && !Json::parse(content))
            return std::unexpected("invalid structure JSON: " + path);
        selected.emplace(path, std::move(content));
    }
    return selected;
}

std::span<const std::string_view> pack_registries(std::int32_t protocol) noexcept {
    // Those both releases have come first.
    static constexpr std::string_view names[]{
        "chat_type", "trim_pattern", "trim_material", "wolf_variant", "painting_variant", "dimension_type", "damage_type",
        "banner_pattern", "enchantment", "jukebox_song", "instrument",
        "wolf_sound_variant", "pig_variant", "frog_variant", "cat_variant", "cow_variant", "chicken_variant",
        "test_environment", "test_instance"};
    return protocol == 772 ? std::span(names) : std::span(names).first(11);
}

bool DataPacks::external(std::string_view kind, std::string_view id) const {
    const auto it = external_ids_.find(kind);
    return it != external_ids_.end() && it->second.contains(id);
}

void DataPacks::stand_in(const std::string& kind, const std::string& id, std::string json) {
    resources_[kind].insert_or_assign(id, std::move(json));
    external_ids_[kind].insert(id);
}

std::optional<std::string> readable_pack(const fs::path& path, const contracts::VersionBundle& bundle) {
    std::error_code ec;
    std::string text, note;
    if (fs::is_directory(path, ec)) {
        const auto meta = read_file(path / "pack.mcmeta", 1u << 20);
        if (!meta) return {};
        text = text_of(*meta);
    } else {
        const auto bytes = read_file(path);
        if (!bytes) return {};
        const auto zip = ZipArchive::open(*bytes);
        const auto* meta = zip ? zip->find("pack.mcmeta") : nullptr;
        const auto content = meta ? std::optional(zip->read(*meta, 1u << 20)) : std::nullopt;
        if (!content || !*content) return {};
        text = text_of(**content);
    }
    PackFilter filter;
    std::string description;
    if (!check_meta(text, bundle, path.string(), filter, {}, &description, &note)) return {};
    return description;
}

std::vector<std::string_view> split_experiments(std::string_view selection) {
    std::vector<std::string_view> out;
    for (std::size_t from = 0; !selection.empty() && from <= selection.size();) {
        const auto end = std::min(selection.find('+', from), selection.size());
        out.push_back(selection.substr(from, end - from));
        from = end + 1;
    }
    return out;
}

bool valid_experiments(std::string_view selection) {
    auto names = split_experiments(selection);
    const bool known = std::ranges::all_of(names, [](auto n) { return std::ranges::contains(experiment_names, n); });
    std::ranges::sort(names);
    return known && std::ranges::adjacent_find(names) == names.end();
}

bool same_experiments(std::string_view a, std::string_view b) {
    return std::ranges::is_permutation(split_experiments(a), split_experiments(b));
}

std::vector<std::string> feature_flags(std::string_view selection) {
    std::vector<std::string> out;
    for (const std::string_view name : {"redstone_experiments", "vanilla", "trade_rebalance", "minecart_improvements"})
        if (name == "vanilla" || selects_experiment(selection, name)) out.push_back("minecraft:" + std::string(name));
    return out;
}

std::span<const std::string_view> tag_registries() noexcept { return known_tag_registries; }

std::expected<DataPacks, std::string> DataPacks::load(const contracts::VersionBundle& bundle, const PackOptions& options,
                                                      const RegistryLookup& registries, std::string_view experiment) {
    std::vector<PackFiles> packs;
    if (!experiment.empty()) {
        if (options.vanilla_jar.empty()) return std::unexpected("a built-in experiment requires the official server jar");
        const auto names = split_experiments(experiment);
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (names[i].empty() || names[i].find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string_view::npos)
                return std::unexpected("invalid built-in pack name");
            if (std::ranges::find(names | std::views::take(i), names[i]) != names.begin() + static_cast<std::ptrdiff_t>(i))
                return std::unexpected(std::format("built-in pack '{}' is selected twice", names[i]));
        }
    }
    if (!options.vanilla_jar.empty()) {
        auto v = vanilla_packs(options.vanilla_jar, bundle, experiment);
        if (!v) return std::unexpected(v.error());
        packs = std::move(*v);
    }
    const auto builtins = packs.size();
    ExternalBudget budget;
    for (const auto& p : options.packs) {
        std::error_code ec;
        auto pack = fs::is_directory(p, ec) ? directory_pack(p, bundle, budget) : archive_pack(p, bundle, budget);
        if (!pack) return std::unexpected(pack.error());
        packs.push_back(std::move(*pack));
    }
    // Read before a filter hides any of them.
    std::map<std::string, std::string> mob_tables;
    if (!options.vanilla_jar.empty())
        for (const auto& [path, text] : packs.front().files)
            if (const auto at = locate(path); at && !at->tag && at->kind == "loot_table" && at->id.starts_with("minecraft:entities/"))
                mob_tables.emplace(at->id, text);
    if (auto ok = filter_files(packs); !ok) return std::unexpected(ok.error());
    DataPacks out;
    out.builtin_experiment_ = experiment;
    out.base_mob_tables_ = std::move(mob_tables);
    if (!options.vanilla_jar.empty()) {
        out.base_version_ = bundle.id;
        out.templates_ = std::move(packs.front().templates);
    }
    if (!options.biome_reports.empty()) {
        if (out.base_version_.empty()) return std::unexpected("biome reports require the matching vanilla jar");
        // SHA-256 of the operator-generated --reports files. No parameter
        // data is included in Circuit. Check both before accepting either.
        std::string_view overworld;
        if (bundle.id == "java-1.21.4") overworld = "9d4088630f40789effa92d038972edb63e633677c4128a9dd96c17339266d2e2";
        else if (bundle.id == "java-1.21.8") overworld = "00520f46e79300f1509ab1bcab5d03bbc2f08ef933769c4c8d93afdb62ca2206";
        else return std::unexpected("unknown biome report release");
        const auto directory = options.biome_reports / "biome_parameters" / "minecraft";
        for (std::string_view name : {"overworld", "nether"}) {
            const auto expected = name == "overworld" ? overworld :
                std::string_view{"26188f1278c9ea2c737a9b0acb5c0c0d4d40c8b3b4eb7ab2526b4791c1493110"};
            const auto path = directory / (std::string(name) + ".json");
            std::error_code ec;
            if (!fs::is_regular_file(path, ec)) return std::unexpected("missing biome report " + path.string());
            const auto bytes = read_file(path, 8 << 20);
            if (!bytes) return std::unexpected(bytes.error());
            if (hex_digest(*bytes, EVP_sha256()) != expected)
                return std::unexpected("biome report differs from the selected release: " + path.string());
            out.biome_parameters_.emplace("minecraft:" + std::string(name), text_of(*bytes));
        }
    }
    // Precedence: later packs replace earlier files; tag files merge.
    std::map<std::pair<std::string, std::string>, std::vector<TagValue>> raw_tags;
    std::set<std::string> skipped;
    struct Limit {
        std::size_t links{65536}, visits{1u << 20}, members{65536};
        std::map<std::string, std::size_t> depth;
    };
    Limit function_limit, structure_tag_limit, dialog_limit;
    for (auto& pack : packs) {
        for (auto& [path, text] : pack.files) {
            const auto at = locate(path);
            if (!at) continue;
            if (!at->tag) {
                if (at->kind == "structure" && (!bounded_id(at->id) || at->id.starts_with(".:") || at->id.starts_with("..:")))
                    return std::unexpected(std::format("{}: invalid structure path", path));
                if (at->kind == "worldgen/noise_settings" && !out.base_version_.empty()) {
                    if (&pack == &packs.front()) out.base_noise_settings_.push_back(at->id);
                    else std::erase(out.base_noise_settings_, at->id);
                }
                if (at->kind == "worldgen/multi_noise_biome_source_parameter_list" && &pack != &packs.front())
                    out.biome_parameters_.erase(at->id);
                if (out.packs_.size() >= builtins && (at->kind == "recipe" || at->kind == "loot_table" ||
                                                      at->kind == "predicate" || at->kind == "item_modifier")) {
                    const auto layer = pack.overlays.find(path);
                    auto file = std::format("file/{} ({})", pack.info.name,
                        layer == pack.overlays.end() ? path : layer->second + "/" + path);
                    std::ranges::replace_if(file, [](unsigned char c) { return c < 32 || c == 127; }, '?');
                    out.external_files_[at->kind][at->id] = std::move(file);
                }
                if (builtins && out.packs_.size() >= builtins &&
                    (at->kind == "worldgen/biome" || std::ranges::contains(pack_registries(bundle.protocol), std::string_view(at->kind))))
                    out.external_ids_[at->kind].insert(at->id);
                out.resources_[at->kind][at->id] = std::move(text);
                continue;
            }
            // Resolve resource-backed groups against the final stack.
            const bool local = at->kind == "function" || at->kind == "worldgen/structure" ||
                               (bundle.protocol == 772 && at->kind == "dialog" && registries);
            if (!local && (!registries || !registries(at->kind, ""))) {
                skipped.insert(at->kind);
                continue;
            }
            auto parsed = parse_tag(text, std::format("{} ({})", path, pack.info.name), local);
            if (!parsed) {
                if (!fixed_registry(at->kind, bundle.protocol)) return std::unexpected(parsed.error());
                out.notes_.push_back(std::format("Couldn't read tag list {} in data pack {}: {}", at->id,
                                                 pack_label(pack.info.name, out.packs_.size() < builtins), parsed.error()));
                continue;
            }
            for (auto& value : parsed->second) value.pack = out.packs_.size();
            if (local) {
                auto& limit = at->kind == "function" ? function_limit : at->kind == "dialog" ? dialog_limit : structure_tag_limit;
                if (!bounded_id(at->id)) return std::unexpected(std::format("{}: invalid {} tag path", path, at->kind));
                if (parsed->second.size() > limit.links)
                    return std::unexpected(std::format("{}: {} tag limit exceeded", path, at->kind));
                limit.links -= parsed->second.size();
            }
            auto& values = raw_tags[{at->kind, at->id}];
            if (parsed->first) values.clear();
            values.insert(values.end(), parsed->second.begin(), parsed->second.end());
        }
        out.packs_.push_back(pack.info);
        if (!pack.note.empty()) out.note(pack.note);
        if (!pack.language.empty())
            if (const auto json = Json::parse(pack.language); json && json->kind() == Json::Kind::object)
                for (const auto& [key, value] : json->members())
                    if (value.kind() == Json::Kind::string) out.language_[key] = value.as_string();
    }
    for (const auto& s : skipped) out.notes_.push_back(std::format("tags of {} are not loaded: Circuit cannot list that registry", s));
    // Flattening: references resolve recursively. A cycle or a missing
    // required entry leaves out the tag, and with it those that require it,
    // or refuses the load for a registry the packs define.
    std::map<std::pair<std::string, std::string>, std::vector<std::string>> resolved;
    // The same entries in the order the files list them, each at its first place.
    std::map<std::pair<std::string, std::string>, std::vector<std::string>> in_order;
    std::set<std::pair<std::string, std::string>> resolving;
    const auto* dialogs = out.resources("dialog");
    const auto* functions = out.resources("function");
    const auto* structures = out.resources("worldgen/structure");
    // Check both active recursion and the depth of already resolved inputs.
    // Charge duplicate nested traversals too, even when the result is tiny.
    // Tags of other registries only need a bound that the stack can hold.
    constexpr std::size_t max_resource_depth = 32, max_tag_depth = 512;
    bool too_deep{};
    std::set<std::pair<std::string, std::string>> left_out;
    struct Fault {
        std::string text;
        bool absent{}; // the tag alone is missing; else the load fails
    };
    using Resolved = std::expected<const std::vector<std::string>*, Fault>;
    const auto refuse = [](std::string text) { return std::unexpected(Fault{std::move(text), false}); };
    std::function<Resolved(const std::pair<std::string, std::string>&)> resolve;
    resolve = [&](const std::pair<std::string, std::string>& key) -> Resolved {
        if (const auto it = resolved.find(key); it != resolved.end()) return &it->second;
        const bool fixed = fixed_registry(key.first, bundle.protocol);
        const auto raw = raw_tags.find(key);
        if (raw == raw_tags.end() || left_out.contains(key))
            return std::unexpected(Fault{std::format("tag #{} of {} does not exist", key.second, key.first), fixed});
        if (!resolving.insert(key).second)
            return std::unexpected(Fault{std::format("tag #{} of {} refers to itself", key.second, key.first), fixed});
        const bool local = key.first == "function" || key.first == "worldgen/structure" ||
                           (bundle.protocol == 772 && key.first == "dialog" && registries);
        const auto* resources = key.first == "function" ? functions : key.first == "dialog" ? dialogs : structures;
        auto& limit = key.first == "function" ? function_limit : key.first == "dialog" ? dialog_limit : structure_tag_limit;
        std::size_t depth = 1;
        too_deep = resolving.size() > (local ? max_resource_depth : max_tag_depth);
        if (too_deep)
            return refuse(std::format("{} tag #{} exceeds nesting depth", key.first, key.second));
        std::set<std::string> entries;
        std::vector<std::string> ordered;
        std::set<std::string, std::less<>> weak;
        const auto add = [&](const std::string& id, bool required) {
            if (entries.insert(id).second) {
                ordered.push_back(id);
                if (!required) weak.insert(id);
            } else if (required) weak.erase(id);
        };
        std::string missing;
        const auto lacks = [&](const TagValue& v, std::string_view id) {
            const auto from = v.pack < out.packs_.size() ? pack_label(out.packs_[v.pack].name, v.pack < builtins) : std::string("?");
            missing += std::format("{}{} (from {})", missing.empty() ? "" : ", ", id, from);
        };
        for (const auto& v : raw->second) {
            if (v.id.starts_with('#')) {
                const auto sub_key = std::pair{key.first, with_namespace(v.id.substr(1))};
                const auto sub = resolve(sub_key);
                if (!sub) {
                    // Optional references may omit a missing tag. They must
                    // not conceal a cycle, malformed target or budget error.
                    if (!sub.error().absent) {
                        if (v.required || too_deep || (local && raw_tags.contains(sub_key))) return std::unexpected(sub.error());
                    } else if (v.required || resolving.contains(sub_key)) {
                        lacks(v, "#" + sub_key.second);
                    }
                    continue;
                }
                const auto& nested = in_order.at(sub_key);
                if (local) {
                    depth = std::max(depth, 1 + limit.depth.at(sub_key.second));
                    if (depth > max_resource_depth || nested.size() > limit.visits)
                        return refuse(std::format("{} tag #{} exceeds nesting budget", key.first, key.second));
                    limit.visits -= nested.size();
                }
                const bool calls = key.first == "function";
                for (const auto& id : nested) add(id, v.required && !(calls && out.optional_call(sub_key.second, id)));
            } else {
                const auto id = with_namespace(v.id);
                // An entry of its own, e.g. an enchantment. Biomes are known from elsewhere.
                const bool added = key.first != "worldgen/biome" && out.external(key.first, id);
                const auto known = local ? std::optional{resources && resources->contains(id)} :
                    added ? std::optional{true} : registries(key.first, id);
                // A known dialog can still have been removed by a pack
                // filter. Resolve against the final stack while the tag
                // still distinguishes optional from required members.
                const bool present = key.first != "dialog" || (dialogs && dialogs->contains(id));
                if (known && *known && present) add(id, v.required);
                else if (v.required && fixed) lacks(v, id);
                else if (v.required)
                    return refuse(std::format("tag #{} of {} lists {}, which the registry does not have", key.second, key.first, id));
            }
        }
        if (!missing.empty()) {
            resolving.erase(key);
            left_out.insert(key);
            auto text = std::format("Couldn't load tag {} as it is missing following references: {}", key.second, missing);
            out.notes_.push_back(text);
            return std::unexpected(Fault{std::move(text), true});
        }
        if (local) {
            if (ordered.size() > limit.members)
                return refuse(std::format("{} tag #{} exceeds member budget", key.first, key.second));
            limit.members -= ordered.size();
            limit.depth.emplace(key.second, depth);
        }
        resolving.erase(key);
        if (key.first == "function" && !weak.empty()) out.optional_calls_[key.second] = std::move(weak);
        in_order[key] = std::move(ordered);
        return &(resolved[key] = std::vector<std::string>(entries.begin(), entries.end()));
    };
    for (const auto& [key, values] : raw_tags) {
        auto r = resolve(key);
        if (!r && r.error().absent) continue;
        if (!r) return std::unexpected(r.error().text);
        out.tags_[key.first][key.second] = **r;
        out.ordered_tags_[key.first][key.second] = in_order[key];
    }
    if (!out.packs_.empty()) {
        std::vector<std::byte> ids;
        for (const auto& p : out.packs_)
            for (const auto c : p.name + ":" + p.sha256 + ";") ids.push_back(static_cast<std::byte>(c));
        // The pinned archive and release already determine the table
        // contents. Bind their availability without storing a local path.
        for (const auto& [name, report] : out.biome_parameters_)
            for (const auto c : "biome-report/" + name + ";") ids.push_back(static_cast<std::byte>(c));
        out.fingerprint_ = "data-" + hex_digest(ids, EVP_sha256()).substr(0, 16);
    }
    return out;
}

thread_local DataPacks::ObserveTags* DataPacks::ObserveTags::current_{};

DataPacks::ObserveTags::ObserveTags(const DataPacks& packs, TagReads& reads)
    : previous_(current_), packs_(packs), reads_(reads) {
    current_ = this;
}

DataPacks::ObserveTags::~ObserveTags() { current_ = previous_; }

std::optional<std::string> DataPacks::changed_generator_input(const DataPacks& next, const TagReads& reads) const {
    // Compare the effective files after overlays, filters and precedence.
    // A byte-identical replacement can still lose its verified origin.
    if (base_version_ != next.base_version_ || builtin_experiment_ != next.builtin_experiment_) return "base pack";
    if (base_noise_settings_ != next.base_noise_settings_) return "built-in noise settings";
    if (biome_parameters_ != next.biome_parameters_) return "biome parameters";
    if (bool(templates_) != bool(next.templates_) || (templates_ && templates_->paths != next.templates_->paths))
        return "built-in structure templates";
    const auto fixed = [](std::string_view kind) {
        return kind == "dimension" || kind == "dimension_type" || kind == "structure" || kind.starts_with("worldgen/");
    };
    for (const auto& [kind, files] : resources_) {
        if (!fixed(kind)) continue;
        const auto* after = next.resources(kind);
        if (!after || *after != files) return kind;
    }
    for (const auto& [kind, files] : next.resources_)
        if (fixed(kind) && !resources_.contains(kind)) return kind;
    for (const auto& [registry, name, ordered] : reads) {
        const auto* before = ordered ? ordered_tag(registry, name) : tag(registry, name);
        const auto* after = ordered ? next.ordered_tag(registry, name) : next.tag(registry, name);
        if (bool(before) != bool(after) || (before && *before != *after)) return registry + " tag #" + name;
    }
    return {};
}

const std::vector<std::string>* DataPacks::tag(std::string_view registry, std::string_view name) const {
    if (auto* scope = ObserveTags::current_; scope && &scope->packs_ == this)
        scope->reads_.emplace(std::string(registry), with_namespace(name), false);
    const auto r = tags_.find(std::string(registry));
    if (r == tags_.end()) return nullptr;
    const auto t = r->second.find(with_namespace(name));
    return t == r->second.end() ? nullptr : &t->second;
}

const std::vector<std::string>* DataPacks::ordered_tag(std::string_view registry, std::string_view name) const {
    if (auto* scope = ObserveTags::current_; scope && &scope->packs_ == this)
        scope->reads_.emplace(std::string(registry), with_namespace(name), true);
    const auto r = ordered_tags_.find(std::string(registry));
    if (r == ordered_tags_.end()) return nullptr;
    const auto t = r->second.find(with_namespace(name));
    return t == r->second.end() ? nullptr : &t->second;
}

bool DataPacks::optional_call(std::string_view tag, std::string_view function) const {
    const auto found = optional_calls_.find(tag);
    return found != optional_calls_.end() && found->second.contains(function);
}

const std::map<std::string, std::string>& DataPacks::external_files(const std::string& kind) const {
    static const std::map<std::string, std::string> none;
    const auto it = external_files_.find(kind);
    return it == external_files_.end() ? none : it->second;
}

void DataPacks::skip_resource(const std::string& kind, const std::string& id, std::string_view reason) {
    const auto& file = external_files_.at(kind).at(id);
    auto note = std::format("Skipping {}: {}", file, reason);
    std::ranges::replace_if(note, [](unsigned char c) { return c < 32 || c == 127; }, '?');
    notes_.push_back(std::move(note));
    resources_.at(kind).erase(id);
}

std::vector<std::string> DataPacks::replaced_mob_tables() const {
    std::vector<std::string> names;
    const auto* tables = resources("loot_table");
    for (const auto& [id, text] : base_mob_tables_) {
        const auto now = tables ? tables->find(id) : decltype(tables->find(id)){};
        if (!tables || now == tables->end() || now->second != text) names.push_back(id);
    }
    if (tables && !base_mob_tables_.empty())
        for (auto it = tables->lower_bound("minecraft:entities/"); it != tables->end() && it->first.starts_with("minecraft:entities/"); ++it)
            if (!base_mob_tables_.contains(it->first)) names.push_back(it->first);
    return names;
}

const std::string* DataPacks::biome_parameters(const contracts::VersionBundle& bundle, std::string_view preset) const {
    if (bundle.id != base_version_) return nullptr;
    const auto report = biome_parameters_.find(preset);
    if (report == biome_parameters_.end()) return nullptr;
    const auto* lists = resources("worldgen/multi_noise_biome_source_parameter_list");
    if (!lists || !lists->contains(report->first)) return nullptr;
    return &report->second;
}

bool DataPacks::builtin_noise_settings(const contracts::VersionBundle& bundle, std::string_view id) const noexcept {
    return bundle.id == base_version_ && std::ranges::find(base_noise_settings_, id) != base_noise_settings_.end();
}

const std::map<std::string, std::string>* DataPacks::resources(std::string_view kind) const {
    const auto it = resources_.find(std::string(kind));
    return it == resources_.end() ? nullptr : &it->second;
}

} // namespace circuit::data
