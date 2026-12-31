// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <string>

namespace circuit::test::soak {

// Every creature of a release is hurt by every type of damage: by nobody, by
// another creature and by the hand of a player, with damage and under a
// Resistance that takes it whole. The viewers must be shown all of it.
void every_wound(const std::string& version);

// Every creature of a release touches every block that burns, pricks or
// freezes, and is hurt by those that hurt it on the official server.
void every_contact(const std::string& version);

// The same blocks under a player, also one who sneaks or wears boots that
// protect, and under items.
void player_contacts(const std::string& version);

// What the blast of a creature or of its shot destroys, and what it leaves
// alone where creatures may not break blocks.
void blasted_things(const std::string& version);

} // namespace circuit::test::soak
