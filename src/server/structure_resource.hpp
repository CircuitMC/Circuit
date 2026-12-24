// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../data/structure_archive.hpp"
#include <circuit/contracts/command_storage.hpp>
#include <circuit/protocol/nbt.hpp>
#include <functional>
#include <optional>

namespace circuit::server::template_nbt {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

std::expected<Tag, std::string> read_root(std::string_view bytes);
// A structure as a structure block saves it, with the contents of its blocks.
// The size holds for the file and for its expanded form: every template within
// the limits of contracts::editor::Template fits, see write_template_file.
inline constexpr std::size_t max_template_file = 64u << 20, max_template_tags = 8u << 20;
std::expected<Tag, std::string> read_saved_root(std::string_view bytes);
bool fields(const Tag&, std::initializer_list<std::string_view>);
bool list_of(const Tag*, TagType);
std::optional<contracts::BlockPos> coordinates(const Tag*);
bool inside(contracts::BlockPos, contracts::BlockPos size);

// All template readers use the same checked source. A bad override must
// not silently switch the structure to a different archive or release.
template<class Decode>
auto load(const contracts::VersionBundle& bundle, const data::DataPacks& packs,
          std::string_view id, Decode&& decode) -> std::invoke_result_t<Decode, std::string_view> {
    if (!contracts::valid_storage_id(id)) return std::unexpected("invalid template identifier");
    if (const auto* files = packs.resources("structure")) {
        const auto item = files->find(std::string(id));
        if (item != files->end()) return decode(item->second);
    }
    auto bytes = data::StructureArchive::read(packs, bundle, id);
    if (!bytes) return std::unexpected(bytes.error());
    return decode(*bytes);
}
} // namespace circuit::server::template_nbt
