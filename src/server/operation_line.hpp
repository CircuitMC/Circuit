// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_reader.hpp"
#include <circuit/contracts/editor_cell.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/contracts/world_operation.hpp>
#include <circuit/protocol/nbt.hpp>
#include <array>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::data { class DataPacks; }

namespace circuit::server {

// One parsed command of the family that replay tag 303 carries, or a read
// that belongs to one of its roots. The operation lacks what depends on the
// source: actors, positions and the spread center.
struct OperationLine {
    enum class Read : std::uint8_t { none, list_tags };
    std::optional<contracts::WorldOperation> operation{};
    Read read{};
    // Selectors or names in the order of the command's actor arguments. The
    // first list may match several entities, every other exactly one.
    std::vector<std::string> targets{};
    bool several{};
    std::vector<std::array<std::string, 3>> positions{};
    std::array<std::string, 2> center{};          // spreadplayers
    std::array<std::string, 2> dimensions{};      // clone: from and to, empty for the source's
    std::string typed{};                          // an id as it was written
    // What only the running world can do, because it reads the terrain, draws
    // from the level or takes contents in the save format.
    struct Placement {
        enum class Kind : std::uint8_t { feature, jigsaw, structure, model } kind{};
        std::string id{};
        std::string target{};      // jigsaw
        std::int32_t depth{};      // jigsaw
        contracts::editor::Rotation rotation{};
        contracts::editor::Mirror mirror{};
        float integrity{1};
        std::int32_t seed{};
        bool strict{};
    };
    std::optional<Placement> placement{};
    std::optional<protocol::nbt::Tag> contents{}; // setblock
    std::optional<protocol::nbt::Tag> filter_data{}; // fill replace
    [[nodiscard]] bool live() const noexcept { return placement || contents; }
    // A refusal that needs no world state but follows the target lookup.
    std::optional<CommandFailure> refusal{};
};

[[nodiscard]] bool operation_command(std::string_view root) noexcept;
// Whether `/attribute` writes here. Its questions are read elsewhere.
[[nodiscard]] bool attribute_write(std::span<const std::string_view> args) noexcept;
// Whether the root's branches need less than the usual permission level.
[[nodiscard]] std::uint8_t operation_permission(std::string_view root) noexcept;

// `start` is the root's offset in `text`: diagnostics quote the whole line.
[[nodiscard]] std::expected<OperationLine, CommandFailure> parse_operation(
    std::string_view text, std::size_t start, const contracts::VersionBundle&, const data::DataPacks*,
    std::uint8_t permission = 4);
} // namespace circuit::server
