// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_mansion.hpp"
#include "masonry_pass.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <bit>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using gameplay::BlockType;
using gameplay::BlockState;
using gameplay::Terrain;
using features::Slot;
using structure_json::bad;
namespace registry=gameplay::registry;
namespace draw=gameplay::decoration;

std::string flip(std::string value,bool x) {
    if (x && value=="east") return "west";
    if (x && value=="west") return "east";
    if (!x && value=="north") return "south";
    if (!x && value=="south") return "north";
    return value;
}

BlockState reflect(BlockState state,bool x) {
    const auto raw=gameplay::physics::registry_state_of(state).value();
    const auto id=registry::block_of(raw).value();
    auto props=registry::properties(raw);
    for (auto& [key,value] : props) {
        key=flip(key,x);
        if (key=="facing") value=flip(value,x);
        if (key=="hinge" || key=="type") {
            if (value=="left") value="right";
            else if (value=="right") value="left";
        }
        if (key=="shape") {
            if (value=="inner_left") value="inner_right";
            else if (value=="inner_right") value="inner_left";
            else if (value=="outer_left") value="outer_right";
            else if (value=="outer_right") value="outer_left";
            else if (value.starts_with("ascending_")) value="ascending_"+flip(value.substr(10),x);
            else if (value!="north_south" && value!="east_west" && value.find('_')!=std::string::npos) {
                const auto at=value.find('_');
                value=flip(value.substr(0,at),x)+"_"+flip(value.substr(at+1),x);
            }
        }
    }
    const auto result=registry::state_of(id,props);
    if (!result) bad("invalid mirrored hall state");
    return gameplay::physics::modeled_state_of(*result).value_or(BlockState::registered(*result));
}

struct Palette {
    static constexpr std::string_view part = "woodland mansion";
    std::map<std::uint32_t,std::array<Slot,3>> states;
    Slot foundation,air;
    std::array<Slot,4> rewards;
    Palette(features::Program& program,const Catalog& catalog) {
        auto& out=program.materials;
        foundation=out.add(program.release,"minecraft:cobblestone");
        air=out.add(program.release,"minecraft:air");
        constexpr Direction fronts[]{Direction::north,Direction::east,Direction::south,Direction::west};
        for (int i=0;i<4;++i) rewards[i]=out.add(gameplay::blocks::chest(fronts[i]),true);
        for (const auto& [key,root] : catalog.scripts) if (root.mansion)
            for (const auto& entry : root.pool->entries) for (const auto& cell : entry.hall->source->cells)
                for (auto raw : cell.state.states) {
                    if (states.contains(raw)) continue;
                    auto state=BlockState::decode(raw);
                    if (!state || state->is_unloaded()) bad("invalid mansion palette");
                    states[raw]={out.add(*state,true),out.add(reflect(*state,true),true),out.add(reflect(*state,false),true)};
                }
    }
};

void resident(features::Window& view,BlockPos p,EntityKind species) {
    Entity actor{species};
    actor.position={p.x+.5,static_cast<double>(p.y),p.z+.5};
    actor.mob().persistent=true;
    auto& profile=actor.mob().edit_equipped().profile;
    if (species!=EntityKind::allay) {
        std::get<RaiderData>(profile.data).can_join=true;
        if (species==EntityKind::vindicator) {
            profile.gear[0]={gameplay::items::iron_axe,1};
            profile.drop[0]=.085f;
        }
    }
    view.resident(std::move(actor));
}

void paint(features::Window& view,const Piece& piece,const Palette& m,gameplay::RandomSequence& stream) {
    if (!piece.reflection || !piece.element->hall) bad("missing mansion geometry");
    auto& hall=*piece.element->hall;
    const auto r=static_cast<unsigned>(piece.rotation);
    const bool x=*piece.reflection==TemplateMirror::front_back,z=*piece.reflection==TemplateMirror::left_right;
    const auto axis=!x && !z ? 0 : (x!=bool(r&1)) ? 1 : 2;
    const auto project=[&](BlockPos local) {
        if (x) local.x=-local.x;
        if (z) local.z=-local.z;
        const int dx[]{local.x,-local.z,-local.x,local.z},dz[]{local.z,local.x,-local.z,-local.x};
        return BlockPos{piece.origin.x+dx[r],piece.origin.y+local.y,piece.origin.z+dz[r]};
    };
    const auto owns=[&](BlockPos p) { return chunk_of(p)==view.source && view.inside(p); };
    const auto seed=[&] { return std::bit_cast<std::int64_t>(draw::long_word(stream)); };
    for (const auto& cell : hall.source->cells) {
        auto p=project(cell.offset);
        if (!owns(p)) continue;
        auto slot=m.states.at(cell.state.states[r])[axis];
        const auto& material=view.plan.materials[slot];
        if (cell.object) {
            auto value=*cell.object;
            if (value.kind==BlockType::chest || value.kind==BlockType::barrel || value.kind==BlockType::dispenser) {
                const auto draw=seed();
                if (value.loot) value.loot.seed=draw;
            }
            if (!view.install(p,slot,std::move(value))) bad("invalid mansion furniture");
        } else view.stamp(p,slot);
        if (piece.footing && !cell.offset.y && !material.air) {
            while (--p.y>view.plan.shape.min_y && (view.at(p).air || view.at(p).fluid()))
                view.stamp(p,m.foundation);
        }
    }
    for (const auto& marker : hall.markers) {
        const auto p=project(marker.offset);
        if (!owns(p)) continue;
        const auto& name=marker.name;
        if (name.starts_with("Chest")) {
            gameplay::BlockEntity chest{};
            chest.kind=BlockType::chest;
            chest.slots.resize(gameplay::container_size(chest.kind));
            chest.loot={gameplay::DeferredLoot::Table::named,seed(),"minecraft:chests/woodland_mansion"};
            const unsigned direction=name=="ChestNorth" ? 0 : name=="ChestEast" ? 1 : name=="ChestSouth" ? 2 : 3;
            if (!chest.valid_loot() || !view.install(p,m.rewards[(r+direction)&3],std::move(chest)))
                bad("invalid mansion chest");
        } else {
            view.stamp(p,m.air);
            if (name=="Group of Allays") {
                // A stable stream per cell avoids perturbing chest seeds
                // or splitting a group across neighbouring columns.
                auto random=draw::stream(view.plan.seed,view.plan.factors,p.x,p.z,4,static_cast<unsigned>(p.y));
                const auto count=1u+draw::draw(random,3);
                for (unsigned n=0;n<count;++n) resident(view,p,EntityKind::allay);
            } else resident(view,p,name=="Mage" ? EntityKind::evoker : EntityKind::vindicator);
        }
    }
}
} // namespace

Terrain::Handle mansions(const VersionBundle& version,Terrain::Handle ground,const BiomeMap& biomes,
                         std::uint64_t seed,TrialPlan plan,const Catalog& catalog) {
    return masonry_pass<Palette,4>(version,std::move(ground),biomes,seed,std::move(plan),paint,true,catalog);
}
} // namespace circuit::server::jigsaw
