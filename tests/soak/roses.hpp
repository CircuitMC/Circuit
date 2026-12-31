// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <string>

namespace circuit::test::soak {

// The wither rose does what both official servers answered to the probe
// creatures/wither_rose: whom it withers, for how long, and where a wither
// leaves one.
void wither_roses(const std::string& version);

} // namespace circuit::test::soak
