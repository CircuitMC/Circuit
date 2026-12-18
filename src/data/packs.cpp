// SPDX-License-Identifier: AGPL-3.0-only
#include "pack_filter.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/data/zip.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <fstream>
#include <limits>
#include <openssl/evp.h>
#include <set>

namespace circuit::data {
namespace fs = std::filesystem;
using auth::Json;

namespace {
constexpr std::array<std::string_view, 14> known_tag_registries{
    "block", "item", "entity_type", "fluid", "game_event", "damage_type", "enchantment", "banner_pattern",
    "instrument", "painting_variant", "point_of_interest_type", "cat_variant", "dialog", "function",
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
    std::map<std::string, std::string> files;
    std::string language; // the jar's English language file (JSON), when it has one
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
                                                                 std::string_view experiment = {}) {
    const auto meta = Json::parse(text);
    if (!meta || meta->kind() != Json::Kind::object) return std::unexpected(std::format("{}: invalid pack.mcmeta", origin));
    const auto* pack = meta->find("pack");
    const auto format = format_number(pack ? pack->find("pack_format") : nullptr);
    if (!format) return std::unexpected(std::format("{}: pack.mcmeta has no valid pack_format", origin));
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
    if (*format != want && !includes_format(pack->find("supported_formats"), want).value_or(false))
        return std::unexpected(std::format("{}: data pack format {} does not include {}'s format {}", origin, *format, bundle.game_version, want));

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
                                                                 std::string_view experiment) {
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
    std::string prefix;
    if (!experiment.empty()) {
        prefix = std::format("{}{}/", experiments, experiment);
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
        const bool nested = e.name.starts_with(experiments);
        if (nested && (prefix.empty() || !e.name.starts_with(prefix))) continue;
        const auto path = std::string_view(e.name).substr(nested ? prefix.size() : 0);
        if (!path.starts_with("data/")) continue;
        auto content = inner->read(e, std::size_t{16} << 20);
        if (!content) return std::unexpected(content.error());
        (nested ? out.back() : out.front()).files.emplace(path, text_of(*content));
    }
    if (!experiment.empty()) {
        auto& selected = out.back();
        selected.info.sha256 = digest(selected.files);
        selected.files.erase("pack.mcmeta");
    }
    for (auto& pack : out) pack.info.files = pack.files.size();
    if (const auto* lang = inner->find("assets/minecraft/lang/en_us.json"))
        if (auto content = inner->read(*lang, std::size_t{16} << 20)) out.front().language = text_of(*content);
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

constexpr std::string_view structure_suffix = ".nbt";
constexpr std::size_t structure_limit = 2u << 20;

bool structure_file(std::string_view key) {
    if (!key.starts_with("data/") || !key.ends_with(structure_suffix)) return false;
    const auto slash = key.find('/', 5);
    return slash != std::string_view::npos && key.substr(slash).starts_with("/structure/");
}

// Charge the three independent limits before merging packs or applying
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
    SourceBudget programs, tags, structures{4096, 16u << 20};
};

std::expected<PackFiles, std::string> archive_pack(const fs::path& path, const contracts::VersionBundle& bundle,
                                                  ExternalBudget& budget) {
    auto bytes = read_file(path);
    if (!bytes) return std::unexpected(bytes.error());
    auto zip = ZipArchive::open(*bytes);
    if (!zip) return std::unexpected(std::format("{}: {}", path.string(), zip.error()));
    const auto* meta = zip->find("pack.mcmeta");
    if (!meta) return std::unexpected(std::format("{}: no pack.mcmeta", path.string()));
    const auto meta_text = zip->read(*meta);
    if (!meta_text) return std::unexpected(meta_text.error());
    PackFiles out;
    const auto layers = check_meta(text_of(*meta_text), bundle, path.string(), out.filter);
    if (!layers) return std::unexpected(layers.error());
    out.info = {path.filename().string(), path.string(), hex_digest(*bytes, EVP_sha256()), 0};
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
            if (structure && !budget.structures.charge(e->size)) return std::unexpected("structure source budget exceeded");
            const auto limit = structure ? structure_limit : (function || tag ? 1u << 20 : 16u << 20);
            auto content = zip->read(*e, limit);
            if (!content) return std::unexpected(content.error());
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
    const auto layers = check_meta(text_of(*meta), bundle, root.string(), out.filter);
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
                if (!function && !structure && !function_tag_file(key)) key = fs::relative(entry.path(), folder).generic_string();
                if (function_file(key) != function || structure_file(key) != structure || out.files.contains(key)) continue;
                const bool tag = function_tag_file(key);
                if ((function || tag) && (entry.is_symlink() || fs::is_symlink(data)))
                    return std::unexpected("symlink in function source");
                if (structure && (entry.is_symlink() || fs::is_symlink(data)))
                    return std::unexpected("symlink in structure source");
                const auto limit = structure ? structure_limit : (function || tag ? 1u << 20 : 16u << 20);
                auto content = read_file(entry.path(), limit);
                if (!content) return std::unexpected(content.error());
                if (function && !budget.programs.charge(content->size())) return std::unexpected("function source budget exceeded");
                if (tag && !budget.tags.charge(content->size())) return std::unexpected("function tag source budget exceeded");
                if (structure && !budget.structures.charge(content->size())) return std::unexpected("structure source budget exceeded");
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
    out.info = {root.filename().string(), root.string(), std::move(hash), out.files.size()};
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

// A tag file's values, before flattening: entries and "#tag" references,
// each required or not.
struct TagValue {
    std::string id;
    bool required{true};
};
std::expected<std::pair<bool, std::vector<TagValue>>, std::string> parse_tag(
    const std::string& text, const std::string& where, bool function) {
    const auto json = Json::parse(text);
    if (!json || json->kind() != Json::Kind::object) return std::unexpected(std::format("{}: invalid JSON", where));
    const auto* values = json->find("values");
    if (!values || values->kind() != Json::Kind::array) return std::unexpected(std::format("{}: no values", where));
    const auto* replace = json->find("replace");
    if (function && replace && replace->kind() != Json::Kind::boolean)
        return std::unexpected(std::format("{}: replace must be boolean", where));
    std::vector<TagValue> out;
    for (const auto& v : values->items()) {
        if (v.kind() == Json::Kind::string) {
            out.push_back({v.as_string(), true});
        } else if (v.kind() == Json::Kind::object && v.string("id")) {
            const auto* required = v.find("required");
            if (function && required && required->kind() != Json::Kind::boolean)
                return std::unexpected(std::format("{}: required must be boolean", where));
            out.push_back({*v.string("id"), !required || required->as_bool()});
        } else {
            return std::unexpected(std::format("{}: invalid tag value", where));
        }
        if (function) {
            std::string_view id = out.back().id;
            if (id.starts_with('#')) id.remove_prefix(1);
            if (!bounded_id(id))
                return std::unexpected(std::format("{}: invalid function tag member", where));
        }
    }
    return std::pair{replace && replace->kind() == Json::Kind::boolean && replace->as_bool(), std::move(out)};
}
} // namespace

std::span<const std::string_view> tag_registries() noexcept { return known_tag_registries; }

std::expected<DataPacks, std::string> DataPacks::load(const contracts::VersionBundle& bundle, const PackOptions& options,
                                                      const RegistryLookup& registries, std::string_view experiment) {
    std::vector<PackFiles> packs;
    if (!experiment.empty()) {
        if (options.vanilla_jar.empty()) return std::unexpected("a built-in experiment requires the official server jar");
        if (experiment.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string_view::npos)
            return std::unexpected("invalid built-in pack name");
    }
    if (!options.vanilla_jar.empty()) {
        auto v = vanilla_packs(options.vanilla_jar, bundle, experiment);
        if (!v) return std::unexpected(v.error());
        packs = std::move(*v);
    }
    ExternalBudget budget;
    for (const auto& p : options.packs) {
        std::error_code ec;
        auto pack = fs::is_directory(p, ec) ? directory_pack(p, bundle, budget) : archive_pack(p, bundle, budget);
        if (!pack) return std::unexpected(pack.error());
        packs.push_back(std::move(*pack));
    }
    if (auto ok = filter_files(packs); !ok) return std::unexpected(ok.error());
    DataPacks out;
    out.builtin_experiment_ = experiment;
    // Precedence: later packs replace earlier files; tag files merge.
    std::map<std::pair<std::string, std::string>, std::vector<TagValue>> raw_tags;
    std::set<std::string> skipped;
    std::size_t function_links = 65536;
    for (auto& pack : packs) {
        for (auto& [path, text] : pack.files) {
            const auto at = locate(path);
            if (!at) continue;
            if (!at->tag) {
                if (at->kind == "structure" && (!bounded_id(at->id) || at->id.starts_with(".:") || at->id.starts_with("..:")))
                    return std::unexpected(std::format("{}: invalid structure path", path));
                out.resources_[at->kind][at->id] = std::move(text);
                continue;
            }
            // Function tags refer to final pack resources, not to numbered
            // client registries. Resolve them after overlays and filters.
            const bool function = at->kind == "function";
            if (!function && (!registries || !registries(at->kind, ""))) {
                skipped.insert(at->kind);
                continue;
            }
            auto parsed = parse_tag(text, std::format("{} ({})", path, pack.info.name), function);
            if (!parsed) return std::unexpected(parsed.error());
            if (function) {
                if (!bounded_id(at->id)) return std::unexpected(std::format("{}: invalid function tag path", path));
                if (parsed->second.size() > function_links)
                    return std::unexpected(std::format("{}: function tag limit exceeded", path));
                function_links -= parsed->second.size();
            }
            auto& values = raw_tags[{at->kind, at->id}];
            if (parsed->first) values.clear();
            values.insert(values.end(), parsed->second.begin(), parsed->second.end());
        }
        out.packs_.push_back(pack.info);
        if (!pack.language.empty())
            if (const auto json = Json::parse(pack.language); json && json->kind() == Json::Kind::object)
                for (const auto& [key, value] : json->members())
                    if (value.kind() == Json::Kind::string) out.language_[key] = value.as_string();
    }
    for (const auto& s : skipped) out.notes_.push_back(std::format("tags of {} are not loaded: Circuit cannot list that registry", s));
    // Flattening: references resolve recursively; a cycle or a missing
    // required entry fails the load, as it fails a reload in the target version.
    std::map<std::pair<std::string, std::string>, std::vector<std::string>> resolved;
    // The same entries in the order the files list them, each at its first place.
    std::map<std::pair<std::string, std::string>, std::vector<std::string>> in_order;
    std::set<std::pair<std::string, std::string>> resolving;
    const auto* dialogs = out.resources("dialog");
    const auto* functions = out.resources("function");
    // Check both active recursion and the depth of already resolved inputs.
    // Charge duplicate nested traversals too, even when the result is tiny.
    constexpr std::size_t max_function_depth = 32;
    std::map<std::string, std::size_t> function_depth;
    std::size_t function_visits = 1u << 20, function_members = 65536;
    std::function<std::expected<const std::vector<std::string>*, std::string>(const std::pair<std::string, std::string>&)> resolve;
    resolve = [&](const std::pair<std::string, std::string>& key) -> std::expected<const std::vector<std::string>*, std::string> {
        if (const auto it = resolved.find(key); it != resolved.end()) return &it->second;
        const auto raw = raw_tags.find(key);
        if (raw == raw_tags.end()) return std::unexpected(std::format("tag #{} of {} does not exist", key.second, key.first));
        if (!resolving.insert(key).second) return std::unexpected(std::format("tag #{} of {} refers to itself", key.second, key.first));
        const bool function = key.first == "function";
        std::size_t depth = 1;
        if (function && resolving.size() > max_function_depth)
            return std::unexpected(std::format("function tag #{} exceeds nesting depth", key.second));
        std::set<std::string> entries;
        std::vector<std::string> ordered;
        const auto add = [&](const std::string& id) {
            if (entries.insert(id).second) ordered.push_back(id);
        };
        for (const auto& v : raw->second) {
            if (v.id.starts_with('#')) {
                const auto sub_key = std::pair{key.first, with_namespace(v.id.substr(1))};
                const auto sub = resolve(sub_key);
                if (!sub) {
                    // Optional references may omit a missing tag. They must
                    // not conceal a cycle, malformed target or budget error.
                    if (v.required || (function && raw_tags.contains(sub_key))) return std::unexpected(sub.error());
                    continue;
                }
                const auto& nested = in_order.at(sub_key);
                if (function) {
                    depth = std::max(depth, 1 + function_depth.at(sub_key.second));
                    if (depth > max_function_depth || nested.size() > function_visits)
                        return std::unexpected(std::format("function tag #{} exceeds nesting budget", key.second));
                    function_visits -= nested.size();
                }
                for (const auto& id : nested) add(id);
            } else {
                const auto id = with_namespace(v.id);
                const auto known = function ? std::optional{functions && functions->contains(id)} : registries(key.first, id);
                // A known dialog can still have been removed by a pack
                // filter. Resolve against the final stack while the tag
                // still distinguishes optional from required members.
                const bool present = key.first != "dialog" || (dialogs && dialogs->contains(id));
                if (known && *known && present) add(id);
                else if (v.required)
                    return std::unexpected(std::format("tag #{} of {} lists {}, which the registry does not have", key.second, key.first, id));
            }
        }
        if (function) {
            if (ordered.size() > function_members)
                return std::unexpected(std::format("function tag #{} exceeds member budget", key.second));
            function_members -= ordered.size();
            function_depth.emplace(key.second, depth);
        }
        resolving.erase(key);
        in_order[key] = std::move(ordered);
        return &(resolved[key] = std::vector<std::string>(entries.begin(), entries.end()));
    };
    for (const auto& [key, values] : raw_tags) {
        auto r = resolve(key);
        if (!r) return std::unexpected(r.error());
        out.tags_[key.first][key.second] = **r;
        out.ordered_tags_[key.first][key.second] = in_order[key];
    }
    if (!out.packs_.empty()) {
        std::vector<std::byte> ids;
        for (const auto& p : out.packs_)
            for (const auto c : p.name + ":" + p.sha256 + ";") ids.push_back(static_cast<std::byte>(c));
        out.fingerprint_ = "data-" + hex_digest(ids, EVP_sha256()).substr(0, 16);
    }
    return out;
}

const std::vector<std::string>* DataPacks::tag(std::string_view registry, std::string_view name) const {
    const auto r = tags_.find(std::string(registry));
    if (r == tags_.end()) return nullptr;
    const auto t = r->second.find(with_namespace(name));
    return t == r->second.end() ? nullptr : &t->second;
}

const std::vector<std::string>* DataPacks::ordered_tag(std::string_view registry, std::string_view name) const {
    const auto r = ordered_tags_.find(std::string(registry));
    if (r == ordered_tags_.end()) return nullptr;
    const auto t = r->second.find(with_namespace(name));
    return t == r->second.end() ? nullptr : &t->second;
}

const std::map<std::string, std::string>* DataPacks::resources(std::string_view kind) const {
    const auto it = resources_.find(std::string(kind));
    return it == resources_.end() ? nullptr : &it->second;
}

} // namespace circuit::data
