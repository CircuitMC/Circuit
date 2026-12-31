// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "rig.hpp"
#include <chrono>

namespace circuit::test::soak {
// The shortest script found within the time that still ends with a failure of
// the same signature. `failure` becomes that of the result.
Script shrink(Script script, Failure& failure, std::chrono::seconds limit);
} // namespace circuit::test::soak
