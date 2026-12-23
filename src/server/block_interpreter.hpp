// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/runtime/block_program.hpp>

namespace circuit::server {
struct ServerData;
// Borrow the world's fixed registry and function tables. As with the
// component codec, the host owns them for the entire engine lifetime.
[[nodiscard]] runtime::BlockInterpreter command_interpreter(const ServerData&);
} // namespace circuit::server
