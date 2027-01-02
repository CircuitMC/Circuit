// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_reader.hpp"
#include "storage_edit.hpp"

// Shared syntax for direct storage commands and function compilation.
// Successful instructions own all strings, tags and paths. Source token
// indices are used only while binding a selector or position.
namespace circuit::server::storage_syntax {
struct Path {
    std::string token;
    nbt_path::Path steps;
};
struct Source {
    std::size_t first{}, count{};
    std::string id{};
    Path path{};
    bool string{};
    int begin{};
    std::optional<int> end{};
};
struct Instruction {
    std::string id;
    Path target;
    bool query{};
    std::optional<std::string> scale;
    storage_edit::Edit edit{storage_edit::Operation::set};
    std::optional<Source> source;
};
struct Error {
    std::string_view key{};
    std::size_t offset{};
    std::string_view detail{}, expected{};
    // Set instead of the fields above: why a value could not be read.
    std::optional<CommandFailure> failure{};
};
[[nodiscard]] std::expected<Instruction, Error> parse(
    std::string_view text, std::span<const std::string_view> words, bool modern);
// The caller resolves tokens 3..5 as a block position. This entry
// returns no storage id, preventing a block edit from naming a document.
[[nodiscard]] std::expected<Instruction, Error> parse_block(
    std::string_view text, std::span<const std::string_view> words, bool modern);
// The same with a selector as token 3.
[[nodiscard]] std::expected<Instruction, Error> parse_entity(
    std::string_view text, std::span<const std::string_view> words, bool modern);
} // namespace circuit::server::storage_syntax
