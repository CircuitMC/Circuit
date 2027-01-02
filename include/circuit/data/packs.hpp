// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Data packs: the built-in pack of the official server jar an operator
// provides, and data-pack directories and archives, loaded in precedence
// order. Circuit ships no game data: the jar is the operator's own copy,
// checked against the SHA-1 the version bundle records and against the
// version it declares. Files of a later pack replace those of an earlier one
// with the same path; tag files merge unless a later one sets "replace".
// Formats follow minecraft.wiki "Data pack" and "Tag (Java Edition)".
namespace circuit::data {

struct BuiltinStructures;

// The registries clients are told of that take new entries from packs
// (without "minecraft:"). Biomes and dialogs have rules of their own.
[[nodiscard]] std::span<const std::string_view> pack_registries(std::int32_t protocol) noexcept;

// The description of a directory or archive whose pack.mcmeta describes a pack.
[[nodiscard]] std::optional<std::string> readable_pack(const std::filesystem::path&, const contracts::VersionBundle&);

// The built-in experiments, in the order of the jar's own pack list.
inline constexpr std::string_view experiment_names[]{"minecart_improvements", "redstone_experiments", "trade_rebalance"};

// A selection of experiments is one text: their names in pack order,
// joined by '+'. A single name is the common case, and empty is vanilla.
[[nodiscard]] std::vector<std::string_view> split_experiments(std::string_view selection);
[[nodiscard]] constexpr bool selects_experiment(std::string_view selection, std::string_view name) noexcept {
    while (true) {
        const auto end = selection.find('+');
        if (selection.substr(0, end) == name) return !name.empty();
        if (end == std::string_view::npos) return false;
        selection.remove_prefix(end + 1);
    }
}
// Known names only, each at most once.
[[nodiscard]] bool valid_experiments(std::string_view selection);
// Two selections of the same packs, in any order.
[[nodiscard]] bool same_experiments(std::string_view a, std::string_view b);
// The feature flags of a selection with the ordinary one, in the order
// the official servers list them.
[[nodiscard]] std::vector<std::string> feature_flags(std::string_view selection);

struct PackOptions {
    std::filesystem::path vanilla_jar;          // empty: no built-in data
    std::vector<std::filesystem::path> packs;   // directories or .zip archives, lowest precedence first
    std::filesystem::path biome_reports{};      // generated/reports from the same release
    // Entries of packs that a world numbered before, as "enchantment demo:frost"
    // in that order. They keep their numbers, and one that no pack defines any
    // more keeps its place, as saved items may still name it.
    std::vector<std::string> numbered{};
    // A world's own folder. What lies in it is found again on each reload.
    std::filesystem::path folder{};
};

struct PackInfo {
    std::string name;   // "vanilla", a built-in experiment or the file or directory name
    std::string origin; // the path it was read from
    std::string sha256; // of the archive, or the files of a directory or experiment in path order
    std::size_t files{};
    std::string description{}; // plain pack.mcmeta text for the command hover
};

// Whether `entry` is in `registry` ("block", "item", "worldgen/biome"), or
// nullopt when Circuit cannot list that registry: its tags are then not
// loaded, and a note says so.
using RegistryLookup = std::function<std::optional<bool>(std::string_view registry, std::string_view entry)>;

class DataPacks {
public:
    // Built-in experiments load after vanilla and before any external
    // packs. This selects resources, without enabling game rules.
    static std::expected<DataPacks, std::string> load(const contracts::VersionBundle& bundle, const PackOptions& options,
                                                      const RegistryLookup& registries, std::string_view experiments = {});

    [[nodiscard]] const std::vector<PackInfo>& packs() const noexcept { return packs_; }
    [[nodiscard]] bool empty() const noexcept { return packs_.empty(); }
    [[nodiscard]] bool has_vanilla() const noexcept { return !base_version_.empty(); }
    // The selection, set only by verified nested packs. External names do not count.
    [[nodiscard]] std::string_view builtin_experiment() const noexcept { return builtin_experiment_; }
    // Identity of the loaded data: "none", or "data-" and 16 hex digits of
    // SHA-256 over the packs' names and digests in order.
    [[nodiscard]] const std::string& fingerprint() const noexcept { return fingerprint_; }
    // Flattened tags: registry -> tag ("minecraft:mineable/pickaxe") -> entries, sorted.
    [[nodiscard]] const std::map<std::string, std::map<std::string, std::vector<std::string>>>& tags() const noexcept { return tags_; }
    [[nodiscard]] const std::vector<std::string>* tag(std::string_view registry, std::string_view name) const;
    // The same entries in the order the tag files list them (each at its first place).
    [[nodiscard]] const std::vector<std::string>* ordered_tag(std::string_view registry, std::string_view name) const;
    // Members of a function tag that every entry names as optional. The
    // tag survives when such a function turns out to hold an error.
    [[nodiscard]] bool optional_call(std::string_view tag, std::string_view function) const;
    // Include missing tags (which can select a default) and distinguish
    // membership tests from choices by position in the declaration.
    struct TagRead {
        std::string registry, name;
        bool ordered;
        auto operator<=>(const TagRead&) const = default;
    };
    using TagReads = std::set<TagRead>;
    // Observe the synchronous compiler on this thread only. Other users
    // of the immutable pack stack, including save checks, are independent.
    class ObserveTags {
    public:
        ObserveTags(const DataPacks&, TagReads&);
        ~ObserveTags();
        ObserveTags(const ObserveTags&) = delete;
        ObserveTags& operator=(const ObserveTags&) = delete;
    private:
        friend class DataPacks;
        static thread_local ObserveTags* current_;
        ObserveTags* previous_;
        const DataPacks& packs_;
        TagReads& reads_;
    };
    [[nodiscard]] std::optional<std::string> changed_generator_input(const DataPacks& next, const TagReads&) const;
    // Owned by this stack, keyed by namespaced ID. Most kinds contain JSON.
    // "function" holds source text. "structure" holds external .nbt file
    // bytes, including embedded NULs, without interpreting the template.
    [[nodiscard]] const std::map<std::string, std::string>* resources(std::string_view kind) const;
    // Winning external recipes, loot tables, predicates and item modifiers,
    // by id. Keep the actual pack and overlay path for compiler diagnostics.
    [[nodiscard]] const std::map<std::string, std::string>& external_files(const std::string& kind) const;
    // Whether the winning definition is an external pack's, not the jar's.
    [[nodiscard]] bool external(std::string_view kind, std::string_view id) const;
    // During compilation only. Precedence and the fingerprint are already
    // final, so dropping a broken file cannot uncover another definition.
    void skip_resource(const std::string& kind, const std::string& id, std::string_view reason);
    // Only definitions still supplied by the verified base pack qualify.
    // A filter, a replacement, or a same-named directory cannot opt in.
    [[nodiscard]] bool builtin_noise_settings(const contracts::VersionBundle& bundle, std::string_view id) const noexcept;
    // The loot tables of mobs whose text is no longer the verified base
    // pack's: replaced, hidden by a filter, or new. Empty without that pack.
    [[nodiscard]] std::vector<std::string> replaced_mob_tables() const;
    // Reports are private to the operator. They are never pack resources
    // and cannot be replaced by a file in a data pack.
    [[nodiscard]] const std::string* biome_parameters(const contracts::VersionBundle& bundle, std::string_view preset) const;
    [[nodiscard]] const std::vector<std::string>& notes() const noexcept { return notes_; }
    void note(std::string text) { notes_.push_back(std::move(text)); }
    // During compilation only: a definition for an entry whose pack is gone.
    void stand_in(const std::string& kind, const std::string& id, std::string json);
    // The official jar's English translations (assets/minecraft/lang/en_us.json):
    // key -> text; empty without the jar.
    [[nodiscard]] const std::map<std::string, std::string>& language() const noexcept { return language_; }

private:
    friend class StructureArchive;
    // A lifetime-bound view of the selected server archive. Binary
    // entries never enter the resource map used for world export.
    std::shared_ptr<const BuiltinStructures> templates_;
    std::vector<PackInfo> packs_;
    std::string builtin_experiment_;
    std::string fingerprint_{"none"};
    std::map<std::string, std::map<std::string, std::vector<std::string>>> tags_;
    std::map<std::string, std::map<std::string, std::vector<std::string>>> ordered_tags_;
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> optional_calls_;
    std::map<std::string, std::map<std::string, std::string>> resources_;
    std::map<std::string, std::map<std::string, std::string>> external_files_;
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> external_ids_;
    std::string base_version_;
    std::vector<std::string> base_noise_settings_;
    std::map<std::string, std::string> base_mob_tables_;
    std::map<std::string, std::string, std::less<>> biome_parameters_;
    std::vector<std::string> notes_;
    std::map<std::string, std::string> language_;
};

// The tag registries Circuit reads: tag directories under data/<namespace>/tags/.
std::span<const std::string_view> tag_registries() noexcept;

} // namespace circuit::data
