// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "masonry_pass.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace circuit::server::jigsaw {
// A flat pass reads the authored layers and the earlier passes for this
// column. It never samples a mutable neighbour or a player's saved blocks.
template<class Palette, unsigned Stage, class Paint>
auto flat_masonry(const contracts::VersionBundle& version, std::uint64_t seed,
                  std::span<const gameplay::BlockState> layers, Paint paint) {
    using namespace contracts;
    using gameplay::Terrain;
    using structure_json::bad;
    features::Program program{};
    program.shape = version.world;
    program.release = version.schema.content_release;
    program.seed = seed;
    program.factors = gameplay::decoration::weights(seed);
    program.residents = true;
    if (layers.size() > static_cast<std::size_t>(program.shape.height)) bad("invalid flat structure depth");
    program.materials.add(program.release,"minecraft:air");
    Terrain::Cells initial(static_cast<std::size_t>(program.shape.height)*256);
    for (std::size_t n=0; n<layers.size(); ++n)
        std::fill_n(initial.begin()+n*256,256,program.materials.add(layers[n]));
    const Palette palette(program);
    return [source=std::move(program),initial=std::move(initial),palette,paint](ChunkPos pos, std::span<TrialSlice> parts,
                                                                             gameplay::StructureBirth& edits) {
        if (parts.empty()) return;
        auto cells = initial;
        std::optional<features::Program> overlay;
        if (!edits.writes.empty()) {
            auto& plan = overlay.emplace(source);
            for (const auto& [p,state] : edits.writes) {
                if (chunk_of(p)!=pos || !plan.shape.contains_y(p.y)) bad("unexpected flat structure overlay");
                cells.at((p.y-plan.shape.min_y)*256+(p.z&15)*16+(p.x&15)) = plan.materials.add(state,true);
            }
        }
        const auto& plan = overlay ? *overlay : source;
        features::Window view(plan,pos,std::move(cells));
        std::ranges::sort(parts,{},&TrialSlice::ordinal);
        while (!parts.empty()) {
            const auto ordinal = parts.front().ordinal;
            const auto end = std::ranges::find_if(parts,[&](const auto& part) { return part.ordinal!=ordinal; });
            auto group = parts.first(static_cast<std::size_t>(end-parts.begin()));
            parts = parts.subspan(group.size());
            order_slices(group);
            auto random = gameplay::decoration::stream(plan.seed,plan.factors,pos.x,pos.z,Stage,ordinal);
            for (const auto& part : group) paint(view,part.piece,palette,random);
        }
        auto batch = view.finish();
        const auto base = chunk_origin(pos,plan.shape.min_y);
        for (const auto& write : batch[4]) {
            const BlockPos p{base.x+(write.cell&15),base.y+write.cell/256,base.z+((write.cell>>4)&15)};
            const auto block = plan.materials.states.at(write.state);
            edits.writes.insert_or_assign(p,block);
            edits.objects.erase(p);
            if (write.detail == features::Change::structural || write.detail < 2) continue;
            const auto& box = *batch.objects.at(write.detail-2);
            gameplay::StructureDevice device{};
            using Host = gameplay::StructureDevice::Host;
            if (box.spawner) device.mob = box.spawner->mob;
            else if (box.treasure) {
                device.host = Host::brushable;
                device.table = box.treasure->table;
                device.seed = box.treasure->seed;
            } else if (box.loot) {
                if (box.kind == gameplay::BlockType::dispenser) device.host = Host::dispenser;
                device.table = box.loot.key;
                device.seed = box.loot.seed;
            } else bad("unexpected flat structure device");
            if (!device.fits(block) || device.initial()!=box) bad("wrong block or state under structure device");
            edits.objects.emplace(p,std::move(device));
        }
        for (const auto& actor : batch.residents) {
            if (actor->kind == gameplay::EntityKind::elder_guardian) {
                auto site=block_of(actor->position);
                if (!actor->mob().persistent || chunk_of(site)!=pos) bad("misplaced monument resident");
                edits.elders.push_back(site);
                continue;
            }
            if (actor->kind != gameplay::EntityKind::minecart) bad("unexpected flat structure resident");
            const auto& load = actor->minecart().load;
            if (!load || !load->loot || chunk_of(block_of(actor->position)) != pos)
                bad("misplaced flat mine vehicle");
            edits.carts.push_back({block_of(actor->position),load->loot.seed});
        }
    };
}
} // namespace circuit::server::jigsaw
