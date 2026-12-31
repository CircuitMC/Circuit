// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "village_site.hpp"
#include <circuit/gameplay/context.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::village {

// Derive occupied POIs from the same reservations as job searches.
// A bell counts once even when several residents meet there.
[[nodiscard]] inline std::vector<BlockPos> occupied(RuleContext& ctx, BlockPos at, int range) {
    const auto radius = range + 96;
    std::vector<BlockPos> sites;
    for (auto id : ctx.entities_in_cells({at.x-radius,at.y-radius,at.z-radius},
                                         {at.x+radius,at.y+radius,at.z+radius})) {
        const auto* e = ctx.peek_entity(id);
        if (!e || e->kind != EntityKind::villager || e->mob().health <= 0.f) continue;
        const auto& v = e->resident();
        for (const auto* site : {&v.home, &v.work, &v.potential_job, &v.meeting}) {
            if (site == &v.work && v.released_work) continue;
            if (!*site || (*site)->dimension != ctx.dimension()) continue;
            const auto p = (*site)->position;
            if (std::abs(std::int64_t(p.x)-at.x) > range || std::abs(std::int64_t(p.z)-at.z) > range ||
                std::abs(std::int64_t(p.y)-at.y) > range || !ctx.chunk_generation(contracts::chunk_of(p))) continue;
            const auto kind = site == &v.home ? SiteKind::home : site == &v.meeting ? SiteKind::meeting : SiteKind::job;
            if (site_kind(ctx.block(p)) != kind) continue;
            if (std::ranges::find(sites, p) == sites.end()) sites.push_back(p);
        }
    }
    return sites;
}

[[nodiscard]] inline bool inside(BlockPos at, BlockPos poi, int sections = 1) {
    const auto row = [](int y) { return contracts::chunk_of({y,0,0}).x; };
    const auto a = contracts::chunk_of(at), b = contracts::chunk_of(poi);
    return std::abs(a.x - b.x) <= sections && std::abs(a.z - b.z) <= sections &&
        std::abs(row(poi.y) - row(at.y)) <= sections;
}

[[nodiscard]] inline bool nearby(RuleContext& ctx, BlockPos at, int sections = 1) {
    return std::ranges::any_of(occupied(ctx, at, sections * 16 + 15),
                               [=](auto p) { return inside(at, p, sections); });
}
} // namespace circuit::gameplay::detail::village
