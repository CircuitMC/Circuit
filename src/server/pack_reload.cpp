// SPDX-License-Identifier: AGPL-3.0-only
#include "pack_reload.hpp"
#include "reward_program.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <format>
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
storage::Status check(const contracts::VersionBundle& bundle, const ServerData& active, const ServerData& next) {
    if (!next.game || !next.packs || !next.recipe_book || !active.packs || !active.game || !active.recipe_book)
        return std::unexpected("Reload requires data packs.");
    if (!std::ranges::equal(active.registries, next.registries, [](const auto& a, const auto& b) {
            return a.registry == b.registry && a.entries == b.entries;
        })) return std::unexpected("The synchronized registries changed.");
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

std::expected<data::PackOptions, std::string> select_readable(const contracts::VersionBundle& bundle, const data::PackOptions& options,
                                                              const PackList& names) {
    auto result = select_packs(options, names);
    if (result) std::erase_if(result->packs, [&](const auto& path) { return !data::readable_pack(path, bundle); });
    return result;
}

storage::Status save_pack_list(storage::Filesystem& fs, const storage::Path& root, const std::string& fingerprint,
                               const PackList& names) {
    if (!valid_fingerprint(fingerprint)) return std::unexpected("Missing data fingerprint.");
    std::string text;
    for (const auto& name : names) text += name + "\n";
    if (text.size() > list_limit) return std::unexpected("Too many data pack names.");
    const auto path = list_path(root, fingerprint);
    const auto bytes = std::as_bytes(std::span{text});
    if (fs.exists(path)) {
        auto saved = fs.read_file(path);
        if (!saved || !std::ranges::equal(bytes, *saved)) return std::unexpected("Conflicting saved pack list.");
        return {};
    }
    auto temp = path;
    temp += ".tmp";
    if (auto result = fs.write_file(temp, bytes); !result) return result;
    if (auto result = fs.rename(temp, path); !result) return result;
    return fs.sync_directory(root);
}

data::PackOptions restore_pack_list(const storage::Filesystem& fs, const storage::Path& root,
                                     const std::string& fingerprint, const data::PackOptions& options) {
    if (!valid_fingerprint(fingerprint)) return options;
    const auto path = list_path(root, fingerprint);
    if (!fs.exists(path)) return options;
    const auto bytes = fs.read_file(path);
    if (!bytes || bytes->size() > list_limit) throw std::runtime_error("Unreadable saved pack list");
    std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    PackList names;
    while (!text.empty()) {
        const auto end = text.find('\n');
        if (end == text.npos) throw std::runtime_error("Invalid saved pack list");
        names.emplace_back(text.substr(0, end));
        text.remove_prefix(end + 1);
    }
    auto selected = select_packs(options, names);
    if (!selected) throw std::runtime_error(selected.error());
    return std::move(*selected);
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
            const data::DataPacks::TagReads& generator_tags) {
    try {
        const auto experiment = active.experiment();
        auto next = experiment.empty() ? load_server_data(bundle, options) : load_experimental_server_data(bundle, options, experiment);
        if (!next) return std::unexpected(next.error());
        if (active.packs && next->packs)
            if (const auto changed = active.packs->changed_generator_input(*next->packs, generator_tags))
                return std::unexpected("World generation is fixed while the world is open. Changed " + *changed + ".");
        if (auto ok = check(bundle, active, *next); !ok) return std::unexpected(ok.error());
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
