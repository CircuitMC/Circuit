// SPDX-License-Identifier: AGPL-3.0-only
#include "world_operation.hpp"
#include <algorithm>
#include <map>

namespace circuit::gameplay::operation {
using namespace contracts;

Planned fill_biome(RuleContext& ctx, const FillBiome& op, const PlacementBudget& budget) {
    for (const auto pos : {op.first, op.last}) {
        if (!within_border(pos) || !ctx.chunk_generation(chunk_of(pos))) return refused(OperationFault::unloaded);
        if (!in_world(ctx.world(), pos)) return refused(OperationFault::outside);
    }
    // Whole cells of four blocks: each corner moves down to its cell.
    const auto cell = [](std::int32_t v) { return v >> 2; };
    const BlockPos low{cell(std::min(op.first.x, op.last.x)), cell(std::min(op.first.y, op.last.y)), cell(std::min(op.first.z, op.last.z))};
    const BlockPos high{cell(std::max(op.first.x, op.last.x)), cell(std::max(op.first.y, op.last.y)), cell(std::max(op.first.z, op.last.z))};
    // The limit counts blocks between the two moved corners.
    const auto side = [](std::int32_t a, std::int32_t b) { return (std::int64_t(b) - a) * 4 + 1; };
    const auto volume = side(low.x, high.x) * side(low.y, high.y) * side(low.z, high.z);
    const auto limit = ctx.game_rule("commandModificationBlockLimit");
    // The box as the reply shows it, and the level whose viewers need it.
    const std::vector<double> box{low.x * 4., low.y * 4., low.z * 4., high.x * 4., high.y * 4., high.z * 4.,
                                  static_cast<double>(ctx.dimension())};
    if (volume > limit) return refused(OperationFault::too_big, {double(limit), double(volume)});
    if (std::cmp_greater(volume, budget.cells) || std::cmp_greater(volume, StoredPlacement::max_cells))
        return std::unexpected(PlacementStatus::capacity);
    const auto bottom = cell(ctx.world().min_y);
    std::int32_t count{};
    auto edits = std::make_shared<std::vector<std::pair<ChunkPos, ColumnBiomes>>>();
    for (auto cx = low.x >> 2; cx <= high.x >> 2; ++cx)
        for (auto cz = low.z >> 2; cz <= high.z >> 2; ++cz) {
            if (!ctx.chunk_generation({cx, cz})) return refused(OperationFault::unloaded);
            const auto before = ctx.column_biomes({cx, cz});
            if (!before) return std::unexpected(PlacementStatus::unavailable);
            std::vector<std::string> names(before->palette().begin(), before->palette().end());
            auto cells = BiomeField::Cells(before->cells().begin(), before->cells().end());
            if (cells.empty()) cells.assign(ColumnBiomes::cell_count(ctx.dimension()), 0);
            const auto old = names.size();
            if (old == 256) return std::unexpected(PlacementStatus::capacity);
            const auto next = static_cast<std::uint8_t>(old);
            names.push_back(op.biome);
            for (auto y = low.y; y <= high.y; ++y)
                for (auto z = std::max(low.z, cz * 4); z <= std::min(high.z, cz * 4 + 3); ++z)
                    for (auto x = std::max(low.x, cx * 4); x <= std::min(high.x, cx * 4 + 3); ++x) {
                        auto& value = cells[static_cast<std::size_t>((y - bottom) * 16 + (z - cz * 4) * 4 + (x - cx * 4))];
                        if (op.filtered && std::ranges::find(op.filter, names[value]) == op.filter.end()) continue;
                        value = next;
                        ++count;
                    }
            auto image = ColumnBiomes::collect(ctx.dimension(), names, cells);
            if (!image) return std::unexpected(PlacementStatus::unavailable);
            if (*image != *before) edits->emplace_back(ChunkPos{cx, cz}, std::move(*image));
        }
    Plan plan{true, count, {0, box}, static_cast<std::size_t>(volume)};
    plan.apply = [&ctx, edits] {
        for (auto& [column, image] : *edits) ctx.replace_biomes(column, std::move(image));
    };
    return plan;
}
} // namespace circuit::gameplay::operation
