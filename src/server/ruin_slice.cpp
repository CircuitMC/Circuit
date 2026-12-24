// SPDX-License-Identifier: AGPL-3.0-only
#include "ruin_slice.hpp"
#include "structure_json.hpp"
#include "terrain_noise.hpp"
#include <circuit/gameplay/decoration_random.hpp>
#include <circuit/gameplay/ruin_resident.hpp>
#include <bit>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using structure_json::bad;
using gameplay::LevelRandom;
using Action = Hull::Action;
using Paint = ShipSlice::RuinCell;

int surface_height(const Piece& piece, const StructureFloor& floor, const WorldShape& shape,
                   const RuinSurface& surface) {
    const auto top = [&](int x, int z) {
        const auto y = floor({x, 0, z}, StructureProbe::ocean_floor);
        if (!y) bad("missing ocean floor for underwater ruin");
        return *y + 1;
    };
    const int base = top(piece.origin.x, piece.origin.z);
    const auto& [low,high] = piece.box;
    int lowest = base, deep{};
    for (int x = low.x; x <= high.x; ++x) for (int z = low.z; z <= high.z; ++z) {
        const auto raw = top(x, z);
        int y = std::min(base, raw);
        // Only the portions already placed in this decoration pass
        // affect the scan underneath the anchor. A void has no support.
        if (!surface.empty()) {
            int probe = base;
            while (probe > shape.min_y) {
                const auto it = surface.find({x, probe - 1, z});
                if (it == surface.end()) {
                    if (probe <= raw) break;
                    probe = std::max(raw, probe - 1);
                    continue;
                }
                if (it->second) break;
                --probe;
            }
            y = probe;
        }
        lowest = std::min(lowest, y);
        if (base - y >= 3) ++deep;
    }
    // Slope probes distinguish a count of four for a six-cell
    // width from a count of five after a quarter turn.
    return deep >= high.x - low.x - 1 ? lowest : base;
}

// Resolve the entire preceding layer before clipping output. This keeps
// slice heights independent of load order and of discarded clean columns.
void support(const Piece& piece, const WorldShape& shape, RuinSurface& surface,
             std::vector<std::size_t>* order) {
    const auto& hull = *piece.element->hull;
    const auto& materials = hull.palettes.front();
    for (std::size_t i = 0; i < hull.cells.size(); ++i) {
        const auto& cell = hull.cells[i];
        const auto p = ruin_cell(piece, cell.offset);
        if (cell.action != Action::none) {
            if (!shape.contains_y(p.y)) bad("clipped ocean ruin marker");
            surface.insert_or_assign(p, cell.action == Action::chest);
            continue;
        }
        LevelRandom draw(std::bit_cast<std::int64_t>(terrain_position_seed(p.x, p.y, p.z)));
        if (draw.next_float() > piece.element->ruin.integrity) continue;
        if (order) order->push_back(i);
        if (piece.element->ruin.cold && shape.contains_y(p.y))
            surface.insert_or_assign(p, !materials.at(cell.state).states.front().is_air());
    }
}
} // namespace

void resolve_ruin(std::uint64_t seed, ChunkPos target, const StructureFloor& floor, const WorldShape& shape,
                  ShipSlice& slice, RuinSurface& surface, gameplay::RandomSequence& random) {
    auto& piece = slice.piece;
    const auto layer = piece.element->ruin;
    const auto& hull = *piece.element->hull;
    const auto& materials = hull.palettes.front();
    move_ship(piece, surface_height(piece, floor, shape, surface));
    std::vector<std::size_t> order;
    order.reserve(hull.cells.size());
    slice.ruin_cells.resize(hull.cells.size());
    // Integrity is positional. Ignore DATA cells in the thinning pass.
    // The cap shuffles the retained template, including cells beyond
    // the target column. Clipping before the shuffle would repeat it.
    support(piece, shape, surface, &order);
    for (auto index : order) slice.ruin_cells[index] = Paint::keep;
    const auto a = piece.origin;
    LevelRandom world(std::bit_cast<std::int64_t>(seed));
    const auto key = std::bit_cast<std::uint64_t>(world.next_long()) ^ terrain_position_seed(a.x, a.y, a.z);
    LevelRandom shuffle(std::bit_cast<std::int64_t>(key));
    for (auto n = order.size(); n > 1; --n)
        std::swap(order[n - 1], order[shuffle.next_int(static_cast<int>(n))]);
    int left = 5;
    for (auto i : order) {
        const auto& state = materials.at(hull.cells[i].state);
        if (!(layer.cold ? state.gravel : state.sand)) continue;
        slice.ruin_cells[i] = Paint::brush;
        if (!--left) break;
    }
    for (const auto& cell : hull.cells) if (cell.action == Action::chest) {
        if (chunk_of(ruin_cell(piece, cell.offset)) != target) continue;
        const auto draw = gameplay::decoration::long_word(random);
        if (!draw) bad("unseeded ocean ruin chest");
        slice.loot.push_back(std::bit_cast<std::int64_t>(draw));
    }
}

bool valid_ruin_phase(const Assembly& start, const gameplay::StructureStart& record, const StructureFloor& floor,
                      const WorldShape& shape, std::size_t& remaining) {
    if (start.pieces.size() != record.pieces.size() || start.pieces.empty() ||
        start.pieces.size() > gameplay::ColumnStructures::max_ruin_pieces) return false;
    const unsigned layers = start.pieces.front().element->ruin.cold ? 3 : 1;
    if (start.pieces.size() % layers) return false;
    for (unsigned i = 0; i < start.pieces.size(); i += layers) {
        bool placed{};
        for (unsigned n = 0; n < layers; ++n)
            if (record.pieces[i+n].box.low.y != ship_marker_y) placed = true;
        if (!placed) continue;
        RuinSurface surface;
        for (unsigned n = 0; n < layers; ++n) {
            auto piece = start.pieces[i+n];
            const auto work = piece.element->hull->cells.size() + 256;
            if (work > remaining) return false;
            remaining -= work;
            const auto y = surface_height(piece, floor, shape, surface);
            if (y != record.pieces[i+n].box.low.y) return false;
            if (n + 1 == layers) continue;
            move_ship(piece, y);
            support(piece, shape, surface, nullptr);
        }
    }
    return true;
}

void ruin_actors(const VersionBundle& version, std::uint64_t seed, ChunkPos target, const ShipSlices& slices,
                 std::vector<gameplay::Entity>& out) {
    for (const auto& slice : slices) {
        const auto& piece = slice.piece;
        if (slice.reference_only || !piece.element->ruin) continue;
        for (const auto& cell : piece.element->hull->cells) {
            if (cell.action != Action::drowned) continue;
            const auto p = ruin_cell(piece, cell.offset);
            if (chunk_of(p) != target) continue;
            if (out.size() >= 1024) bad("excessive ocean ruin residents in one column");
            // Use a local deterministic child stream. Its equipment draws
            // do not move the structure decoration cursor or the live level.
            const auto salt = terrain_position_seed(p.x, p.y, p.z) ^ seed ^
                              (std::uint64_t{slice.ordinal} << 32) ^ slice.section;
            LevelRandom random(std::bit_cast<std::int64_t>(salt));
            out.push_back(gameplay::ruin_resident({p.x + .5, double(p.y), p.z + .5}, random, version));
        }
    }
}
} // namespace circuit::server::jigsaw
