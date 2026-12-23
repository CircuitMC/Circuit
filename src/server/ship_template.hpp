// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_template.hpp"
#include <circuit/gameplay/block.hpp>
#include <array>
#include <memory>

namespace circuit::gameplay { struct BlockEntity; }

namespace circuit::server::jigsaw {
struct IglooPopulation;
struct Hull {
    enum class Action { none, chest, drowned };
    struct Cell {
        contracts::BlockPos offset;
        std::uint16_t state{};
        std::string loot;
        std::shared_ptr<const gameplay::BlockEntity> object{};
        Action action{};
    };
    struct Material {
        // The first four entries are dry rotations, followed by the
        // same rotations immersed in water.
        std::array<gameplay::BlockState, 8> states{};
        bool marker{}, chest{}, object{};
        bool sand{}, gravel{};
    };
    contracts::BlockPos size;
    std::vector<std::vector<Material>> palettes;
    std::vector<Cell> cells;
    std::shared_ptr<const IglooPopulation> residents{};
};

[[nodiscard]] std::shared_ptr<const Hull> load_hull(
    const contracts::VersionBundle&, const data::DataPacks&, std::string_view name);
[[nodiscard]] std::shared_ptr<const Hull> load_ruin(
    const contracts::VersionBundle&, const data::DataPacks&, std::string_view name, bool large);
[[nodiscard]] std::shared_ptr<const Hull> load_igloo(
    const contracts::VersionBundle&, const data::DataPacks&, std::string_view name, contracts::BlockPos size);
} // namespace circuit::server::jigsaw
