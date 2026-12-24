// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/trial_pack.hpp"
#include <circuit/gameplay/physics.hpp>

namespace circuit::test {
namespace {
using server::TemplatePurpose;
using server::TemplateRotation;
using server::TemplateMirror;
using trial_sample::Pattern;
using trial_sample::Tag;
using trial_sample::TagType;

CIRCUIT_TEST("trial jigsaw states retain their turns and block entities without exposing a literal placement") {
    for (const auto* id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        pack.save();
        trial_sample::room().save(pack,bundle,"sample",{6,1,1});
        const auto resources = jigsaw::load(bundle,pack);
        const auto read = [&](TemplatePurpose purpose) {
            return server::load_template(bundle,resources,"lab:sample",purpose);
        };
        require(!read(TemplatePurpose::literal) && !read(TemplatePurpose::rigid_pool),
                "flat and literal commands retain their old admission rules");
        const auto plan = read(TemplatePurpose::trial_pool).value();
        require(plan.has_objects() && !plan.place(bundle,DimensionId::overworld,{},TemplateRotation::none,
                    TemplateMirror::none), "objects never degrade into ordinary setblock writes");
        const auto ports = plan.connectors();
        require(ports.size() == 2 && ports.front().selection == 2 && ports.front().placement == 3 &&
                !ports.front().accepts(TemplateRotation::none,ports.back(),TemplateRotation::none) &&
                ports.front().accepts(TemplateRotation::none,ports.back(),TemplateRotation::clockwise_90) &&
                ports.back().accepts(TemplateRotation::none,ports.front(),TemplateRotation::none),
                "the incoming joint cannot override the parent alignment");
        constexpr std::array headings{"west","north","east","south"};
        for (unsigned n = 0; n < 4; ++n) {
            int cells{}, objects{};
            plan.visit_column({},{8,32,8},static_cast<TemplateRotation>(n),[&](BlockPos p,std::uint32_t raw,
                                                                                 const BlockEntity* box) {
                ++cells;
                const auto wire = physics::registry_state_of(BlockState::decode(raw).value()).value();
                const auto notation = registry::notation(wire);
                if (p == BlockPos{8,32,8}) require(notation.contains("lit=true"), "property in the final state");
                if (!box) return;
                ++objects;
                if (box->pot_sherds) {
                    require(notation.contains(std::string("facing=")+headings[n]) && box->loot && !box->loot.seed &&
                            box->slots.size() == 1, "rotated pot, table seed unassigned");
                } else if (box->kind == BlockType::dispenser)
                    require(box->loot && box->slots.size() == 9, "sealed dispenser");
                else require(box->trial && box->valid_trial(), "validated trial spawner and vault");
            });
            require(cells == 6 && objects == 4,"one object per host");
        }
    }
}

CIRCUIT_TEST("trial templates reject missing hosts, conflicting inventories and bad socket final states") {
    for (const auto* id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        pack.save();
        const auto rejects = [&](Pattern part) {
            part.save(pack,bundle,"bad",{1,1,1});
            require(!server::load_template(bundle,jigsaw::load(bundle,pack),"lab:bad",TemplatePurpose::trial_pool),
                    "invalid template rejected at load");
        };
        for (auto final : {"minecraft:chest","minecraft:air[bogus=true]","minecraft:waxed_copper_bulb[lit=true,lit=false]"}) {
            Pattern part;
            part.port({},"down_north","minecraft:empty",final);
            rejects(std::move(part));
        }
        for (auto mode : {0,1,2}) {
            Pattern part;
            auto record = trial_sample::table("dispenser","minecraft:dispensers/trial_chambers/corridor");
            if (mode == 0) record = {};
            if (mode == 1) record.set("Items",Tag::list(TagType::compound));
            if (mode == 2) record.set("id",Tag::string("minecraft:chest"));
            part.add({},"dispenser",{{"facing","up"},{"triggered","false"}},std::move(record));
            rejects(std::move(part));
        }
    }
}
} // namespace
} // namespace circuit::test
