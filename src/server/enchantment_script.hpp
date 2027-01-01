// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/enchantments.hpp>
#include <expected>
#include <functional>
#include <optional>
#include <string>

namespace circuit::server {

// An entity effect of a pack enchantment as commands that the affected
// entity runs at its place. The error names what has no such form. Without
// `requirements` the commands always run. `value` reads a level-based value.
using LevelReader = std::function<std::optional<gameplay::enchantments::LevelValue>(const auth::Json&)>;
[[nodiscard]] std::expected<gameplay::enchantments::Script, std::string>
enchantment_script(const auth::Json& effect, const auth::Json* requirements, const LevelReader& value);

} // namespace circuit::server
