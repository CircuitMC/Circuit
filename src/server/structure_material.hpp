// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_template.hpp"
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::jigsaw {
struct Material {
    enum class Type { block, connector, save_marker, skip };
    Type type{};
    std::array<std::uint32_t,4> states{};
    std::string_view object{};
    unsigned front{}, top{4};
};

// The palette must be complete. A final-state string on a socket may
// omit properties and use the selected block's registered defaults.
// Surface pool states allow the horizontal properties of village
// doors, crops and furniture. Other material profiles stay independent.
Material settlement_material(const contracts::VersionBundle&, const protocol::nbt::Tag&, bool complete = true);
Material settlement_final(const contracts::VersionBundle&, std::string_view);
Material trial_material(const contracts::VersionBundle&, const protocol::nbt::Tag&);
Material final_material(const contracts::VersionBundle&, std::string_view);
void furnace_contents(const contracts::VersionBundle&, const protocol::nbt::Tag&, gameplay::BlockEntity&);
std::shared_ptr<const gameplay::BlockEntity> template_furniture(
    const contracts::VersionBundle&, const Material&, const protocol::nbt::Tag*, bool socket);
std::shared_ptr<const gameplay::BlockEntity> trial_object(
    const contracts::VersionBundle&, const Material&, const protocol::nbt::Tag&);
} // namespace circuit::server::jigsaw
