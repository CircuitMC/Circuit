// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/view/sound_cue.hpp"

namespace circuit::test::avatar {

CIRCUIT_TEST("frozen shearing plays each mount equipment sound once before the tick settles") {
    for (auto item : {items::iron_horse_armor, items::saddle, items::white_harness}) {
        Host h("java-1.21.8", portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        const bool flying = item == items::white_harness;
        const auto part = item == items::saddle ? GearSlot::saddle : GearSlot::body;
        SpawnGroundMob mount{.species = flying ? GroundSpecies::happy_ghast : GroundSpecies::horse,
                             .position = {.5, 0., 2.5}, .health = flying ? 20.f : 53.f, .no_ai = true, .no_gravity = true};
        auto& gear = mount.equipment.emplace(EquipmentProfile::initial(mount.species));
        if (!flying) std::get<MountData>(gear.data).tame = true;
        gear.at(part) = {item, 1};
        gear.drop[std::to_underlying(part)] = 2.f;
        h.tick({mount, SetPlayerSlot{player, hotbar_first, {items::shears, 1}}});
        const auto shown = h.selected({h.packet("add_entity")});
        require(shown.size() == 1, "one mount");
        const auto number = protocol::open_packet(shown.front())->fields.varint().value();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        const auto initial = h.engine->dump();
        const auto baseline = restore_engine(h.bundle, 7, initial, options);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.input(h.play("interact").varint(number).varint(0).varint(0).boolean(false).take());
        h.sessions.process(h.network, h.out, *baseline);
        const auto commands = h.queue.drain();
        const auto receipt = h.engine->apply_command_prefix(commands);
        const auto shear = flying ? TraceKind::ghast_shear :
                           item == items::saddle ? TraceKind::saddle_shear : TraceKind::armor_shear;
        require(std::ranges::count(receipt.events, shear, &TraceRecord::kind) == 1, "one matching removal event");
        require(receipt.cart_births.size() == 1 && receipt.cart_births.front().item().stack == ItemStack{item, 1},
                "one equipment drop");
        h.sessions.commit_prefix(commands, receipt);
        h.sessions.publish(*baseline, h.out);
        h.out.flush();
        const auto cue = flying ? view::sound_cue("", "entity.happy_ghast.unequip") :
                         item == items::saddle ? view::sound_cue("", "item.saddle.unequip") :
                                                view::sound_cue("", "item.horse_armor.unequip");
        const auto count = [&] {
            return std::ranges::count_if(h.selected({h.packet("sound")}), [&](const Bytes& frame) {
                return protocol::open_packet(frame)->fields.varint() == cue.holder(h.bundle.protocol);
            });
        };
        require(count() == 1, "one removal sound while frozen");
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(!count(), "no second sound when the tick completes");
    }
}

} // namespace circuit::test::avatar
