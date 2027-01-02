// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "storage_command.hpp"
#include "../server/storage_syntax.hpp"

namespace circuit::view::storage {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using command_feedback::CommandError;

template<class T> using Result = std::expected<T, CommandError>;

using server::nbt_path::Step;
using server::nbt_path::Values;
struct Path {
    std::string_view text;
    server::nbt_path::Path steps;
};
using server::storage_edit::Operation;
using server::storage_edit::Edit;

[[nodiscard]] std::unexpected<CommandError> unsupported();
[[nodiscard]] Result<Path> parse_path(std::string_view token);
[[nodiscard]] Result<Values> select(Tag root, const Path& path);
[[nodiscard]] Result<StorageAnswer> change(const Tag& root, std::string id, const Path& path,
                                            const Edit&, bool modern, bool silent = false);
// What a block or an entity holds after an edit, and the result of the command. Unlike a storage they keep nothing of an edit
// that fails.
struct EditedRoot {
    Tag data;
    std::int32_t modified{};
};
[[nodiscard]] Result<EditedRoot> edited_root(const Tag& root, const Path& path, const Edit&, bool modern);
[[nodiscard]] Result<Edit> resolved_edit(const server::storage_syntax::Instruction&, bool modern,
                                           std::optional<Tag> input);
[[nodiscard]] Result<StorageAnswer> evaluate(const server::storage_syntax::Instruction&, bool modern,
                                             const StorageView&, std::optional<Tag> input);
} // namespace circuit::view::storage
