// SPDX-License-Identifier: AGPL-3.0-only
#include "pack_reload.hpp"
#include "reward_program.hpp"
#include "wire.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/protocol/nbt_list.hpp>
#include <algorithm>
#include <format>
#include <iostream>
#include <numeric>
#include <ranges>
#include <stdexcept>

namespace circuit::server {
namespace {
using namespace std::string_view_literals;

bool valid_fingerprint(std::string_view name) {
    return name.size() == 21 && name.starts_with("data-") && name.find_first_not_of("0123456789abcdef", 5) == name.npos;
}

constexpr std::size_t list_limit = 65536;
constexpr std::string_view numbered_name = "registry-entries.txt";
storage::Path list_path(const storage::Path& root, const std::string& fingerprint) {
    return root / ("packs-" + fingerprint + ".txt");
}

// Startup deliberately tolerates files outside the implemented subset.
// Do not silently replace working definitions with a partial compilation.
storage::Status check(const contracts::VersionBundle& bundle, const ServerData& active, const ServerData& next, bool starting) {
    if (!next.game || !next.packs || !next.recipe_book || !active.packs || !active.game || !active.recipe_book)
        return std::unexpected("Reload requires data packs.");
    if (!std::ranges::equal(active.registries, next.registries, [&](const auto& a, const auto& b) {
            return a.registry == b.registry && (starting ? std::ranges::mismatch(a.entries, b.entries).in1 == a.entries.end()
                                                         : a.entries == b.entries);
        })) return std::unexpected("The synchronized registries changed. New entries need a start of the server.");
    const auto& packs = *next.packs;
    // DataPacks already distinguishes malformed fixed-registry tags
    // (skipped with a note) from invalid data-driven tags (fatal).
    for (const auto& note : next.functions.notes())
        if (note.starts_with("function ") || note.starts_with("ignored invalid function"))
            return std::unexpected("Circuit cannot run this function. " + note);
    if (const auto* files = packs.resources("item_modifier"))
        for (const auto& [id, text] : *files)
            if (!next.game->item_modifiers.contains(id)) return std::unexpected("Circuit cannot compile item modifier " + id);
    const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
    const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.schema.component_schema);
    rewards::Compiler compiler{packs, tables, codec, next.components, *next.game};
    for (const auto kind : {"predicate"sv, "loot_table"sv, "advancement"sv}) {
        const auto* files = packs.resources(kind);
        if (!files) continue;
        const auto* before = active.packs->resources(kind);
        for (const auto& [id, text] : *files) {
            if (kind == "loot_table" && next.game->reward_tables.contains(id)) continue;
            if (kind == "advancement" && next.recipe_book->advancement_ids.contains(id)) continue;
            if (before) {
                const auto old = before->find(id);
                if (old != before->end() && old->second == text &&
                    !(kind == "loot_table" && active.game->reward_tables.contains(id)) &&
                    !(kind == "advancement" && active.recipe_book->advancement_ids.contains(id))) continue;
            }
            const auto why = std::format("Circuit cannot compile {} {}", kind, id);
            const auto node = auth::Json::parse(text);
            // In talk_broken and shadow, a malformed file removes the
            // advancement. The lower definition stays masked. Keep the
            // refusal for valid JSON that we cannot compile.
            if (!node && kind == "advancement") continue;
            if (!node) return std::unexpected(why);
            if (kind == "loot_table" && id.starts_with("minecraft:blocks/")) {
                const auto block = gameplay::registry::find_block(bundle.schema.content_release, "minecraft:" + id.substr(17));
                if (node->kind() != auth::Json::Kind::object || !block || !next.game->block_loot.contains(*block))
                    return std::unexpected(why);
                continue;
            }
            if (kind != "predicate") return std::unexpected(why);
            compiler.remaining = 32768;
            try {
                if (node->kind() == auth::Json::Kind::array)
                    for (const auto& element : node->items()) (void)compiler.condition(element, 0);
                else (void)compiler.condition(*node, 0);
            } catch (const rewards::Unavailable&) {
                return std::unexpected(why);
            } catch (const std::logic_error&) {
                return std::unexpected(why);
            }
        }
    }
    return {};
}
} // namespace

PackList pack_names(const data::PackOptions& options) {
    PackList names;
    for (const auto& path : options.packs) names.push_back("file/" + path.filename().string());
    return names;
}

std::expected<data::PackOptions, std::string> select_packs(const data::PackOptions& options, const PackList& names) {
    auto result = options;
    result.packs.clear();
    std::map<std::string, std::size_t> choices;
    for (const auto& name : pack_names(options))
        if (name == "file/" || name.find_first_of("\n\r") != name.npos || !choices.emplace(name, choices.size()).second)
            return std::unexpected("Pack selection needs distinct file names.");
    for (const auto& name : names) {
        const auto found = choices.find(name);
        if (found == choices.end()) return std::unexpected("Unknown or repeated data pack " + name);
        result.packs.push_back(options.packs.at(found->second));
        choices.erase(found);
    }
    return result;
}

namespace {
bool archive(const storage::Path& path) { return path.extension() == ".zip"; }

std::vector<storage::Path> entries_of(const data::PackOptions& options) {
    std::vector<storage::Path> found;
    std::error_code error;
    if (!options.folder.empty())
        for (std::filesystem::directory_iterator at(options.folder, error), end; !error && at != end; at.increment(error)) {
            const auto name = at->path().filename().string();
            if (at->is_symlink(error) || name.find_first_of("\n\r") != name.npos) continue;
            if (at->is_directory(error) || (archive(at->path()) && at->is_regular_file(error))) found.push_back(at->path());
        }
    std::ranges::sort(found);
    std::erase_if(found, [&](const auto& path) {
        return std::ranges::contains(options.packs, path.filename(), [](const auto& pack) { return pack.filename(); });
    });
    return found;
}
} // namespace

data::PackOptions find_packs(const contracts::VersionBundle& bundle, const data::PackOptions& options) {
    auto result = options;
    for (auto& path : entries_of(options))
        if (data::readable_pack(path, bundle)) result.packs.push_back(std::move(path));
    return result;
}

std::vector<PackFolder::Entry> PackFolder::list() {
    std::vector<Entry> out;
    const auto add = [&](const storage::Path& path) {
        std::error_code error;
        std::optional<std::string> description;
        if (!std::filesystem::is_regular_file(path, error)) description = data::readable_pack(path, bundle_);
        else {
            const auto time = std::filesystem::last_write_time(path, error);
            const auto size = std::filesystem::file_size(path, error);
            auto& seen = seen_[path];
            if (error || seen.time != time || seen.size != size) seen = {time, size, data::readable_pack(path, bundle_)};
            description = seen.description;
        }
        if (description) out.emplace_back("file/" + path.filename().string(), std::move(*description));
    };
    for (const auto& path : options_.packs) add(path);
    for (const auto& path : entries_of(options_)) add(path);
    return out;
}

NewPack create_pack(const data::PackOptions& options, const std::string& name, const std::string& mcmeta) {
    if (options.folder.empty() || !new_pack_fault(name).empty()) return NewPack::failed;
    const auto root = options.folder / name;
    std::error_code error;
    // The library also reports a name that is free as an error.
    const auto there = std::filesystem::symlink_status(root, error).type();
    if (there != std::filesystem::file_type::not_found) return there == std::filesystem::file_type::none ? NewPack::failed : NewPack::exists;
    storage::PosixFilesystem files;
    const auto bytes = std::as_bytes(std::span(mcmeta));
    return files.create_directories(root / "data") && files.write_file(root / "pack.mcmeta", bytes) && files.sync_directory(root)
        ? NewPack::created : NewPack::failed;
}

std::string_view new_pack_fault(std::string_view name) {
    const auto plain = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'; };
    if (name.empty() || !std::ranges::all_of(name, plain)) return "commands.datapack.create.invalid_name";
    // Names that some file systems do not take.
    auto stem = name.substr(0, name.find('.'));
    if (stem.size() == 4 && stem[3] >= '1' && stem[3] <= '9') {
        stem.remove_suffix(1);
        if (stem == "com" || stem == "lpt") return "commands.datapack.create.invalid_full_name";
    }
    if (name.ends_with('.') || stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") return "commands.datapack.create.invalid_full_name";
    return {};
}

namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

// The content of a component comes first, then the texts that follow it, its
// style and its events. In an event the action is last.
int place_of(std::string_view key) {
    constexpr std::string_view order[]{"text", "translate", "fallback", "with", "keybind", "score", "selector", "separator", "nbt", "interpret",
        "entity", "block", "storage", "extra", "bold", "color", "hover_event", "insertion", "click_event", "id", "uuid", "name", "url", "command",
        "value"};
    const auto found = std::ranges::find(order, key);
    return key == "action" ? 1000 : static_cast<int>(found - std::begin(order));
}
bool is_flag(std::string_view key) {
    return key == "bold" || key == "italic" || key == "underlined" || key == "strikethrough" || key == "obfuscated" || key == "interpret";
}

void write_meta(std::string& out, const Tag& tag, int depth, bool flag = false) {
    const auto line = [&](int deep) { out += '\n' + std::string(static_cast<std::size_t>(deep) * 2, ' '); };
    switch (tag.type()) {
    case TagType::string: out += '"' + json_escape(tag.text()) + '"'; return;
    case TagType::float_: case TagType::double_: out += std::format("{}", tag.real()); return;
    case TagType::int_array: case TagType::list: {
        const auto n = tag.type() == TagType::list ? tag.items().size() : tag.array().size();
        out += '[';
        for (std::size_t i = 0; i < n; ++i) {
            if (i) out += ',';
            line(depth + 1);
            if (tag.type() == TagType::list) write_meta(out, protocol::nbt::list_element(tag.items()[i]), depth + 1);
            else out += std::to_string(tag.array()[i]);
        }
        if (n) line(depth);
        out += ']';
        return;
    }
    case TagType::compound: {
        if (tag.keys().size() == 1 && tag.find("text")) return write_meta(out, *tag.find("text"), depth);
        std::vector<std::size_t> fields(tag.keys().size());
        std::iota(fields.begin(), fields.end(), std::size_t{});
        std::ranges::stable_sort(fields, {}, [&](std::size_t i) { return place_of(tag.keys()[i]); });
        out += '{';
        for (std::size_t n = 0; n < fields.size(); ++n) {
            const auto& key = tag.keys()[fields[n]];
            if (n) out += ',';
            line(depth + 1);
            out += '"' + json_escape(key) + "\": ";
            write_meta(out, tag.items()[fields[n]], depth + 1, is_flag(key));
        }
        if (!fields.empty()) line(depth);
        out += '}';
        return;
    }
    default: out += flag ? (tag.integer() ? "true" : "false") : std::to_string(tag.integer());
    }
}
} // namespace

std::string new_pack_meta(const Tag& description, int format) {
    std::string out = "{\n  \"pack\": {\n    \"description\": ";
    write_meta(out, description, 2);
    return out + std::format(",\n    \"pack_format\": {}\n  }}\n}}", format);
}

std::expected<data::PackOptions, std::string> select_readable(const contracts::VersionBundle& bundle, const data::PackOptions& options,
                                                              const PackList& names) {
    const auto all = find_packs(bundle, options);
    auto there = names;
    if (!options.folder.empty())
        std::erase_if(there, [known = pack_names(all)](const auto& name) {
            return name.starts_with("file/") && name.size() > 5 && name.find('/', 5) == name.npos && !std::ranges::contains(known, name);
        });
    auto result = select_packs(all, there);
    if (result) std::erase_if(result->packs, [&](const auto& path) { return !data::readable_pack(path, bundle); });
    return result;
}

storage::Status save_pack_list(storage::Filesystem& fs, const storage::Path& root, const std::string& fingerprint,
                               const PackList& names, const PackList& disabled) {
    if (!valid_fingerprint(fingerprint)) return std::unexpected("Missing data fingerprint.");
    std::string text;
    for (const auto& name : names) text += name + "\n";
    const auto enabled = text.size();
    for (const auto& name : disabled) text += "-" + name + "\n";
    if (text.size() > list_limit) return std::unexpected("Too many data pack names.");
    const auto path = list_path(root, fingerprint);
    const auto bytes = std::as_bytes(std::span{text});
    if (fs.exists(path)) {
        auto saved = fs.read_file(path);
        if (saved && std::ranges::equal(bytes, *saved)) return {};
        // The same data has the same enabled packs. Others can change.
        const auto known = saved ? std::string_view(reinterpret_cast<const char*>(saved->data()), saved->size()) : std::string_view{};
        if (!saved || known.substr(0, enabled) != std::string_view(text).substr(0, enabled) ||
            (known.size() > enabled && known[enabled] != '-')) return std::unexpected("Conflicting saved pack list.");
    }
    auto temp = path;
    temp += ".tmp";
    if (auto result = fs.write_file(temp, bytes); !result) return result;
    if (auto result = fs.rename(temp, path); !result) return result;
    return fs.sync_directory(root);
}

SavedPacks restore_pack_list(const contracts::VersionBundle& bundle, const storage::Filesystem& fs, const storage::Path& root,
                              const std::string& fingerprint, const data::PackOptions& options) {
    if (!valid_fingerprint(fingerprint)) return {options};
    const auto path = list_path(root, fingerprint);
    if (!fs.exists(path)) return {options};
    const auto bytes = fs.read_file(path);
    if (!bytes || bytes->size() > list_limit) throw std::runtime_error("Unreadable saved pack list");
    std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    PackList names, disabled;
    while (!text.empty()) {
        const auto end = text.find('\n');
        if (end == text.npos) throw std::runtime_error("Invalid saved pack list");
        if (text.starts_with('-')) disabled.emplace_back(text.substr(1, end - 1));
        else names.emplace_back(text.substr(0, end));
        text.remove_prefix(end + 1);
    }
    const auto all = find_packs(bundle, options);
    if (!options.folder.empty())
        std::erase_if(names, [known = pack_names(all)](const auto& name) {
            const bool gone = !std::ranges::contains(known, name);
            if (gone) std::cerr << "Missing data pack " << name << '\n';
            return gone;
        });
    auto selected = select_packs(all, names);
    if (!selected) throw std::runtime_error(selected.error());
    return {std::move(*selected), std::move(disabled)};
}

namespace {
std::string_view kind_of(const RegistryEntries& registry) { return registry.registry.substr(registry.registry.find(':') + 1); }
// How many entries of a registry are the game's own. They come first.
std::size_t own_entries(const contracts::VersionBundle& bundle, const RegistryEntries& registry) {
    if (kind_of(registry) == "enchantment") return enchantment_registry().entries.size();
    const auto* base = synced_registries(bundle.schema.registries);
    if (!base) return 0;
    const auto own = std::ranges::find(*base, registry.registry, &RegistryEntries::registry);
    return own == base->end() ? 0 : own->entries.size();
}
} // namespace

protocol::ComponentContext game_components(const contracts::VersionBundle& bundle, const ServerData& data) {
    auto registries = data.registries;
    for (auto& registry : registries)
        if (std::ranges::contains(data::pack_registries(bundle.protocol), kind_of(registry)))
            registry.entries.resize(std::min(registry.entries.size(), own_entries(bundle, registry)));
    auto own = component_context(bundle, std::move(registries));
    auto out = data.components;
    out.synced = std::move(own.synced);
    out.name_of = std::move(own.name_of);
    out.id_of = std::move(own.id_of);
    out.painting = std::move(own.painting);
    out.painting_name = std::move(own.painting_name);
    return out;
}

std::vector<std::string> numbered_entries(const contracts::VersionBundle& bundle, const ServerData& data) {
    std::vector<std::string> lines;
    if (!synced_registries(bundle.schema.registries)) return lines;
    for (const auto& registry : data.registries) {
        const std::string kind(kind_of(registry));
        if (!data.packs || !std::ranges::contains(data::pack_registries(bundle.protocol), std::string_view(kind))) continue;
        for (const auto name : registry.entries | std::views::drop(own_entries(bundle, registry)))
            if (data.packs->external(kind, name)) lines.push_back(kind + " " + std::string(name));
    }
    return lines;
}

storage::Status save_numbered(storage::Filesystem& fs, const storage::Path& root, const std::vector<std::string>& lines) {
    std::string text;
    for (const auto& line : lines) text += line + "\n";
    const auto path = root / numbered_name;
    const auto bytes = std::as_bytes(std::span{text});
    if (fs.exists(path)) {
        const auto saved = fs.read_file(path);
        if (saved && std::ranges::equal(bytes, *saved)) return {};
    } else if (text.empty()) return {};
    auto temp = path;
    temp += ".tmp";
    if (auto result = fs.write_file(temp, bytes); !result) return result;
    if (auto result = fs.rename(temp, path); !result) return result;
    return fs.sync_directory(root);
}

bool has_numbered(const storage::Filesystem& fs, const storage::Path& root) { return fs.exists(root / numbered_name); }

std::vector<std::string> restore_numbered(const storage::Filesystem& fs, const storage::Path& root) {
    const auto path = root / numbered_name;
    if (!fs.exists(path)) return {};
    const auto bytes = fs.read_file(path);
    if (!bytes || bytes->size() > 16u << 20) throw std::runtime_error("Unreadable registry-entries.txt");
    std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    std::vector<std::string> lines;
    while (!text.empty()) {
        const auto end = text.find('\n');
        if (end == text.npos) throw std::runtime_error("Truncated registry-entries.txt");
        lines.emplace_back(text.substr(0, end));
        text.remove_prefix(end + 1);
    }
    return lines;
}

std::expected<std::shared_ptr<const ServerData>, std::string>
reload_data(const contracts::VersionBundle& bundle, const data::PackOptions& options, const ServerData& active,
            const data::DataPacks::TagReads& generator_tags, bool starting) {
    try {
        const auto experiment = active.experiment();
        auto next = experiment.empty() ? load_server_data(bundle, options) : load_experimental_server_data(bundle, options, experiment);
        if (!next) return std::unexpected(next.error());
        if (active.packs && next->packs)
            if (const auto changed = active.packs->changed_generator_input(*next->packs, generator_tags))
                return std::unexpected("World generation is fixed while the world is open. Changed " + *changed + ".");
        if (auto ok = check(bundle, active, *next, starting); !ok) return std::unexpected(ok.error());
        return std::make_shared<const ServerData>(std::move(*next));
    } catch (const std::exception& e) {
        return std::unexpected(e.what());
    }
}

storage::Status rebind_packs(gameplay::WorldDump& state, const ServerData& active, const ServerData& next) {
    for (auto& player : state.players) {
        if (player.table_recipe >= 0 || player.cutter_recipe >= 0 || player.loom_pattern >= 0)
            return std::unexpected("Close the selected recipe or loom pattern before reloading.");
        if (player.knowledge.empty() && !player.known_crafting.empty()) {
            contracts::KnowledgeData journal;
            for (const auto index : player.known_crafting) {
                if (index >= active.game->crafting.size()) return std::unexpected("Unknown saved recipe number.");
                journal.recipes.emplace(active.game->crafting[index].id, false);
            }
            auto saved = contracts::Knowledge::make(std::move(journal));
            if (!saved) return std::unexpected("Too many saved recipes.");
            player.knowledge = std::move(*saved);
        }
        player.known_crafting.clear();
        for (std::size_t i = 0; i < next.game->crafting.size(); ++i)
            if (player.knowledge.data().recipes.contains(next.game->crafting[i].id))
                player.known_crafting.push_back(static_cast<std::uint32_t>(i));
    }
    if (const auto* tag = next.packs->tag("function", "minecraft:load"); tag && !tag->empty()) {
        // A load already due at this time will resolve against the new stack.
        if (state.time > INT64_MAX || !state.schedule.add({static_cast<std::int64_t>(state.time), true, "minecraft:load"}, true))
            return std::unexpected("No room to run the load functions.");
    }
    return {};
}
} // namespace circuit::server
