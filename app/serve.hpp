// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "config.hpp"

namespace circuit::app {
class PropertiesFile;
// With a server.properties the file is rewritten at startup and by the
// commands that change one of its values.
void serve(const Config& config, bool read_console, PropertiesFile* properties = nullptr);
}
