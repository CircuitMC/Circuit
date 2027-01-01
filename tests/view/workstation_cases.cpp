// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/contracts/workstation.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/rng.hpp>
#include <algorithm>
#include <span>

namespace circuit::test::avatar {
namespace {
constexpr BlockPos station{0, 0, 2};
constexpr PlayerKey second{2, 6};
using Cue = WorkstationUse;

CIRCUIT_TEST("workstation sounds keep the recorded holders, category, center and pitch") {
    for (int protocol : {769, 772}) {
        server::Wire wire(protocol);
        const bool old = protocol == 769;
        const auto exact = [&](Cue action, int holder, float pitch = 1.f) {
            const auto expected = protocol::Writer{}.varint(old ? 0x6f : 0x6e).varint(holder).varint(4)
                                      .i32(4).i32(-476).i32(20).f32(1).f32(pitch).i64(71).take();
            require(wire.workstation_sound({action, pitch}, {0, -60, 2}, 71) == expected, "captured block sound");
        };
        exact(Cue::cut, old ? 1472 : 1513);
        exact(Cue::weave, old ? 1470 : 1511);
        exact(Cue::map, old ? 1471 : 1512);
        exact(Cue::enchant, old ? 487 : 499, old ? .9433629f : .95735675f);
    }
}

struct Menus : Host {
    const gameplay::GameData& game;
    net::ConnId bob{};
    std::size_t seen{};
    int teleport_id{1};
    const std::vector<int> kinds{packet("level_event"), packet("sound")};

    Menus(const char* version, const std::shared_ptr<server::ServerData>& data)
        : Host(version, portal_rules, nullptr, 0, true, data, false, 2, false, engine_under_test()), game(*data->game) {
        join();
        const auto peer = network.connect(bundle.protocol);
        bob = peer->id();
        network.admit({peer, {protocol::Uuid{second.hi, second.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(bob, play("accept_teleportation").varint(1).take());
        tick({place({0, -1, 2}, blocks::stone()), SetGameRule{"randomTickSpeed", 0}});
    }
    void clear() {
        selected({});
        selected(bob, seen, {});
    }
    void watch(std::string_view text) {
        command(text);
        tick();
        network.receive(bob, play("accept_teleportation").varint(++teleport_id).take());
        tick();
        clear();
    }
    void both(const std::vector<Bytes>& expected, bool hears = true) {
        require(selected(kinds) == expected, "workstation event for the user");
        require(selected(bob, seen, kinds) == (hears ? expected : std::vector<Bytes>{}), "workstation event radius");
    }
    void sounds(Cue cue, std::size_t n, bool hears = true, float pitch = 1.f) {
        const auto frames = selected(kinds);
        require(frames.size() == n && selected(bob, seen, kinds) == (hears ? frames : std::vector<Bytes>{}),
                "one common packet per audible menu use");
        const auto expected = wire.workstation_sound({cue, pitch}, station, 0);
        const auto length = expected.size() - 8;
        for (const auto& f : frames)
            require(f.size() == expected.size() && std::ranges::equal(std::span(f).first(length), std::span(expected).first(length)),
                    "table position, pitch and source");
    }
};

ContainerClick shift(std::int16_t slot) { return {player, station, slot, 0, 1, false, {}, {}}; }

void grind_book(Menus& h) {
    const auto patch = h.game.with_enchantments({}, true, {{h.game.bane_of_arthropods.value(), 1}}, false, 0).value();
    h.tick({place(station, registry_block("grindstone")), SetPlayerSlot{player, 9, {items::enchanted_book, 1, 0, patch}}, shift(3)});
    const auto book = h.engine->player(player)->grind[2];
    require(book.item == items::book && book.count == 1, "the last stored enchantment comes off");
    // client/grindstone compares the components of the plain book as well.
    if (h.bundle.protocol == 769) {
        const auto added = book.components.added();
        require(added.size() == 1 && added.front().type == h.wire.components().type_id("stored_enchantments") &&
                !added.front().value.empty() && added.front().value.front() == std::byte{0}, "1.21.4 keeps the empty list");
    } else {
        require(book.components.empty(), "1.21.8 removes the component");
    }
    h.tick({shift(2)});
    const auto after = h.engine->player(player).value();
    require(after.slots[44] == book && std::ranges::all_of(after.grind, &ItemStack::empty), "take the preview unchanged");
}

void shared_table(Menus& h) {
    h.tick({place(station, registry_block("stonecutter")), SetPlayerSlot{player, 9, {items::stone, 5}},
            SetPlayerSlot{second, 9, {items::stone, 5}}});
    h.clear();
    for (const auto id : {h.id, h.bob})
        h.network.receive(id, h.play("use_item_on").varint(0).position({0, 0, 2}).varint(1).f32(.5f).f32(1).f32(.5f)
                               .boolean(false).boolean(false).varint(1).take());
    h.tick();
    const auto open = h.packet("open_screen");
    require(h.selected({open}).size() == 1 && h.selected(h.bob, h.seen, {open}).size() == 1, "two independent windows");
    const auto click = [&](net::ConnId id, int slot, int mode) {
        h.network.receive(id, h.play("container_click").varint(1).varint(0).i16(slot).i8(0).varint(mode).varint(0).u8(0).take());
    };
    for (const auto id : {h.id, h.bob}) {
        click(id, 1, 1);
        click(id, 2, 1);
        h.network.receive(id, h.play("container_button_click").varint(1).varint(0).take());
    }
    h.tick();
    h.both({});
    for (const auto id : {h.id, h.bob}) {
        click(id, 1, 0);
        click(id, 1, 0);
    }
    h.tick();
    for (const auto actor : {player, second}) {
        const auto inv = h.engine->player(actor).value();
        require(inv.cutter[0].count == 3 && !inv.cursor.empty(), "two takes for each user");
    }
    const auto sound = h.packet("sound");
    const auto packets = h.selected({sound, h.packet("container_set_slot"), h.packet("container_set_content")});
    const auto type = [](const Bytes& bytes) { return protocol::open_packet(bytes)->id; };
    const auto heard = h.selected(h.bob, h.seen, {sound});
    require(packets.size() > 2 && std::ranges::count(packets, sound, type) == 2 &&
            type(packets.front()) == sound && heard == std::vector<Bytes>{packets[0], packets[1]},
            "one shared sound for each user's two actions before inventory sync");
    click(h.id, 1, 1);
    h.tick();
    h.sounds(Cue::cut, 1);

    // Closing and reopening the same block three times in one frame
    // produces a new sound for each window.
    const CloseContainer close{player, {}, {}, false, station};
    PlayerUse use{};
    use.player = player;
    use.slot = hotbar_first;
    use.face = Direction::up;
    use.pos = station;
    use.survival = true;
    use.reach = use.free = 3;
    std::vector<CommandBody> operations;
    for (int i = 0; i < 3; ++i)
        append(operations, {close, use, SetPlayerSlot{player, 9, {items::stone, 2}}, shift(2),
                            ContainerButton{player, station, 0}, shift(1)});
    h.tick(std::move(operations));
    h.sounds(Cue::cut, 3);
    h.tick();
    h.both({});
}

void audience(Menus& h) {
    h.tick({place(station, registry_block("stonecutter"))});
    const auto take = [&] {
        h.tick({SetPlayerSlot{player, 9, {items::stone, 3}}, shift(2), ContainerButton{player, station, 0}, shift(1)});
    };
    h.watch("tp Bob 16.499 0.5 2.5");
    take();
    h.sounds(Cue::cut, 1);
    h.watch("tp Bob 16.5 0.5 2.5");
    take();
    h.sounds(Cue::cut, 1, false);

    h.tick({place(station, registry_block("grindstone"))});
    const auto grind = [&] {
        std::vector<CommandBody> work;
        for (int i = 0; i < 2; ++i)
            append(work, {SetPlayerSlot{player, 9, {items::iron_sword, 1, 100}},
                          SetPlayerSlot{player, 10, {items::iron_sword, 1, 110}}, shift(3), shift(4), shift(2)});
        h.tick(std::move(work));
    };
    const auto grind_event = h.wire.level_event(1042, {0, 0, 2}, 0);
    h.watch("tp Bob 63.5 0 2.5");
    grind();
    h.both({grind_event, grind_event});
    h.watch("tp Bob 63.999 0 2.5");
    grind();
    h.both({grind_event, grind_event}, false);
    h.watch("execute in the_end run tp Bob 0.5 0 2.5");
    grind();
    h.both({grind_event, grind_event}, false);
}

void other_results(Menus& h) {
    h.tick({ChangeExperience{player, 30, true, true}, place(station, registry_block("smithing_table"))});
    h.clear();
    h.tick({SetPlayerSlot{player, 9, {items::netherite_upgrade_smithing_template, 1}},
            SetPlayerSlot{player, 10, {items::diamond_sword, 1}}, SetPlayerSlot{player, 11, {items::netherite_ingot, 1}},
            shift(3), shift(4), shift(5), shift(6), shift(3), shift(3)});
    h.both({h.wire.level_event(1044, {0, 0, 2}, 0)});
    h.tick({place(station, registry_block("anvil")), SetPlayerSlot{player, 9, {items::iron_pickaxe, 1, 20}},
            SetPlayerSlot{player, 10, {items::iron_ingot, 1}}, shift(3), shift(4), shift(2)});
    h.both({h.wire.level_event(1030, {0, 0, 2}, 0)});
    h.tick({place(station, registry_block("loom")), SetPlayerSlot{player, 9, {items::white_banner, 4}},
            SetPlayerSlot{player, 10, {items::red_dye, 4}}, shift(4), shift(5), ContainerButton{player, station, 0}, shift(3)});
    h.sounds(Cue::weave, 1);
    h.tick({place(station, registry_block("cartography_table")), SetPlayerSlot{player, 36, {items::map, 1}},
            PlayerUseItem{player, 36, {.5, 1.62, .5}, 0, 90, 4.5, true, {}}});
    require(h.engine->player(player)->slots[36].item == items::filled_map, "map created in the main hand");
    h.clear();
    h.tick({SetPlayerSlot{player, 9, {items::paper, 1}}, shift(30), shift(3), shift(2)});
    h.sounds(Cue::map, 1);
}

void enchant_offer(Menus& h) {
    h.tick({place(station, registry_block("enchanting_table")), ChangeExperience{player, 30, true, true},
            SetPlayerSlot{player, 9, {items::diamond_pickaxe, 1}}, SetPlayerSlot{player, 10, {items::lapis_lazuli, 2}}});
    h.clear();
    const ContainerButton offer{player, station, 0};
    h.tick({shift(2), offer});
    h.both({});
    require(h.engine->player(player)->enchant_costs[0] == 2, "an offer remains available without lapis");
    const auto expected = static_cast<std::int32_t>(static_cast<std::uint32_t>(
        Rng::derive({0, h.engine->time(), player.hi, player.lo}).next()));
    h.tick({shift(3), offer, offer});
    const auto inv = h.engine->player(player).value();
    require(inv.xp_seed == expected && inv.xp_level == 29 && inv.enchant[1].count == 1,
            "the private pitch draw preserves the next seed and the one successful debit");
    std::vector<WorkstationEvent> applied;
    for (const auto& e : h.engine->events())
        if (const auto cue = workstation_data(e)) applied.push_back(*cue);
    require(applied.size() == 1 && applied.front().action == Cue::enchant, "only a paid offer carries pitch");
    h.sounds(Cue::enchant, 1, true, applied.front().pitch);
}

template<class Run>
void releases(Run run) {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Menus host(version, data);
        run(host);
    }
}

CIRCUIT_TEST("a disenchanted book keeps empty stored enchantments only in 1.21.4") { releases(grind_book); }
CIRCUIT_TEST("workstation users and reopened windows each keep their own cutter sound") { releases(shared_table); }
CIRCUIT_TEST("workstation sound and local event audiences use different distance origins") { releases(audience); }
CIRCUIT_TEST("workstation output takes share table feedback with nearby players") { releases(other_results); }
CIRCUIT_TEST("workstation enchanting feedback follows payment without advancing offer randomness") { releases(enchant_offer); }

} // namespace
} // namespace circuit::test::avatar
