// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/runtime/engine.hpp>
#include <circuit/runtime/structures.hpp>

namespace circuit::runtime {

std::optional<StructureLocation> structures_at(
    const Engine& engine, contracts::DimensionId dimension, contracts::BlockPos pos) {
    if (!contracts::within_border(pos)) return std::nullopt;
    const auto column = contracts::chunk_of(pos);
    const auto index = engine.structure_index({dimension, column});
    if (!index) return std::nullopt;
    StructureLocation result;
    std::size_t visits = 8192;
    std::size_t pieces = 262144;
    for (const auto& entry : index->references()) {
        bool found{}, missing{};
        for (auto origin : entry.origins) {
            if (!visits) {
                missing = true;
                break;
            }
            --visits;
            const auto source = origin == column ? index : engine.structure_index({dimension, origin});
            const auto* start = source ? source->start(entry.id) : nullptr;
            if (!start || !start->valid() || start->pieces.size() > pieces) {
                missing = true;
                continue;
            }
            pieces -= start->pieces.size();
            if (start->contains(pos)) {
                found = true;
                break;
            }
        }
        if (found) result.present.push_back(entry.id);
        else if (missing) result.unresolved.push_back(entry.id);
    }
    return result;
}

} // namespace circuit::runtime
