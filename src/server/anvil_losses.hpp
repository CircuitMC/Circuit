// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <optional>
#include <string>

// How the importer names the things it could not keep, for the player who
// looks for them afterwards.
namespace circuit::server::anvil {

// The words of a saved text component (JSON in 1.21.4, a tag later) without
// its styles and actions.
[[nodiscard]] std::string plain_text(const protocol::nbt::Tag& component);
// The custom name of an actor or item and the owner of a pet or projectile:
// "Rex", owner 01234567-89ab-cdef-0123-456789abcdef. Empty without either.
[[nodiscard]] std::string subject(const protocol::nbt::Tag& record);
// The position of an actor as "x y z", for a place in the world.
[[nodiscard]] std::string standing(const protocol::nbt::Tag& actor);

} // namespace circuit::server::anvil
