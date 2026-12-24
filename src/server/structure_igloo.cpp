// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_igloo.hpp"
#include <algorithm>

namespace circuit::server::jigsaw {
using namespace contracts;
namespace {
BlockPos pivot(IglooPart role) {
    if (role == IglooPart::roof) return {3, 0, 5};
    if (role == IglooPart::shaft) return {1, 0, 1};
    if (role == IglooPart::cellar) return {3, 0, 7};
    throw std::invalid_argument("missing igloo section");
}
} // namespace

BlockPos igloo_cell(const Piece& piece, BlockPos local) {
    const auto center = pivot(piece.element->igloo);
    int u = local.x - center.x, v = local.z - center.z;
    for (unsigned i = 0; i < static_cast<unsigned>(piece.rotation); ++i) {
        const auto saved = u;
        u = -v;
        v = saved;
    }
    return {piece.origin.x + center.x + u, piece.box.low.y + local.y, piece.origin.z + center.z + v};
}

int igloo_height(const Piece& piece, const Sites& sites) {
    // A single terrain sample in front of the roof fixes the complete
    // vertical stack. All three pivots lie on the same shaft axis.
    auto front = pivot(piece.element->igloo);
    front.z -= 5;
    const auto point = igloo_cell(piece, front);
    return piece.origin.y + sites.surface(point.x, point.z) - 91;
}

void settle_igloo(Piece& piece, int y) {
    piece.box.low.y = y;
    piece.box.high.y = y + piece.element->hull->size.y - 1;
}

std::optional<Assembly> igloo_marker(ChunkPos pos, const gameplay::StructureSet::Member& member,
    const Root& root, gameplay::LevelRandom& random, const Sites& sites) {
    const auto origin = chunk_origin(pos, 90);
    if (!std::ranges::all_of(sites.palette(), [&](const auto& name) { return member.allows(name); })) {
        const int x = origin.x + 8, z = origin.z + 8;
        if (!sites.possible(member, x, z)) return {};
        const int y = sites.surface(x, z) - 1;
        if (!member.allows(sites.biome(x >> 2, y >> 2, z >> 2))) return {};
    }
    const auto turn = static_cast<TemplateRotation>(random.next_int(4));
    Assembly result{{}, {}, origin.y};
    const auto append = [&](unsigned section, int dx, int down, int dz) {
        const auto& material = root.pool->entries.at(section);
        const auto size = material.hull->size;
        const BlockPos base{origin.x + dx, origin.y - down, origin.z + dz};
        Piece item{&material, turn, base, {base, base}, {}};
        const auto a = igloo_cell(item, {});
        const auto b = igloo_cell(item, {size.x - 1, size.y - 1, size.z - 1});
        item.box = {{std::min(a.x, b.x), a.y, std::min(a.z, b.z)},
                    {std::max(a.x, b.x), b.y, std::max(a.z, b.z)}};
        if (result.pieces.empty()) result.bounds = item.box;
        else {
            auto& lo = result.bounds.low;
            auto& hi = result.bounds.high;
            lo = {std::min(lo.x, item.box.low.x), std::min(lo.y, item.box.low.y), std::min(lo.z, item.box.low.z)};
            hi = {std::max(hi.x, item.box.high.x), std::max(hi.y, item.box.high.y), std::max(hi.z, item.box.high.z)};
        }
        result.pieces.push_back(std::move(item));
    };
    if (random.next_double() < 0.5) {
        const int count = 5 + random.next_int(8);
        append(2, 0, 3 * count, -2);
        for (int i = 1; i <= count - 2; ++i) append(1, 2, 3 * i, 4);
    }
    append(0, 0, 0, 0);
    if (!within_border(result.bounds.low) || !within_border(result.bounds.high)) return {};
    return result;
}
} // namespace circuit::server::jigsaw
