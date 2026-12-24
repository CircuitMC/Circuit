// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_ship.hpp"

namespace circuit::server::jigsaw {
enum class PortalPlacement { surface, ocean, mountain, underground, buried, nether };
struct PortalSetup {
    PortalPlacement placement{};
    float pocket{}, moss{}, weight{};
    bool freeze{}, vines{}, overgrown{}, blackstone{};
};
struct PortalSettings {
    contracts::WorldShape shape;
    std::vector<PortalSetup> choices;
    float weight{};
};

struct PortalPattern {
    struct Cell {
        contracts::BlockPos offset;
        unsigned slot;
        bool final_state{};
    };
    struct Paint {
        // Four clockwise orientations followed by the same rotations
        // after a reflection in the plane x = 0.
        std::array<gameplay::BlockState, 8> states{};
        bool chest{};
    };
    contracts::BlockPos size;
    std::vector<Paint> materials;
    std::vector<Cell> cells;
};
using PortalLibrary = std::map<std::string, std::shared_ptr<const PortalPattern>>;
Root portal_settings(const contracts::VersionBundle&, const data::DataPacks&, const StructureRegistry::Definition&,
                     unsigned ordinal, contracts::WorldShape, std::size_t& remaining, PortalLibrary&);
std::optional<Assembly> portal_marker(contracts::ChunkPos, const gameplay::StructureSet::Member&, const Root&,
                                      gameplay::LevelRandom&, const Sites&, const StructureFloor&);
contracts::BlockPos portal_cell(const Piece&, contracts::BlockPos local);
std::string_view portal_mode(PortalPlacement);
} // namespace circuit::server::jigsaw
