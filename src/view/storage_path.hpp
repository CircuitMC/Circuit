// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "storage_command.hpp"

namespace circuit::view::storage {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using command_feedback::CommandError;

template<class T> using Result = std::expected<T, CommandError>;

struct Step {
    enum Kind { field, index, all, filter } kind;
    std::string_view prefix;
    std::string key{};
    int position{};
    Tag pattern{};
};
using Path = std::vector<Step>;
using Values = std::vector<Tag>;
enum class Operation { set, merge, insert, remove };
struct Edit {
    Operation action;
    int index{};
    Values values{};
};

[[nodiscard]] std::unexpected<CommandError> unsupported();
[[nodiscard]] Result<Path> parse_path(std::string_view token);
[[nodiscard]] Result<Values> select(Tag root, std::span<const Step> path);
[[nodiscard]] Result<StorageAnswer> change(const Tag& root, std::string id, std::span<const Step> path,
                                            const Edit&, bool modern);
} // namespace circuit::view::storage
