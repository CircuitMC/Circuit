// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/flower_pot.hpp>

namespace circuit::test::avatar {
namespace {
constexpr BlockPos planter{0, 0, 2};

CIRCUIT_TEST("frozen flower pots validate the species, dropped plant and one-time appearance") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick(); // the joining player's chunks load
        const auto empty = flower_pot::state(h.bundle.schema.content_release, 0).value();
        const auto poppy = flower_pot::state(h.bundle.schema.content_release, items::poppy).value();
        std::vector<CommandBody> fill{place(planter, empty)};
        for (std::uint8_t slot = 9; slot <= offhand_slot; ++slot)
            fill.emplace_back(SetPlayerSlot{player, slot, {items::stone, 64}});
        fill.emplace_back(SetPlayerSlot{player, offhand_slot, {items::poppy, 1}});
        h.tick(std::move(fill));
        h.tick();
        h.selected({});
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        for (int step = 0; step < 2; ++step) {
            const auto state = h.engine->dump();
            auto closed = engine_under_test()(h.bundle, 7, options, &state);
            h.input(h.play("use_item_on").varint(step == 0 ? 1 : 0).position({planter.x, planter.y, planter.z})
                    .varint(1).f32(.5f).f32(1.f).f32(.5f).boolean(false).boolean(false).varint(step + 1).take());
            h.sessions.process(h.network, h.out, *closed);
            const auto commands = h.queue.drain();
            require(commands.size() == 1 && contracts::get<PlayerUse>(commands.front().body).flower_pot_only,
                    "one frozen flower pot intent");
            const auto receipt = h.engine->apply_command_prefix(commands);
            require(receipt.block_use_drops.size() == static_cast<std::size_t>(step), "exact overflow count");
            for (int mutation = 0; mutation < 2; ++mutation) {
                auto bad = receipt;
                if (mutation == 0) {
                    for (auto& event : bad.events) if (event.kind == TraceKind::block_changed) event.a = event.b;
                } else if (step) bad.block_use_drops.front().item().pickup_delay = 10;
                else for (auto& event : bad.events) if (event.kind == TraceKind::player_slot_changed)
                    event.c = std::uint64_t(hotbar_first) << 48;
                bool refused = false;
                try { h.sessions.commit_prefix(commands, bad); }
                catch (const std::logic_error&) { refused = true; }
                require(refused, "malformed flower pot response rejected before committing");
            }
            h.sessions.commit_prefix(commands, receipt);
            const std::vector ids{h.packet("add_entity"), h.packet("sound"), h.packet("level_event")};
            for (int pass : {0, 1}) {
                h.sessions.publish(*closed, h.out);
                h.out.flush();
                const auto visible = h.selected(ids);
                if (step && !pass) {
                    require(visible.size() == 1 && protocol::open_packet(visible.front())->id == h.packet("add_entity"),
                            "one visible plant and no extra sound");
                } else require(visible.empty(), "silent interaction with no repeated drops");
            }
            h.engine->advance({});
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            require(h.engine->block(level, planter) == (step ? empty : poppy) && h.selected(ids).empty(),
                    "thaw retains the state and never republishes the action");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
