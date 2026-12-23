// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_projectiles.hpp"

namespace circuit::server::exhibit_data {
using contracts::Exhibit;
using contracts::ExhibitType;
using protocol::nbt::Tag;
using StackReader = std::function<std::optional<contracts::ItemStack>(const Tag&)>;

[[nodiscard]] bool field(Exhibit&, ExhibitType, const contracts::VersionBundle&, std::string_view,
                         const Tag&, const StackReader&);
[[nodiscard]] bool save(Tag&, const Exhibit&, ExhibitType, int protocol,
                        const anvil::projectiles::Projection&);
[[nodiscard]] std::optional<Tag> text(const Exhibit&);
} // namespace circuit::server::exhibit_data
