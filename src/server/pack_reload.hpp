// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "server_data.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/storage/filesystem.hpp>

namespace circuit::server {

// Names are relative to the configured catalogue. Never interpret an
// argument from a client or a file of the world as a filesystem path.
using PackList = std::vector<std::string>;
[[nodiscard]] PackList pack_names(const data::PackOptions&);
[[nodiscard]] std::expected<data::PackOptions, std::string> select_packs(const data::PackOptions&, const PackList&);

// A reload leaves out the packs whose pack.mcmeta cannot be read.
[[nodiscard]] std::expected<data::PackOptions, std::string> select_readable(const contracts::VersionBundle&, const data::PackOptions&,
                                                                            const PackList&);

// The existing checkpoint fingerprint selects the matching list. An
// interrupted reload can leave an unused list, never a new active pointer.
[[nodiscard]] storage::Status save_pack_list(storage::Filesystem&, const storage::Path&, const std::string& fingerprint,
                                              const PackList&);
[[nodiscard]] data::PackOptions restore_pack_list(const storage::Filesystem&, const storage::Path&,
                                                   const std::string& fingerprint, const data::PackOptions&);

// The numbers of entries that packs add to registries, such as their own
// enchantments, in a file that only grows. Saved items refer to them.
[[nodiscard]] std::vector<std::string> numbered_entries(const contracts::VersionBundle&, const ServerData&);
[[nodiscard]] storage::Status save_numbered(storage::Filesystem&, const storage::Path&, const std::vector<std::string>&);
[[nodiscard]] std::vector<std::string> restore_numbered(const storage::Filesystem&, const storage::Path&);
[[nodiscard]] bool has_numbered(const storage::Filesystem&, const storage::Path&);
// What item components may refer to without any entry of a pack.
[[nodiscard]] protocol::ComponentContext game_components(const contracts::VersionBundle&, const ServerData&);

[[nodiscard]] std::expected<std::shared_ptr<const ServerData>, std::string>
reload_data(const contracts::VersionBundle&, const data::PackOptions&, const ServerData& active,
            const data::DataPacks::TagReads& generator_tags = {});

// Bind rule ordinals through recipe names before changing the data of a
// live world. Leave all other state in the dump, including command storage.
[[nodiscard]] storage::Status rebind_packs(gameplay::WorldDump&, const ServerData& active, const ServerData& next);
} // namespace circuit::server
