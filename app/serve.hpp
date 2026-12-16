// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "config.hpp"
#include "../src/server/server_data.hpp"

namespace circuit::app {
void serve(const Config& config, std::shared_ptr<const server::ServerData> data, bool read_console);
}
