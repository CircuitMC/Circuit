// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "server_data.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/storage/filesystem.hpp>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace circuit::server {

// Names are relative to the configured catalogue. Never interpret an
// argument from a client or a file of the world as a filesystem path.
using PackList = std::vector<std::string>;
[[nodiscard]] PackList pack_names(const data::PackOptions&);
[[nodiscard]] std::expected<data::PackOptions, std::string> select_packs(const data::PackOptions&, const PackList&);

// The configured packs followed by those in the folder of the world, by
// name. One that is configured under the same name hides the other.
[[nodiscard]] data::PackOptions find_packs(const contracts::VersionBundle&, const data::PackOptions&);
// The names and descriptions of the same packs, for the clients. An archive
// is read again only when it changes.
class PackFolder {
public:
    using Entry = std::pair<std::string, std::string>;
    PackFolder(const contracts::VersionBundle& bundle, data::PackOptions options) : bundle_(bundle), options_(std::move(options)) {}
    [[nodiscard]] std::vector<Entry> list();

private:
    struct Seen {
        std::filesystem::file_time_type time;
        std::uintmax_t size;
        std::optional<std::string> description;
    };
    const contracts::VersionBundle& bundle_;
    data::PackOptions options_;
    std::map<std::filesystem::path, Seen> seen_;
};

// Creates a pack with nothing but its description in the folder of the
// world. The name has been checked.
enum class NewPack { created, exists, failed };
[[nodiscard]] NewPack create_pack(const data::PackOptions&, const std::string& name, const std::string& mcmeta);
// The translation key of what is wrong with the name of a new pack.
[[nodiscard]] std::string_view new_pack_fault(std::string_view name);
// The text of its pack.mcmeta as the official server writes it, from a
// description in the network form.
[[nodiscard]] std::string new_pack_meta(const protocol::nbt::Tag& description, int format);

// A reload leaves out the packs that are gone and those whose pack.mcmeta
// cannot be read.
[[nodiscard]] std::expected<data::PackOptions, std::string> select_readable(const contracts::VersionBundle&, const data::PackOptions&,
                                                                            const PackList&);

// The existing checkpoint fingerprint selects the matching list. An
// interrupted reload can leave an unused list, never a new active pointer.
[[nodiscard]] storage::Status save_pack_list(storage::Filesystem&, const storage::Path&, const std::string& fingerprint,
                                              const PackList&, const PackList& disabled = {});
struct SavedPacks {
    data::PackOptions options;
    PackList disabled{}; // packs that a player turned off. Others that appear are enabled
};
[[nodiscard]] SavedPacks restore_pack_list(const contracts::VersionBundle&, const storage::Filesystem&, const storage::Path&,
                                            const std::string& fingerprint, const data::PackOptions&);

// The numbers of entries that packs add to registries, such as their own
// enchantments, in a file that only grows. Saved items refer to them.
[[nodiscard]] std::vector<std::string> numbered_entries(const contracts::VersionBundle&, const ServerData&);
[[nodiscard]] storage::Status save_numbered(storage::Filesystem&, const storage::Path&, const std::vector<std::string>&);
[[nodiscard]] std::vector<std::string> restore_numbered(const storage::Filesystem&, const storage::Path&);
[[nodiscard]] bool has_numbered(const storage::Filesystem&, const storage::Path&);
// What item components may refer to without any entry of a pack.
[[nodiscard]] protocol::ComponentContext game_components(const contracts::VersionBundle&, const ServerData&);

// While a world starts, packs can also add entries to registries.
[[nodiscard]] std::expected<std::shared_ptr<const ServerData>, std::string>
reload_data(const contracts::VersionBundle&, const data::PackOptions&, const ServerData& active,
            const data::DataPacks::TagReads& generator_tags = {}, bool starting = false);

// Bind rule ordinals through recipe names before changing the data of a
// live world. Leave all other state in the dump, including command storage.
[[nodiscard]] storage::Status rebind_packs(gameplay::WorldDump&, const ServerData& active, const ServerData& next);
} // namespace circuit::server
