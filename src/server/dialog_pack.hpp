// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "dialog.hpp"
#include <circuit/data/packs.hpp>
#include <optional>

namespace circuit::server::dialog {
// Lifetime owner of the registry's views, shared by copies of ServerData.
// Publish only after the final tag groups have been numbered.
struct Pack {
    std::vector<std::string> names;
    std::vector<bool> core;
    protocol::Bytes packet;
    protocol::Bytes shared; // the same for a client that knows the game's own pack
    std::optional<NumberedTags> group;
    std::string fingerprint;
    bool extended{};

    [[nodiscard]] std::expected<void, std::string> compile(const data::DataPacks&, const Registry&);
    [[nodiscard]] bool matches(std::string_view source, const Registry&) const;
};
} // namespace circuit::server::dialog
