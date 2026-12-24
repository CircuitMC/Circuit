// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <circuit/contracts/editor_cell.hpp>
#include <circuit/contracts/structure_record.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/template_host.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The save formats of structure blocks, jigsaw blocks and structure files.
namespace circuit::server {

// The fields as a client and the chunk files see them. With a position also
// what the chunk files and /data add.
[[nodiscard]] protocol::nbt::Tag editor_data(const contracts::editor::Record&, int protocol,
                                             std::optional<contracts::BlockPos> pos = {});
// The block entity type of a block with such fields, the same in both versions.
[[nodiscard]] constexpr std::int32_t editor_type(const contracts::editor::Record& r) noexcept { return r.jigsaw() ? 32 : 21; }
// Reads what a command or a file gives. Missing fields take the values that
// the version gives them. The mode follows the tag, or with `keep_mode` the
// block. No value: the tag has fields that Circuit cannot keep, or 1.21.4
// refuses one of its names.
[[nodiscard]] std::optional<contracts::editor::Record> read_editor_data(const protocol::nbt::Tag&, gameplay::BlockState,
                                                                        int protocol, bool keep_mode = false);

// A structure file: compressed NBT.
[[nodiscard]] std::expected<contracts::editor::Template, std::string> read_template_file(const contracts::VersionBundle&, std::string_view bytes);
[[nodiscard]] std::expected<std::string, std::string> write_template_file(const contracts::VersionBundle&, const contracts::editor::Template&);
// Where the file of a name lies below a world directory; no value when the
// name would leave it.
[[nodiscard]] std::optional<std::filesystem::path> template_path(const std::filesystem::path& world, std::string_view name);

// The structures below `world`/generated, as many as the library holds. Adds
// a line for each file that cannot be read.
void read_template_files(const contracts::VersionBundle&, const std::filesystem::path& world, contracts::editor::TemplateLibrary&,
                         std::vector<std::string>& notes);
// Writes one structure, first under another name so that a file is whole.
[[nodiscard]] std::expected<void, std::string> store_template_file(const contracts::VersionBundle&, const std::filesystem::path& world,
                                                                   std::string_view name, const contracts::editor::Template&);
// The same for a file that write_template_file made.
[[nodiscard]] std::expected<void, std::string> store_template_bytes(const std::filesystem::path& world, std::string_view name,
                                                                    std::string_view bytes);
// The structure in a file of the world; null when there is none.
[[nodiscard]] std::expected<contracts::editor::TemplateHandle, std::string> find_template_file(
    const contracts::VersionBundle&, const std::filesystem::path& world, std::string_view name);

// The service of the simulation. The packs outlive the result; without them
// only the world's own structures are found.
[[nodiscard]] gameplay::TemplateHost::Handle template_host(const contracts::VersionBundle&, const data::DataPacks*,
                                                           std::optional<protocol::ComponentContext> components,
                                                           std::shared_ptr<const gameplay::GameData> data);
} // namespace circuit::server
