// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/view/campfire_data.hpp"
#include <circuit/gameplay/campfire.hpp>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("campfire sounds, tile positions and saved clocks have independent wire representations") {
    using namespace protocol::nbt;
    for (auto version : {769, 772}) {
        server::Wire wire(version);
        TraceRecord cue{};
        cue.key.phase = Phase::commands;
        cue.kind = TraceKind::campfire_sound;
        cue.pos = {0, -60, 2};
        for (auto put : {0, 1}) {
            cue.a = put;
            const auto holder = put ? (version == 769 ? 1613 : 1689) : (version == 769 ? 604 : 617);
            const auto bytes = protocol::Writer{}.varint(version == 769 ? 0x6f : 0x6e).varint(holder).varint(4)
                .i32(4).i32(-476).i32(20).f32(1.f).f32(put ? .8f : 1.f).i64(13).take();
            require(wire.campfire_sound(cue, 13) == bytes, "measured holder, block center and pitch");
        }
        BlockEntity fire;
        fire.kind = BlockType::other;
        fire.campfire.emplace();
        fire.campfire->total[2] = 600;
        fire.slots.resize(4);
        fire.slots[2] = {items::beef, 1};
        const auto visible = view::campfire_data(fire.slots, wire);
        require(visible && visible->keys().size() == 1 && visible->find("Items") &&
                *visible->find("Items")->items().at(0).find("Slot") == Tag::byte(2), "sparse visual slots");
        const auto full = view::campfire_data(fire.slots, wire, &fire, cue.pos);
        require(full && *full->find("CookingTimes") == Tag::int_array({0, 0, 0, 0}) &&
                *full->find("CookingTotalTimes") == Tag::int_array({0, 0, 600, 0}) &&
                bool(full->find("components")) == (version == 772), "clocks in block reads only");
    }
}

CIRCUIT_TEST("a frozen campfire placement shows sparse food to both players before thaw") {
    constexpr BlockPos at{0, 0, 2};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Host h(version, portal_rules, nullptr, 0, false, data);
        h.join();
        const auto peer = h.network.connect(bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{8, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        std::vector<ItemStack> food(4);
        food[2] = {items::beef, 1};
        const ItemStack fire{items::campfire, 1, 0, data->game->with_container({}, food).value()};
        h.tick({place(at.relative(Direction::down), blocks::stone()), SetPlayerSlot{player, hotbar_first, fire}});
        h.tick();
        std::size_t cursor{};
        h.selected({});
        h.selected(bob, cursor, {});
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.input(h.play("use_item_on").varint(0).position({0, -1, 2}).varint(1)
            .f32(.5f).f32(1.f).f32(.5f).boolean(false).boolean(false).varint(1).take());
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        const auto state = h.engine->dump();
        auto closed = runtime::server_engine_factory()(bundle, 7, options, &state);
        h.sessions.process(h.network, h.out, *closed);
        const auto commands = h.queue.drain();
        require(commands.size() == 1 && contracts::get<PlayerUse>(commands.front().body).place_campfire_only,
                "one adjacent placement");
        const auto receipt = h.engine->apply_command_prefix(commands);
        require(receipt.campfires.at({level, at}) == food, "the item supplied only slot two");
        h.sessions.commit_prefix(commands, receipt);
        h.sessions.publish(*closed, h.out);
        h.out.flush();
        const std::vector ids{h.packet("block_entity_data")};
        const auto packet = h.wire.block_entity_data({0, 0, 2}, 33, view::campfire_data(food, h.wire).value());
        require(h.selected(ids) == std::vector<Bytes>{packet} && h.selected(bob, cursor, ids) == std::vector<Bytes>{packet},
                "both players see the same ingredient");
        h.engine->advance({});
        require(h.engine->block_entity(level, at).value().value().slots[2].empty(), "the ingredient cooks on thaw");
    }
}

CIRCUIT_TEST("campfire clicks coalesce per batch, validate the receipt and do not advance food while frozen") {
    constexpr BlockPos at{0, 0, 2};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        const auto* recipe = campfire_recipe(data->game.get(), items::beef);
        require(recipe && recipe->time == 600 && recipe->result == ItemStack{items::cooked_beef, 1}, "official recipe");
        // A server that recovers shows the food of a refused receipt as well.
        for (auto [frozen, refused] : {std::pair{false, false}, {true, false}, {true, true}}) {
            int reports{};
            Host h(version, portal_rules, nullptr, 0, false, data, false, 2, false, engine_under_test(),
                   std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, {},
                   refused ? std::function<void(std::string_view)>([&](std::string_view) { ++reports; }) : nullptr);
            h.join();
            const auto peer = h.network.connect(bundle.protocol);
            const auto bob = peer->id();
            std::size_t cursor{};
            h.network.admit({peer, {protocol::Uuid{8, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
            h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
            h.tick();
            const auto type = registry::find_block(bundle.schema.content_release, "campfire").value();
            h.tick({place(at, BlockState::registered(registry::block(type).default_state)),
                    SetPlayerSlot{player, hotbar_first, {items::beef, 3}}});
            h.tick();
            h.selected({});
            h.selected(bob, cursor, {});
            if (frozen) h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
            for (int seq : {1, 2}) h.input(h.play("use_item_on").varint(0).position({at.x, at.y, at.z}).varint(1)
                .f32(.5f).f32(1.f).f32(.5f).boolean(false).boolean(false).varint(seq).take());
            const auto expect = [&](bool fresh) {
                const std::vector ids{h.packet("block_entity_data")};
                const auto packets = h.selected(ids);
                require(packets == h.selected(bob, cursor, ids) && packets.size() == std::size_t(fresh),
                        "one tile on both clients and no repeat on timer changes");
                if (!fresh) return;
                const std::array<ItemStack, 4> final{{{items::beef, 1}, {items::beef, 1}, {}, {}}};
                const auto tag = view::campfire_data(final, h.wire);
                require(tag && packets.front() == h.wire.block_entity_data({0, 0, 2}, 33, *tag), "both visible slots");
            };
            if (!frozen) {
                h.tick();
                expect(true);
            } else {
                runtime::EngineOptions options;
                options.overworld_floor_y = -1;
                options.data = data->game;
                const auto state = h.engine->dump();
                auto closed = engine_under_test()(h.bundle, 7, options, &state);
                h.sessions.process(h.network, h.out, *closed);
                const auto commands = h.queue.drain();
                require(commands.size() == 2 && contracts::get<PlayerUse>(commands.front().body).cook_only,
                        "two restricted cooking requests");
                auto receipt = h.engine->apply_command_prefix(commands);
                require(receipt.campfires.size() == 1 && receipt.campfires.at({level, at}).at(1).item == items::beef,
                        "batch carries the four final positions");
                if (refused) ++receipt.first_root;
                else for (int sample : {0, 1, 2}) {
                    auto invalid = receipt;
                    if (sample == 0) invalid.campfires.clear();
                    if (sample == 1) invalid.campfires.begin()->second[0] = {items::cod, 1};
                    if (sample == 2) invalid.campfires.begin()->second.resize(3);
                    bool failed{};
                    try { h.sessions.commit_prefix(commands, invalid); }
                    catch (const std::logic_error&) { failed = true; }
                    require(failed, "do not publish a foreign or incomplete tile");
                }
                h.sessions.commit_prefix(commands, receipt);
                require(reports == refused, "one report for a refused receipt");
                for (int pass : {0, 1}) {
                    h.sessions.publish(*closed, h.out);
                    h.out.flush();
                    expect(pass == 0);
                }
                h.engine->advance({});
                h.sessions.publish(*h.engine, h.out);
                h.out.flush();
                expect(false);
            }
            const auto box = h.engine->block_entity(level, at).value().value();
            require(box.campfire && box.campfire->progress == std::array{1, 1, 0, 0} &&
                    h.engine->player(player)->slots[hotbar_first].count == 1, "one ordinary cooking turn");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
