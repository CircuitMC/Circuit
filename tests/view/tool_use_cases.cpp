// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/contracts/tool_use.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <span>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("hand tool sounds preserve both recorded holder sets and fixed block centers") {
    using enum ToolUse;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const bool legacy = h.bundle.protocol == 769;
        const auto check = [&](ToolUse action, int holder, std::int64_t seed) {
            const auto expected = protocol::Writer{}.varint(legacy ? 0x6f : 0x6e).varint(holder).varint(4)
                .i32(4).i32(-476).i32(20).f32(1).f32(1).i64(seed).take();
            require(h.wire.tool_sound(action, {0, -60, 2}, seed) == expected, "complete tool sound");
        };
        check(strip, 86, std::bit_cast<std::int64_t>(legacy ? 0xe44b09edcd59dd12ULL : 0x7d9e8cc5fa4f9b80ULL));
        check(scrape, 87, std::bit_cast<std::int64_t>(legacy ? 0x224ffa581fbe30d1ULL : 0xa4db85f02ce28902ULL));
        check(wax_off, 88, std::bit_cast<std::int64_t>(legacy ? 0xb391f7c222c9aad1ULL : 0x3db9caf5b8d642bdULL));
        check(till, legacy ? 714 : 739, std::bit_cast<std::int64_t>(legacy ? 0xeb06cc7e2760d144ULL : 0xd02cd845848352fbULL));
        check(flatten, legacy ? 1265 : 1306, std::bit_cast<std::int64_t>(legacy ? 0x069b6752b478a360ULL : 0x96c3f50b4deb8b4fULL));
        for (const auto silent : {wax_on, extinguish}) {
            bool rejected{};
            try { (void)h.wire.tool_sound(silent, {}, 0); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "a level event cannot also play a tool sound");
        }
    }
}

constexpr BlockPos target{0, 0, 2};

struct ToolBench : Host {
    net::ConnId observer{};
    std::size_t offset{};
    int sequence{};
    std::vector<int> effects{packet("sound"), packet("level_event"), packet("entity_event")};

    explicit ToolBench(const char* version, const WorldDump* world = nullptr)
        : Host(version, portal_rules, world, 0, true, {}, false, 2, false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        observer = peer->id();
        network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(observer, play("accept_teleportation").varint(1).take());
        tick({SetGameRule{"randomTickSpeed", 0}});
    }
    void equip(const char* source, ItemStack stack, std::uint8_t slot = hotbar_first) {
        const auto block = registry::find_block(bundle.schema.content_release, source).value();
        tick({place(target, BlockState::registered(registry::block(block).default_state)),
              SetPlayerSlot{player, hotbar_first, {}}, SetPlayerSlot{player, offhand_slot, {}},
              SetPlayerSlot{player, slot, stack}});
        selected({});
        selected(observer, offset, {});
    }
    void click(std::uint8_t slot = hotbar_first, int face = 1) {
        input(play("use_item_on").varint(slot == offhand_slot).position({target.x, target.y, target.z})
                  .varint(face).f32(.5F).f32(face == 1 ? 1.F : 0.F).f32(.5F)
                  .boolean(false).boolean(false).varint(++sequence).take());
        tick();
    }
    void check(std::vector<Bytes> got, const std::vector<Bytes>& expected, bool actor) {
        require(got.size() > expected.size(), "tool feedback precedes the block reply");
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto& want = expected.at(i);
            const auto& frame = got.at(i);
            if (protocol::open_packet(want)->id == packet("sound")) {
                // The sound seed comes from the session stream.
                const auto count = want.size() - 8;
                require(want.size() == frame.size() &&
                        std::ranges::equal(std::span{want}.first(count), std::span{frame}.first(count)),
                        "one centered tool sound");
            } else require(want == frame, "tool level event and hand status in order");
        }
        if (actor) {
            require(got.back() == wire.block_changed_ack(sequence), "the actor receives the final acknowledgement");
            got.pop_back();
        }
        require(got.size() > expected.size(), "the changed block is visible");
        for (auto i = expected.size(); i < got.size(); ++i)
            require(protocol::open_packet(got.at(i))->id == packet("block_update"), "only block replies remain");
    }
};

CIRCUIT_TEST("hand tool feedback distinguishes prediction, shared effects and both breaking hands") {
    using enum ToolUse;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        ToolBench h(version);
        auto types = h.effects;
        types.push_back(h.packet("block_update"));
        types.push_back(h.packet("block_changed_ack"));
        const auto run = [&](const char* block, std::uint16_t item, ToolUse action, int effect,
                             std::uint8_t slot = hotbar_first, bool broken = false) {
            ItemStack stack{item, 1};
            if (broken) stack.damage = 249;
            h.equip(block, stack, slot);
            h.click(slot);
            const auto events = of_kind(h.engine->events(), TraceKind::tool_use);
            require(events.size() == 1 && tool_use_data(events.front()) == ToolUseEvent{action, slot, broken},
                    "one accepted tool use in the selected hand");
            std::vector<Bytes> actor, observer;
            if (action != extinguish && action != wax_on)
                observer.push_back(h.wire.tool_sound(action, target, 0));
            if (effect) {
                observer.push_back(h.wire.level_event(effect, {0, 0, 2}, 0));
                if (action == extinguish) actor.push_back(observer.back());
            }
            if (broken) {
                actor.push_back(h.wire.entity_event(h.sessions.find(h.id)->number, slot == offhand_slot ? 48 : 47));
                observer.push_back(actor.back());
            }
            h.check(h.selected(types), actor, true);
            h.check(h.selected(h.observer, h.offset, types), observer, false);
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            require(h.selected(types).empty() && h.selected(h.observer, h.offset, types).empty(),
                    "publication without a step cannot repeat a tool effect");
        };
        run("oak_log", items::iron_axe, strip, 0);
        run("oxidized_cut_copper", items::iron_axe, scrape, 3005, hotbar_first, true);
        run("waxed_exposed_cut_copper", items::iron_axe, wax_off, 3004, offhand_slot, true);
        run("exposed_cut_copper", items::honeycomb, wax_on, 3003);
        run("dirt", items::iron_hoe, till, 0);
        run("grass_block", items::iron_shovel, flatten, 0);
        run("campfire", items::iron_shovel, extinguish, 1009);
        run("soul_campfire", items::iron_shovel, extinguish, 1009, offhand_slot, true);
        h.equip("campfire", {items::iron_shovel, 1, 249});
        h.click(hotbar_first, 0);
        require(of_kind(h.engine->events(), TraceKind::tool_use).empty() && h.selected(h.effects).empty() &&
                h.selected(h.observer, h.offset, h.effects).empty(), "a rejected use has no sound, level event or break");
    }
}

CIRCUIT_TEST("hand tool ranges use the block center for sound and the integer corner for particles") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto probe = [&](Vec3 position, bool sound, bool particles) {
            WorldDump world;
            world.entity_namespace = ns;
            world.next_entity_id = 1;
            auto& inventory = world.players.emplace_back();
            inventory.player = {2, 6};
            auto& body = inventory.avatar.emplace();
            body.position = position;
            body.game_mode = 1;
            ToolBench h(version, &world);
            h.equip("oxidized_cut_copper", {items::iron_axe, 1});
            h.click();
            const auto frames = h.selected(h.observer, h.offset, h.effects);
            require(frames.size() == std::size_t(sound) + particles &&
                    (!sound || protocol::open_packet(frames.front())->id == h.packet("sound")) &&
                    (!particles || frames.back() == h.wire.level_event(3005, {0, 0, 2}, 0)),
                    "strict tool range for a stationary observer");
        };
        probe({16.499, .5, 2.5}, true, true);
        probe({16.5, .5, 2.5}, false, true);
        probe({63.999, 0, 2}, false, true);
        probe({64, 0, 2}, false, false);
    }
}
} // namespace
} // namespace circuit::test::avatar
