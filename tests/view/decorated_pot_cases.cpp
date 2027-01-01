// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_predicate.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/view/pot_data.hpp"
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/server/components.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {
constexpr BlockPos deck{0, 0, 2};
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

std::shared_ptr<server::ServerData> ceramic_data(const char* version) {
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return {};
    return std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
}

struct Cabinet : Host {
    net::ConnId bob;
    std::size_t read_bob{};
    int sequence{};
    Cabinet(const char* version, const std::shared_ptr<server::ServerData>& data)
        : Host(version, portal_rules, nullptr, 0, false, data, false, 2, false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        bob = peer->id();
        network.admit({peer, {protocol::Uuid{8, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(bob, play("accept_teleportation").varint(1).take());
        tick();
        const auto type = registry::find_block(bundle.schema.content_release, "decorated_pot").value();
        tick({place(deck, BlockState::registered(registry::block(type).default_state)),
              SetPlayerSlot{player, hotbar_first, {items::egg, 1}}});
        tick();
        selected({});
        selected(bob, read_bob, {});
    }
    void click() {
        input(play("use_item_on").varint(0).position({deck.x, deck.y, deck.z}).varint(1)
              .f32(.5f).f32(1.f).f32(.5f).boolean(false).boolean(false).varint(++sequence).take());
    }
    void expect(const TraceRecord* cue, int rotation) {
        const std::vector ids{packet("sound"), packet("level_particles"), packet("block_event")};
        const auto got = selected(ids);
        require(got == selected(bob, read_bob, ids), "actor and nearby observer receive identical effects");
        std::size_t i{};
        if (cue) {
            const auto sound = wire.pot_sound(*cue, 0);
            require(!got.empty() && got.front().size() == sound.size() &&
                    std::equal(sound.begin(), sound.end() - 8, got.front().begin()), "position, volume and pitch");
            const int holder = (bundle.protocol == 769 ? 410 : 413) + (cue->a == 2);
            const auto pitch = cue->a == 1 ? .73125f : 1.f;
            const auto measured = protocol::Writer{}.varint(holder).varint(4).i32(4).i32(4).i32(20)
                                    .f32(1).f32(pitch).take();
            require(sound.size() == measured.size() + 9 &&
                    std::ranges::equal(measured, std::span(sound).subspan(1, measured.size())),
                    "one egg in a stack of sixteen has its own insertion pitch");
            ++i;
            if (cue->a == 1) {
                require(i < got.size() && got[i] == wire.particles(server::Wire::Particle::dust_plume,
                        {.5, 1.2, 2.5}, {}, 0, 7), "seven dust plumes");
                ++i;
            }
        }
        if (rotation >= 0) {
            const auto block = bundle.protocol == 769 ? 1083 : 1092;
            require(i < got.size() && got[i] == wire.block_event({0, 0, 2}, 1,
                    static_cast<std::uint8_t>(rotation), block), "block action follows the sound");
            ++i;
        }
        require(i == got.size(), "no other action or particle");
    }
};

CIRCUIT_TEST("brush input reveals seeded treasure on its fifth turn and keeps the table out of tile packets") {
    for (auto version : versions) {
        const auto data = ceramic_data(version);
        if (!data) continue;
        Cabinet h(version, data);
        const auto type = registry::find_block(h.bundle.schema.content_release, "suspicious_sand").value();
        SetBlock set{deck, BlockState::registered(registry::block(type).default_state).raw(), {}, true};
        set.treasure = Brushable{Excavation{{}, "minecraft:archaeology/desert_pyramid", 555}};
        const auto hidden = view::excavation_data(set.treasure, h.wire);
        const auto saved = view::excavation_data(set.treasure, h.wire, deck);
        require(hidden && hidden->keys().empty() && saved && saved->find("LootTableSeed")->integer() == 555,
                "only an authorized query can see the seed");
        h.input(h.play("move_player_rot").f32(0).f32(34).u8(1).take());
        h.tick({set, SetPlayerSlot{player, hotbar_first, {items::brush, 1}}});
        h.tick();
        h.selected({});
        h.selected(h.bob, h.read_bob, {});
        h.click();
        for (int turn = 1; turn < 5; ++turn) {
            h.tick();
            require(of_kind(h.engine->events(), TraceKind::brush_stroke).empty(), "no instantaneous brush stroke");
        }
        h.tick();
        const auto box = h.engine->block_entity(level, deck).value().value();
        require(box.treasure && box.treasure->item == ItemStack{items::tnt, 1} &&
                box.treasure->face == Direction::north && box.treasure->strokes == 1 &&
                box.treasure->table.empty() && !box.treasure->seed, "stock seed 555 and the actual ray face");
        const auto visible = view::excavation_data(box.treasure, h.wire).value();
        require(visible.find("hit_direction") && visible.find("hit_direction")->integer() == 2 &&
                visible.find("item") && !visible.find("LootTable"), "one exposed side");
        const auto packet = h.wire.block_entity_data({0, 0, 2}, 40, visible);
        const auto who = h.selected({h.packet("block_entity_data")});
        const auto others = h.selected(h.bob, h.read_bob, {h.packet("block_entity_data")});
        require(std::ranges::contains(who, packet) && std::ranges::contains(others, packet), "both views show the item");
        h.input(h.play("player_action").varint(5).position({0, 0, 0}).u8(0).varint(++h.sequence).take());
        for (int turn = 0; turn < 12; ++turn) h.tick();
        require(h.engine->block_entity(level, deck).value()->treasure == box.treasure, "release cancels the next stroke");
    }
}

CIRCUIT_TEST("a brush starts at a block and not by a use in the air") {
    for (auto version : versions) {
        const auto data = ceramic_data(version);
        if (!data) continue;
        Cabinet h(version, data);
        const auto type = registry::find_block(h.bundle.schema.content_release, "suspicious_sand").value();
        SetBlock set{deck, BlockState::registered(registry::block(type).default_state).raw(), {}, true};
        set.treasure = Brushable{Excavation{{items::diamond, 1}}};
        h.input(h.play("move_player_rot").f32(0).f32(34).u8(1).take());
        h.tick({set, SetPlayerSlot{player, hotbar_first, {items::brush, 1}}});
        h.tick();
        (void)h.selected({});
        const auto strokes = [&] {
            std::size_t n = 0;
            for (int turn = 0; turn < 8; ++turn) {
                h.tick();
                n += of_kind(h.engine->events(), TraceKind::brush_stroke).size();
            }
            return n;
        };
        h.input(h.play("use_item").varint(0).varint(++h.sequence).f32(0).f32(34).take());
        require(strokes() == 0, "nothing is brushed");
        require(!h.engine->player(player)->statistics.get(StatisticKind::used, "minecraft:brush"), "no block use in air");
        require(h.selected({h.packet("block_changed_ack")}).size() == 1, "the use is acknowledged");
        h.click();
        require(strokes() == 1, "the first stroke on the block");
        require(strokes() == 1 && h.engine->player(player)->statistics.get(StatisticKind::used, "minecraft:brush") == 1,
                "a second stroke belongs to the same use");
    }
}

CIRCUIT_TEST("paused brushing uses the live player clock but only the first stroke beats world cooldown") {
    for (auto version : versions) {
        const auto data = ceramic_data(version);
        if (!data) continue;
        Cabinet h(version, data);
        const auto type = registry::find_block(h.bundle.schema.content_release, "suspicious_gravel").value();
        SetBlock set{deck, BlockState::registered(registry::block(type).default_state).raw(), {}, true};
        set.treasure = Brushable{Excavation{{items::diamond, 1}}};
        h.input(h.play("move_player_rot").f32(0).f32(34).u8(1).take());
        h.tick({set, SetPlayerSlot{player, hotbar_first, {items::brush, 1}}});
        h.tick();
        const auto initial = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        auto closed = engine_under_test()(h.bundle, 7, options, &initial);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.click();
        for (int pulse = 1; pulse <= 15; ++pulse) {
            h.sessions.process(h.network, h.out, *closed);
            h.sessions.process(h.network, h.out, *closed);
            const auto commands = h.queue.drain();
            if (pulse == 5 || pulse == 15) {
                require(commands.size() == 1 && contracts::get<PlayerUse>(commands.front().body).brush_only,
                        "exactly one stroke per pulse");
                const auto receipt = h.engine->apply_command_prefix(commands);
                require(of_kind(receipt.events, TraceKind::brush_stroke).size() == 1 &&
                        receipt.excavations.size() == (pulse == 5 ? 1u : 0u), "only the first stroke changed the surface");
                if (pulse == 5) {
                    auto incomplete = receipt;
                    incomplete.excavations.clear();
                    bool refused = false;
                    try { h.sessions.commit_prefix(commands, incomplete); }
                    catch (const std::logic_error&) { refused = true; }
                    require(refused, "no publication without the matching item");
                }
                h.sessions.commit_prefix(commands, receipt);
            } else require(commands.empty(), "no early stroke");
            h.sessions.publish(*closed, h.out);
            h.out.flush();
        }
        require(h.engine->time() == closed->time(), "world clock frozen");
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.engine->block_entity(level, deck).value()->treasure->strokes == 1, "only one effective stroke");
    }
}

CIRCUIT_TEST("decorated pot components and tile updates agree on face order and inventory") {
    for (auto version : versions) {
        const auto data = ceramic_data(version);
        if (!data) continue;
        Cabinet h(version, data);
        const auto ctx = server::component_context(h.bundle, data->registries);
        const auto& tables = *protocol::ContentTables::for_protocol(h.bundle.protocol);
        const auto& codec = *protocol::ComponentCodec::for_protocol(h.bundle.protocol);
        const auto type = codec.type_id("pot_decorations").value();
        require(type == (h.bundle.protocol == 769 ? 61 : 65), "pot decoration type");
        const auto parse = [&](std::string_view raw) { return server::item_argument(raw, tables, codec, ctx); };
        const auto parsed = parse(R"(decorated_pot[pot_decorations=["minecraft:angler_pottery_sherd","minecraft:brick","minecraft:heart_pottery_sherd"]])");
        require(parsed && parsed->stack.components.added().size() == 1, "short face list");
        const auto& part = parsed->stack.components.added().front();
        const auto saved = codec.to_save(type, part.value, ctx);
        require(saved && saved->items().size() == 4 && saved->items()[3].text() == "minecraft:brick" &&
                std::ranges::equal(codec.from_save(type, *saved, ctx).value(), part.value), "padded and stable");
        require(!parse(R"(decorated_pot[pot_decorations=["minecraft:air"]])") &&
                !parse(R"(decorated_pot[pot_decorations=["minecraft:brick","minecraft:brick","minecraft:brick","minecraft:brick","minecraft:brick"]])"),
                "reject unknown and excess side labels");
        const PotSides expected{items::angler_pottery_sherd, items::brick, items::heart_pottery_sherd, items::brick};
        const std::array contents{ItemStack{items::apple, 3}};
        const auto& game = *data->game;
        const auto patch = game.with_container(parsed->stack.components, contents).value();
        const auto slots = game.container_of(patch).value();
        require(slots.size() == 1 && slots[0] == contents[0], "a single indexed stack");
        PotSides faces;
        const auto remainder = game.place_pot(game.with_container(patch, {}).value(), faces);
        require(remainder && remainder->empty() && faces == expected &&
                game.pot_decorations(faces) == parsed->stack.components, "placement and recovery use the same slots");
        BlockEntity box;
        box.kind = BlockType::other;
        box.slots = slots;
        box.pot_sherds = faces;
        const auto tile = view::pot_data(box, h.wire);
        require(tile && tile->keys().size() == 2 && tile->find("sherds") && *tile->find("sherds") == *saved &&
                tile->find("item") && tile->find("item")->find("count")->integer() == 3,
                "client update contains the item and faces");
        const auto record = view::pot_data(box, h.wire, deck);
        require(record && record->find("id")->text() == "minecraft:decorated_pot" &&
                record->find("z")->integer() == 2 && bool(record->find("components")) == (h.bundle.protocol == 772),
                "block query includes identity and position");
        box.slots[0] = {};
        box.pot_sherds = brick_sides;
        require(view::pot_data(box, h.wire)->keys().empty(), "plain pot omits both fields");
    }
}

CIRCUIT_TEST("decorated pot use sends the sound and any particles before the positive or negative wobble") {
    for (auto version : versions) {
        const auto data = ceramic_data(version);
        if (!data) continue;
        Cabinet h(version, data);
        for (int i : {0, 1}) {
            h.click();
            h.tick();
            const auto cues = of_kind(h.engine->events(), TraceKind::decorated_pot_use);
            require(cues.size() == 1 && cues.front().a == static_cast<unsigned>(1 + i), "one cue per click");
            h.expect(&cues.front(), i);
        }
    }
}

CIRCUIT_TEST("frozen decorated pot receipt checks the stack and defers only the wobble") {
    for (auto version : versions) {
        const auto data = ceramic_data(version);
        if (!data) continue;
        Cabinet h(version, data);
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        for (int rotation : {0, 1}) {
            const auto state = h.engine->dump();
            auto closed = engine_under_test()(h.bundle, 7, options, &state);
            h.click();
            h.sessions.process(h.network, h.out, *closed);
            const auto commands = h.queue.drain();
            require(commands.size() == 1 && contracts::get<PlayerUse>(commands.front().body).decorated_pot_only,
                    "one restricted intent");
            const auto receipt = h.engine->apply_command_prefix(commands);
            const auto cues = of_kind(receipt.events, TraceKind::decorated_pot_use);
            require(cues.size() == 1, "one recorded cue");
            auto bad = receipt;
            for (auto& e : bad.events) if (e.kind == TraceKind::decorated_pot_use)
                e.c = rotation == 0 ? 0 : 1;
            bool refused = false;
            try { h.sessions.commit_prefix(commands, bad); }
            catch (const std::logic_error&) { refused = true; }
            require(refused, "a malformed cue leaves publication untouched");
            h.sessions.commit_prefix(commands, receipt);
            for (int pass : {0, 1}) {
                h.sessions.publish(*closed, h.out);
                h.out.flush();
                h.expect(pass ? nullptr : &cues.front(), -1);
            }
            h.engine->advance({});
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            h.expect(nullptr, rotation);
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
