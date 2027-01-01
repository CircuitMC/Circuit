// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>
#include <functional>
#include <optional>

// The readers of the creature kinds know the attributes that their kind
// makes by itself. This layer carries the others: bases that were changed,
// modifiers of data packs and commands, and health above the ordinary limit.
namespace circuit::server::anvil::own_attributes {
using Body = std::function<std::optional<gameplay::Entity>(const protocol::nbt::Tag&)>;

// Tries the record as it is, then with the entries that `body` refuses set
// aside in the saved attributes of the creature.
[[nodiscard]] std::optional<gameplay::Entity> read(const protocol::nbt::Tag& record, gameplay::EntityKind,
                                                   const contracts::VersionBundle&, const Body& body);

// Merges the saved attributes into the list that the writer of the kind made.
// False when a base is known to neither.
[[nodiscard]] bool write(protocol::nbt::Tag& record, const gameplay::Entity&);
} // namespace circuit::server::anvil::own_attributes
