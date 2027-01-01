// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "trial_blocks.hpp"
#include "feature_program.hpp"
#include "structure_json.hpp"
#include "structure_order.hpp"
#include <circuit/gameplay/decoration_random.hpp>

namespace circuit::server::jigsaw {
template<class Materials, unsigned Stage>
struct MasonryPass {
    Materials materials;
    TrialPlan lookup;

    template<class Paint>
    bool apply(features::Window& view, const Paint& paint) const {
        auto slices = lookup(view.source);
        std::ranges::sort(slices,{},&TrialSlice::ordinal);
        auto rest = std::span(slices);
        while (!rest.empty()) {
            const auto key = rest.front().ordinal;
            const auto end = std::ranges::find_if(rest,[&](auto& s) { return s.ordinal != key; });
            auto group = rest.first(static_cast<std::size_t>(end-rest.begin()));
            rest = rest.subspan(group.size());
            order_slices(group);
            auto random = gameplay::decoration::stream(view.plan.seed,view.plan.factors,view.source.x,view.source.z,Stage,key);
            for (const auto& part : group) paint(view,part.piece,materials,random);
            if constexpr (requires { paint.finish(view,group.front().piece,materials); })
                for (const auto& part : group) paint.finish(view,part.piece,materials);
        }
        return !slices.empty();
    }
};

template<class Materials, unsigned Stage, class Paint, class... Args>
gameplay::Terrain::Handle masonry_pass(const contracts::VersionBundle& version, gameplay::Terrain::Handle ground,
                                        const BiomeMap& biomes, std::uint64_t seed, TrialPlan plan, Paint paint,
                                        bool residents = false, const Args&... args) {
    auto program=features::prepare_features(version,ground,biomes,seed);
    program.residents = residents;
    const auto count=biomes.field ? biomes.field->palette().size() : 1;
    features::Mask eligible;
    if (!count || count>eligible.size()) structure_json::bad("invalid masonry biome mask");
    for (std::size_t i=0; i<count; ++i) eligible.set(i);
    const auto forts=std::make_shared<MasonryPass<Materials,Stage>>(Materials(program,args...),std::move(plan));
    program.placements.push_back({Stage,0,eligible,[forts,paint](features::Window& view, contracts::BlockPos, features::Stream&) {
        return forts->apply(view,paint);
    },"structure "+std::string(Materials::part)});
    return features::apply_features(version,std::move(ground),std::move(program));
}

} // namespace circuit::server::jigsaw
