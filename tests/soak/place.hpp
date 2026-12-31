// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <string>
#include <vector>

namespace circuit::test::soak {
struct Place { std::vector<void*> frames; };
void forget_place();
[[nodiscard]] Place last_place();
// Names and lines of the innermost functions of Circuit. Needs a build with
// line numbers (every mode but release); empty without. Slow in a large
// program, so the answers are kept.
[[nodiscard]] std::string describe(const Place& place);
} // namespace circuit::test::soak
