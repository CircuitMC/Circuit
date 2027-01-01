// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_city.hpp"
#include "masonry_pass.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <bit>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using features::Slot;
using gameplay::Terrain;
using gameplay::BlockState;
using gameplay::BlockType;
using gameplay::BlockEntity;
using gameplay::Entity;
using gameplay::EntityKind;
using structure_json::bad;

struct Palette {
    static constexpr std::string_view part = "end city";
    std::map<std::uint32_t,Slot> states;
    explicit Palette(features::Program& program,const Catalog& catalog) {
        for (const auto& [name,root] : catalog.scripts) if (root.city)
            for (const auto& part : root.pool->entries)
                for (auto& cell : part.hall->source->cells) for (auto value : cell.state.states) {
                    if (states.contains(value)) continue;
                    const auto state=BlockState::decode(value);
                    if (!state || state->is_unloaded()) bad("invalid end city block");
                    states.emplace(value,program.materials.add(*state,true));
                }
    }
};

BlockPos project(BlockPos origin,BlockPos local,unsigned turn) {
    const auto [x,y,z]=local;
    const int dx[]{x,-z,-x,z},dz[]{z,x,-z,-x};
    return {origin.x+dx[turn],origin.y+y,origin.z+dz[turn]};
}

void paint(features::Window& window,const Piece& piece,const Palette& palette,gameplay::RandomSequence& cursor) {
    if (!piece.element->hall) bad("missing end city piece");
    const auto& room=*piece.element->hall;
    const auto orientation=static_cast<unsigned>(piece.rotation);
    const auto own=[&](BlockPos p) { return chunk_of(p)==window.source && window.inside(p); };
    const auto seed=[&] { return std::bit_cast<std::int64_t>(gameplay::decoration::long_word(cursor)); };
    // Container placement and the subsequent metadata pass are distinct
    // draws, even when the marker replaces the temporary table immediately.
    for (const auto& cell : room.source->cells) {
        auto p=project(piece.origin,cell.offset,orientation);
        if (!own(p)) continue;
        const auto slot=palette.states.at(cell.state.states[orientation]);
        const auto& material=window.plan.materials[slot];
        if (material.air && !piece.overwrite) continue;
        if (cell.object) {
            auto object=*cell.object;
            if (object.kind==BlockType::chest || object.kind==BlockType::barrel || object.kind==BlockType::dispenser) {
                const auto roll=seed();
                if (object.loot) object.loot.seed=roll;
            }
            if (!window.install(p,slot,std::move(object))) bad("invalid end city furniture");
        } else window.stamp(p,slot);
    }
    for (const auto& marker : room.markers) {
        auto p=project(piece.origin,marker.offset,orientation);
        if (!own(p)) continue;
        if (marker.name=="Chest") {
            --p.y;
            if (!own(p) || !window.at(p).block.is(BlockType::chest)) continue;
            BlockEntity object{};
            object.kind=BlockType::chest;
            object.slots.resize(gameplay::container_size(object.kind));
            object.loot={gameplay::DeferredLoot::Table::named,seed(),"minecraft:chests/end_city_treasure"};
            if (!object.valid_loot() || !window.install(p,window.get(p),std::move(object)))
                bad("invalid end city treasure");
        } else if (marker.name=="Sentry") {
            Entity guard{EntityKind::shulker};
            guard.position={p.x+.5,static_cast<double>(p.y),p.z+.5};
            window.resident(std::move(guard));
        } else if (marker.name=="Elytra") {
            constexpr Direction facing[]{Direction::south,Direction::west,Direction::north,Direction::east};
            Entity display{EntityKind::item_frame};
            auto& wall=display.wall().object;
            wall.cell=p;
            wall.face=facing[orientation];
            wall.item={gameplay::items::elytra,1};
            display.position=wall.center(false);
            window.resident(std::move(display));
        }
    }
}
} // namespace

Terrain::Handle cities(const VersionBundle& version,Terrain::Handle ground,const BiomeMap& biomes,
                       std::uint64_t seed,TrialPlan plan,const Catalog& catalog) {
    return masonry_pass<Palette,4>(version,std::move(ground),biomes,seed,std::move(plan),paint,true,catalog);
}
} // namespace circuit::server::jigsaw
