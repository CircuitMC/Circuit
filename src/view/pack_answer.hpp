// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "sessions.hpp"
#include "../server/command_reader.hpp"

namespace circuit::view {
// The command result is known before the selected files are read. Defer
// starting the reader until all the stores have been admitted.
struct Sessions::PackAnswer {
    std::vector<protocol::nbt::Tag> replies{};
    bool reads_world{}; // a text in the command needs its source
    std::optional<std::vector<std::string>> selection{};
    std::optional<server::CommandFailure> failure{};
    std::int32_t result{};
};
} // namespace circuit::view
