// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/waypoint.hpp>
#include <circuit/protocol/nbt.hpp>
#include <expected>

namespace circuit::server::anvil::locator {
using protocol::nbt::Tag;
struct Decoded {
    contracts::LocatorSettings settings{};
    std::optional<Tag> normalized{};
    const Tag& body(const Tag& source) const { return normalized ? *normalized : source; }
};

// Move only icon data and the two range bases out of the living schema.
// Existing species codecs still validate persistent effect modifiers.
std::expected<Decoded, std::string> read(const Tag&, int protocol, bool player);
void write(Tag&, const contracts::LocatorSettings&);
} // namespace circuit::server::anvil::locator
