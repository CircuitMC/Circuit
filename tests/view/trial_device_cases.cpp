// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../sim/saved_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/view/trial_data.hpp"
#include <circuit/contracts/trial_event.hpp>
#include <ranges>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("trial device updates omit future rewards, disabled clocks and participant history") {
    using protocol::nbt::Tag;
    for (int version : {769, 772}) {
        server::Wire wire(version);
        trial::Vault v;
        v.key = {items::trial_key, 1};
        v.rewarded = {{1, 2}};
        v.connected = {{3, 4}};
        v.pending = {{items::arrow, 5}, {items::egg, 1}};
        v.display = v.pending.back();
        v.total = 2;
        v.resumes = 12345;
        BlockEntity be;
        be.kind = BlockType::other;
        be.trial = trial::Record(v);
        const auto tag = view::trial_data(be.trial, registry_block("vault"), wire);
        const auto* shared = tag.find("shared_data");
        require(shared && shared->find("connected_players") && shared->find("display_item") &&
                !tag.find("server_data") && !tag.find("config"), "viewer only receives the live display");
        const auto saved = view::saved_trial_data(be, {0, 4, 3}, wire);
        require(saved && saved->find("server_data") && saved->find("config") &&
                saved->find("server_data")->find("items_to_eject") && bool(saved->find("components")) == (version == 772),
                "command data retains pending loot");
        trial::Spawner s;
        s.selected.emplace().id = "minecraft:zombie";
        s.next = 77;
        s.players = {{7, 15}};
        s.spawned = 4;
        be.trial = trial::Record(s);
        for (bool active : {false, true}) {
            const auto state = trial_cell::update(registry_block("trial_spawner"),
                active ? trial_cell::Phase::active : trial_cell::Phase::waiting, true);
            const auto visible = view::trial_data(be.trial, state, wire);
            require(visible.find("spawn_data") && bool(visible.find("next_mob_spawns_at")) == active &&
                    !visible.find("registered_players") && !visible.find("total_mobs_spawned") &&
                    !visible.find("normal_config"), "only an active cage reports its next spawn");
            if (active) require(*visible.find("next_mob_spawns_at") == Tag::long_(77), "absolute spawn deadline");
        }
    }
}

CIRCUIT_TEST("an ominous vault resumes its reserved reward without exposing the queue or spending another key") {
    constexpr BlockPos pos{7, 64, 7};
    for (auto game : saved::games) {
        saved::Host h(game, level);
        const auto* jar = official_jar(h.bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(h.bundle, {jar, {}}).value();
        h.options.data = data.game;
        h.open(h.strict->dump());
        const server::Wire wire(h.bundle.protocol, data.components);
        trial::Vault vault;
        vault.key = {items::by_name("minecraft:ominous_trial_key").value(), 1};
        vault.loot = "minecraft:chests/trial_chambers/reward_ominous";
        const auto block = trial_cell::update(h.part("vault"), trial_cell::Phase::inactive, true);
        SetBlock set{pos, block.raw(), {}, true};
        set.trial = trial::Record(vault);
        h.step({SetGameRule{"doMobSpawning", 0}, PlayerPresence{saved::user, {4.5, 64, 7.5}},
                PlayerMode{saved::user, 0}, set});
        PlayerUse use{saved::user, hotbar_first, pos, Direction::up, Direction::east, Direction::east, false, true, 3, 3};
        use.vault_key_only = true;
        const auto reserved = h.saved_step({SetPlayerSlot{saved::user, hotbar_first, {vault.key.item, 2}}, use});
        const auto& record = reserved.overworld().block_entities.at(0).second.trial;
        const auto& queue = *record.vault();
        require(!queue.pending.empty() && queue.rewarded == std::vector{saved::user} && queue.display == queue.pending.back(),
                "one saved reservation");
        const auto state = h.strict->block(level, pos).value();
        const auto visible = view::trial_data(record, state, wire);
        require(trial_cell::read(state).ominous && visible.find("shared_data") &&
                visible.find("shared_data")->find("display_item") && !visible.find("server_data") && !visible.find("config"),
                "only public display data on restart");
        // Compare the actual stacks, including any generated components, with
        // the reservation. The chest shuffle is not a vault payout order.
        const auto resume = [&] {
            const auto cell = h.strict->block_entity(level, pos).value().value();
            const auto due = cell.trial.vault()->resumes;
            require(due > h.strict->time() && due - h.strict->time() <= 20, "bounded vault delay");
            while (h.strict->time() + 1 < due) h.step();
            h.step();
        };
        resume();
        for (const auto& expected : std::views::reverse(queue.pending)) {
            resume();
            const auto events = of_kind(h.strict->events(), TraceKind::entity_spawned);
            require(events.size() == 1, "one ejection");
            const auto drop = h.strict->appearance(level, {events.front().a});
            require(drop && drop->kind == EntityKind::item && drop->item().stack == expected, "the reserved stack");
        }
        require(h.strict->block_entity(level, pos).value()->trial.vault()->pending.empty() &&
                h.strict->player(saved::user)->slots[hotbar_first] == vault.key, "queue exhausted with one debit");
    }
}

CIRCUIT_TEST("ominous item appearance and release warning use separate holders and categories") {
    for (int version : {769, 772}) {
        server::Wire wire(version);
        for (bool ready : {false, true}) {
            TraceRecord event{};
            event.kind = ready ? TraceKind::ominous_item_ready : TraceKind::ominous_item_appears;
            event.key.phase = ready ? Phase::entities : Phase::block_entities;
            event.key.root = 77;
            event.pos = {0, -56, 2};
            event.a = 77;
            event.b = ready ? 0 : std::bit_cast<std::uint32_t>(.875f);
            const auto expected = protocol::Writer{}.varint(version == 769 ? 0x6f : 0x6e)
                .varint((version == 769 ? 704 : 725) + (ready ? 0 : 2)).varint(ready ? 6 : 4)
                .i32(4).i32(-444).i32(20).f32(1.f).f32(ready ? 1.f : .875f).i64(-3).take();
            require(trial_event::item(event) && wire.trial_sound(event, -3) == expected, "cell center and exact pitch");
            event.c = 1;
            require(!trial_event::item(event), "spare bits");
            event.c = 0;
            event.b = std::bit_cast<std::uint32_t>(std::numeric_limits<float>::quiet_NaN());
            require(!trial_event::item(event), "nonfinite or redundant pitch");
            event.kind = TraceKind::ominous_item_launch;
            event.b = 3021;
            require(!trial_event::item(event), "effect requires its data");
            event.c = 1;
            require(trial_event::item(event) == ready, "launch belongs to holder tick");
            ++event.a;
            require(!trial_event::item(event), "mismatched entity");
        }
    }
}

CIRCUIT_TEST("frozen trial egg contact validates its cell and replays the debit only once") {
    constexpr BlockPos target{0, 0, 2};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick(); // the joining player's chunks load
        h.tick({place(target, registry_block("trial_spawner")),
                SetPlayerSlot{player, hotbar_first, {items::pig_spawn_egg, 2}}});
        h.tick();
        h.selected({});
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.input(h.play("use_item_on").varint(0).position({0, 0, 2}).varint(2)
            .f32(.5f).f32(.5f).f32(0.f).boolean(false).boolean(false).varint(1).take());
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        const auto before = h.engine->dump();
        auto closed = engine_under_test()(h.bundle, 7, options, &before);
        h.sessions.process(h.network, h.out, *closed);
        const auto commands = h.queue.drain();
        require(commands.size() == 1 && contracts::get<PlayerUse>(commands[0].body).trial_egg_only, "restricted egg intent");
        const auto receipt = h.engine->apply_command_prefix(commands);
        require(receipt.trials.size() == 1 && receipt.trials.at({level, target}).spawner(), "same cell changed");
        for (bool omit : {true, false}) {
            auto bad = receipt;
            if (omit) bad.trials.clear();
            else bad.trials.at({level, target}) = trial_cell::empty(trial_cell::Kind::vault);
            bool invalid{};
            try { h.sessions.commit_prefix(commands, bad); }
            catch (const std::logic_error&) { invalid = true; }
            require(invalid, "missing or foreign cell rejected before publication");
        }
        h.sessions.commit_prefix(commands, receipt);
        const std::vector ids{h.packet("block_entity_data")};
        for (auto count : {1u, 0u}) {
            h.sessions.publish(*closed, h.out);
            h.out.flush();
            require(h.selected(ids).size() == count, "one tile update for the committed egg");
        }
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto after = h.engine->block_entity(level, target);
        require(after && *after && (*after)->trial.spawner() && (*after)->trial.spawner()->selected &&
                (*after)->trial.spawner()->selected->id == "minecraft:pig" &&
                h.engine->player(player)->slots[hotbar_first] == ItemStack{items::pig_spawn_egg, 1},
                "thaw selects the preset creature without spending another egg");
    }
}
} // namespace
} // namespace circuit::test::avatar
