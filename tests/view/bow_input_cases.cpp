// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/gameplay/rng.hpp>
#include <algorithm>
#include <array>

namespace circuit::test::avatar {
namespace {

void draw(Host& h, int hand, float yaw = 0, float pitch = 0) {
    h.input(h.play("use_item").varint(hand).varint(3).f32(yaw).f32(pitch).take());
}

void release(Host& h) {
    h.input(h.play("player_action").varint(5).position({0, 0, 0}).i8(0).varint(4).take());
}

struct Draw {
    PlayerBow command;
    std::uint64_t admission;
};

std::vector<Draw> pending(Host& h) {
    h.sessions.process(h.network, h.out, *h.engine);
    std::vector<Draw> draws;
    (void)h.queue.all_pending([&](auto admission, const CommandBody& body, auto dimension) {
        if (const auto* shot = contracts::get_if<PlayerBow>(&body)) {
            require(dimension == level, "the current level");
            draws.push_back({*shot, admission});
        }
        return true;
    });
    return draws;
}

CIRCUIT_TEST("bow use counts server advances in either hand and one release captures the last look") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int hand : {0, 1}) {
            Host h(version, portal_rules);
            const auto slot = hand ? offhand_slot : hotbar_first;
            const auto other = hand ? hotbar_first : offhand_slot;
            h.join();
            h.tick({SetPlayerSlot{player, slot, {items::bow, 1}}, SetPlayerSlot{player, other, {items::arrow, 2}}});
            h.selected({});
            draw(h, hand);
            require(pending(h).empty(), "starting a draw does not fire");
            h.tick();
            server::Wire::PlayerData active{};
            active.living = hand ? 3 : 1;
            require(h.selected({h.packet("set_entity_data")}) == std::vector<Bytes>{h.wire.player_data(1, active)}, "raised hand");
            for (int i = 0; i < 7; ++i) h.tick();
            draw(h, hand);
            require(pending(h).empty(), "a repeated use does not fire");
            for (int i = 0; i < 12; ++i) h.tick();
            h.input(h.play("move_player_rot").f32(405).f32(-8).u8(1).take());
            release(h);
            release(h);
            const auto shots = pending(h);
            require(shots.size() == 1, "one shot");
            const auto expected = gameplay::Rng::derive_seed({0, player.hi, player.lo, shots[0].admission});
            require(shots[0].command == PlayerBow{player, slot, 20, 45, -8, expected}, "ticks, rotation and server stream");
            const auto snapshot = h.engine->player(player);
            require(snapshot->slots[slot] == ItemStack{items::bow, 1} &&
                    snapshot->slots[other] == ItemStack{items::arrow, 2}, "no predicted ammunition or durability");
        }
    }
}

CIRCUIT_TEST("survival and adventure bows require ammunition while creative permits an empty inventory") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (std::uint8_t mode : {0, 1, 2, 3}) {
            Host h(version, portal_rules, nullptr, mode);
            h.join();
            h.tick({SetPlayerSlot{player, 36, {items::bow, 1}}});
            draw(h, 0);
            for (int i = 0; i < 4; ++i) h.tick();
            release(h);
            require(pending(h).size() == (mode == 1 ? 1 : 0), "only creative can draw");
        }
        Host h(version, portal_rules);
        h.join();
        h.tick({SetPlayerSlot{player, 36, {items::bow, 1}}, SetPlayerSlot{player, 9, {items::arrow, 1}},
                SetPlayerSlot{player, 45, {items::spectral_arrow, 1}}});
        draw(h, 0);
        h.tick();
        release(h);
        require(pending(h).empty(), "unsupported arrow in the off hand cannot spend a different stack");
        Host old(version, player_rules);
        old.join();
        old.tick({SetPlayerSlot{player, 36, {items::bow, 1}}, SetPlayerSlot{player, 9, {items::arrow, 1}}});
        draw(old, 0);
        release(old);
        require(pending(old).empty() && old.queue.size() == 1 &&
                    old.queue.all_pending([](auto, const CommandBody& body, auto) {
                        return contracts::holds_alternative<PlayerUseItem>(body);
                    }), "earlier rules preserve the use-item path");
    }
}

CIRCUIT_TEST("bow draws cannot survive a hand replacement, a death or a new connection") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int i = 0; i < 5; ++i) {
            const auto slot = i == 1 ? offhand_slot : hotbar_first;
            Host h(version, portal_rules);
            h.join();
            h.tick({SetPlayerSlot{player, slot, {items::bow, 1}}, SetPlayerSlot{player, 9, {items::arrow, 2}}});
            draw(h, i == 1);
            for (int s = 0; s < 5; ++s) h.tick();
            if (i < 2) {
                h.input(h.play("set_carried_item").i16(1).take());
                h.input(h.play("set_carried_item").i16(0).take());
            } else if (i == 2) h.tick({SetPlayerSlot{player, slot, {}}});
            else if (i == 3) h.tick({PlayerHurt{player, 30, static_cast<std::uint8_t>(Harm::kill)}});
            else {
                h.network.leave(h.id);
                h.tick();
                h.join();
                h.tick();
            }
            release(h);
            require(pending(h).size() == (i == 1 ? 1 : 0), "hotbar changes leave only the offhand draw active");
        }
    }
}

CIRCUIT_TEST("the bow input path spends once on accepted shots and leaves short releases intact") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto& [duration, mode, slot] : std::array{
                 std::array{2, 0, 36}, std::array{3, 0, 36}, std::array{19, 2, 45}, std::array{20, 1, 45}}) {
            Host h(version, portal_rules, nullptr, static_cast<std::uint8_t>(mode));
            h.join();
            const auto hand = static_cast<std::uint8_t>(slot);
            const auto ammo = static_cast<std::uint8_t>(slot == 45 ? 36 : 9);
            h.tick({SetPlayerSlot{player, hand, {items::bow, 1}}, SetPlayerSlot{player, ammo, {items::arrow, 3}}});
            draw(h, slot == 45);
            for (int i = 0; i < duration; ++i) h.tick();
            h.selected({});
            release(h);
            release(h);
            h.tick();
            const auto world = h.engine->dump();
            const auto& entities = world.level(level).entities;
            const bool accepted = duration >= 3;
            require(entities.size() == static_cast<std::size_t>(accepted), "one arrow on a usable release");
            if (accepted) {
                const auto& arrow = entities.front();
                require(arrow.kind == EntityKind::arrow && arrow.arrow().shot &&
                            arrow.arrow().shot->owner == player && arrow.arrow().shot->critical == (duration >= 20) &&
                            arrow.arrow().shot->creative_only == (mode == 1), "charge and ownership reach the simulation");
            }
            const auto inv = h.engine->player(player);
            const bool spent = accepted && mode != 1;
            require(inv->slots[ammo].count == (spent ? 2 : 3) && inv->slots[hand].damage == (spent ? 1 : 0),
                    "authoritative inventory result");
            server::Wire::PlayerData state{};
            state.living = slot == 45 ? 2 : 0;
            const auto delivered = h.selected({h.packet("set_entity_data")});
            require(std::ranges::count(delivered, h.wire.player_data(1, state)) == 1,
                    "the release clears only the use bit");
        }
    }
}

CIRCUIT_TEST("bow release rechecks available arrows after earlier commands and clears a failed draw") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick({SetPlayerSlot{player, 36, {items::bow, 1}}, SetPlayerSlot{player, 9, {items::arrow, 1}}});
        draw(h, 0);
        for (int i = 0; i < 5; ++i) h.tick();
        h.queue.admit(SetPlayerSlot{player, 9, {}}).value();
        release(h);
        h.tick();
        const auto inventory = h.engine->player(player);
        require(h.engine->dump().level(level).entities.empty() && inventory->slots[9].empty() &&
                    !inventory->slots[36].damage, "an earlier removal wins");
        h.tick({SetPlayerSlot{player, 9, {items::arrow, 1}}});
        release(h);
        require(pending(h).empty(), "a failed release cannot be retried without drawing");
    }
}

CIRCUIT_TEST("bow swaps cancel in either hand even when a second swap restores both stacks") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int hand : {0, 1}) for (int swaps : {0, 1, 2}) {
            Host h(version, portal_rules);
            h.join();
            const auto slot = hand ? offhand_slot : hotbar_first;
            h.tick({SetPlayerSlot{player, slot, {items::bow, 1}}, SetPlayerSlot{player, 9, {items::arrow, 2}}});
            draw(h, hand);
            for (int i = 0; i < 5; ++i) h.tick();
            h.input(h.play("set_carried_item").i16(0).take());
            for (int i = 0; i < swaps; ++i)
                h.input(h.play("player_action").varint(6).position({0, 0, 0}).i8(0).varint(i + 5).take());
            release(h);
            require(pending(h).size() == (swaps ? 0 : 1), "only a real change cancels");
            h.tick();
            require(h.engine->player(player)->slots[9].count == (swaps ? 2 : 1), "no ammo spent on a cancelled draw");
        }
    }
}

CIRCUIT_TEST("a bow aims from the use angles until a subsequent rotation supersedes them") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool rotated : {false, true}) {
            Host h(version, portal_rules);
            h.join();
            h.tick({SetPlayerSlot{player, 36, {items::bow, 1}}, SetPlayerSlot{player, 9, {items::arrow, 2}}});
            draw(h, 0, 405, -8);
            require(pending(h).empty(), "aim without release");
            h.tick();
            const auto inventory = h.engine->player(player);
            require(inventory->avatar->yaw == 45 && inventory->avatar->pitch == -8, "persistent pose after use");
            for (int i = 0; i < 4; ++i) h.tick();
            if (rotated) h.input(h.play("move_player_rot").f32(-25).f32(17).u8(1).take());
            release(h);
            const auto shots = pending(h);
            require(shots.size() == 1 && shots[0].command.ticks == 5 &&
                    shots[0].command.yaw == (rotated ? -25 : 45) && shots[0].command.pitch == (rotated ? 17 : -8),
                    "latest accepted angles and server charge");
        }
    }
}

CIRCUIT_TEST("zero-tick bow draws publish only the lowered hand and never fire") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick({SetPlayerSlot{player, 36, {items::bow, 1}}, SetPlayerSlot{player, 9, {items::arrow, 2}}});
        h.selected({});
        draw(h, 0);
        release(h);
        h.tick();
        server::Wire::PlayerData state{};
        state.living = 0;
        require(h.selected({h.packet("set_entity_data")}) == std::vector<Bytes>{h.wire.player_data(1, state)},
                "single idle-hand update for use and release in one batch");
        h.tick();
        require(h.selected({h.packet("set_entity_data")}).empty(), "no stale release on the next tick");
        require(h.engine->dump().level(level).entities.empty() &&
                h.engine->player(player)->slots[9].count == 2, "no arrow spent");
    }
}

} // namespace
} // namespace circuit::test::avatar
