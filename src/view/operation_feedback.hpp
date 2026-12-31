// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/command_reader.hpp"
#include "../server/functions.hpp"
#include "command_error.hpp"
#include "operation_labels.hpp"
#include <circuit/gameplay/placement.hpp>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace circuit::view::command_feedback {

// The server's own English texts, for the replies that carry a name as text.
using Language = std::map<std::string, std::string>;
using ActorName = std::function<std::optional<protocol::nbt::Tag>(const contracts::BoundActor&)>;

// Mixed argument types travel as a list of wrapped values, equal ones as a
// plain list or, on 769, an integer array.
[[nodiscard]] protocol::nbt::Tag typed_arguments(std::string key, std::vector<protocol::nbt::Tag> arguments, bool modern);
[[nodiscard]] CommandError command_failure(const server::CommandFailure&, bool modern);

// The display names the reply can mention: the only target, or the rider,
// the vehicle and the rider's present vehicle.
[[nodiscard]] OperationLabels operation_labels(const contracts::WorldOperation&, std::string typed, const ActorName&,
                                               const runtime::Engine&);
[[nodiscard]] std::optional<protocol::nbt::Tag> operation_reply(const contracts::WorldOperation&, const gameplay::PlacementResult&,
                                                                const OperationLabels&, bool modern,
                                                                const Language* language = nullptr);
[[nodiscard]] protocol::nbt::Tag statement(const server::Statement&, const ActorName&, bool modern);
[[nodiscard]] std::optional<protocol::nbt::Tag> tag_list_reply(const server::TagAnswer&, const ActorName&, bool modern);
[[nodiscard]] std::vector<protocol::nbt::Tag> version_reply();
// What a caller reads before the functions run.
[[nodiscard]] protocol::nbt::Tag function_schedule(const std::vector<std::string>& names);
[[nodiscard]] protocol::nbt::Tag function_error(const server::CommandReport::FunctionFailure&);
} // namespace circuit::view::command_feedback
