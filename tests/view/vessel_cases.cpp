// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/banner_io.hpp"
#include <circuit/gameplay/player.hpp>
#include <cmath>
#include "../support/engine_under_test.hpp"
#include <circuit/contracts/vessel_use.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <algorithm>
#include <bit>
#include <span>

namespace circuit::test::avatar {
namespace {
constexpr BlockPos tap{0, 0, 2};

struct Basin : Host {
    net::ConnId peer{};
    std::size_t offset{};
    int seq{};
    std::vector<int> effects{packet("sound"), packet("level_particles")};

    explicit Basin(const char* release, const WorldDump* state = nullptr,
                   std::shared_ptr<const server::ServerData> data = {}, std::uint8_t mode = 0)
        : Host(release, portal_rules, state, mode, false, data, false, 2, false, engine_under_test()) {
        join();
        const auto observer = network.connect(bundle.protocol);
        peer = observer->id();
        network.admit({observer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(peer, play("accept_teleportation").varint(1).take());
        tick({SetGameRule{"randomTickSpeed", 0}});
    }
    ItemStack water() const {
        const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.protocol);
        return {items::potion, 1, 0, codec.with_potion({}, 0, {}).value()};
    }
    void equip(std::string_view name, ItemStack item, int fill = 0, std::uint8_t slot = hotbar_first, bool full = false) {
        const auto block = registry::find_block(bundle.schema.content_release, name).value();
        const std::array props{registry::Property{"level", std::to_string(fill)}};
        const auto raw = fill ? registry::state_of(block, props).value() : registry::block(block).default_state;
        std::vector<CommandBody> commands{place(tap, BlockState::registered(raw)),
                                          SetPlayerSlot{player, hotbar_first, {}}, SetPlayerSlot{player, offhand_slot, {}}};
        if (full) for (std::uint8_t i = 9; i < offhand_slot; ++i) commands.emplace_back(SetPlayerSlot{player, i, {items::stone, 64}});
        commands.emplace_back(SetPlayerSlot{player, slot, item});
        tick(std::move(commands));
        selected({});
        selected(peer, offset, {});
    }
    void click(bool off = false) {
        input(play("use_item_on").varint(off).position({tap.x, tap.y, tap.z}).varint(1)
              .f32(.5F).f32(1).f32(.5F).boolean(false).boolean(false).varint(++seq).take());
    }
    void sound(const Bytes& frame, VesselUse action) const {
        const auto expected = wire.vessel_sound(action, tap, 0);
        const auto n = expected.size() - 8;
        require(frame.size() == expected.size() && std::ranges::equal(std::span(frame).first(n), std::span(expected).first(n)),
                "the block sound has one session seed");
    }
};

CIRCUIT_TEST("cauldron sounds and mud splashes match both recorded wire formats") {
    using enum VesselUse;
    for (const auto version : {769, 772}) {
        server::Wire wire(version);
        const bool old = version == 769;
        const auto check = [&](VesselUse action, int holder, std::uint64_t seed) {
            const auto expected = protocol::Writer{}.varint(old ? 0x6f : 0x6e).varint(holder).varint(4)
                .i32(4).i32(-476).i32(20).f32(1).f32(1).i64(std::bit_cast<std::int64_t>(seed)).take();
            require(wire.vessel_sound(action, {0, -60, 2}, std::bit_cast<std::int64_t>(seed)) == expected,
                    "recorded one-based vessel sound and centered position");
        };
        check(fill_bottle, 185, old ? 0x8a0f02347b9aec9eULL : 0x082d9f71b33b0d26ULL);
        check(empty_bottle, 184, old ? 0x44bca6b413cf0109ULL : 0x7dd7a0482b3b76b5ULL);
        check(pour_water, 212, old ? 0xae63ce7f7b6c1983ULL : 0x7b6f5b4f1a25e33cULL);
        check(pour_lava, 215, old ? 0xc83c46f95f03684aULL : 0x36c8de6ca0c366d7ULL);
        check(pour_snow, 216, old ? 0x77882df0aaa11795ULL : 0x2015677f5f7118adULL);
        check(take_water, 218, old ? 0xd9fd10771da17eeeULL : 0xaa62a7da764c137bULL);
        check(take_lava, 221, old ? 0xfa524c080c523c8fULL : 0x0a5bab9a5a64f7ecULL);
        check(take_snow, 222, old ? 0xf0e4c1c2a2abdcb2ULL : 0xcd589e7217ebd90dULL);
        check(mud, old ? 607 : 620, old ? 0x774b6dc66035735bULL : 0x545f27eb3e1bc6ffULL);
        for (const auto action : {wash_dye, wash_banner, wash_box}) {
            bool rejected{};
            try { (void)wire.vessel_sound(action, {}, 0); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "washing has no sound");
        }
        const Vec3 at = old ? Vec3{.09609997119601621, -59, 2.007619917429384} : Vec3{.6997725589590265, -59, 2.5864002950885046};
        const auto expected = protocol::Writer{}.varint(old ? 0x2a : 0x29).boolean(false).boolean(false)
            .f64(at.x).f64(at.y).f64(at.z).f32(0).f32(0).f32(0).f32(1).i32(1).varint(old ? 66 : 67).take();
        require(wire.particles(server::Wire::Particle::splash, at, {}, 1, 1) == expected, "one normal splash");
    }
}

CIRCUIT_TEST("cauldron replies include the actor and publish each accepted action before its own correction") {
    using enum VesselUse;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Basin b(version);
        b.equip("water_cauldron", {items::glass_bottle, 3}, 3, offhand_slot);
        for (int n = 0; n < 4; ++n) b.click(true);
        b.tick();
        const auto events = of_kind(b.engine->events(), TraceKind::vessel_use);
        require(events.size() == 4 && b.engine->player(player)->slots[offhand_slot] == ItemStack{items::glass_bottle, 1},
                "the fourth click empties the third bottle");
        const auto frames = b.selected({b.packet("sound"), b.packet("block_update"), b.packet("block_changed_ack")});
        const auto others = b.selected(b.peer, b.offset, b.effects);
        require(others.size() == 4 && frames.size() >= 13 && frames.back() == b.wire.block_changed_ack(b.seq),
                "each click gets two corrections and the final sequence is acknowledged");
        for (int i = 0; i < 4; ++i) {
            const auto action = i < 3 ? fill_bottle : empty_bottle;
            require(vessel_use_data(events.at(i)) == VesselUseEvent{action, offhand_slot}, "same hand, current contents");
            b.sound(others.at(i), action);
            require(frames.at(3*i) == others.at(i) &&
                    protocol::open_packet(frames.at(3*i + 1))->id == b.packet("block_update") &&
                    protocol::open_packet(frames.at(3*i + 2))->id == b.packet("block_update"), "shared sound before private replies");
        }
        b.sessions.publish(*b.engine, b.out);
        b.out.flush();
        require(b.selected(b.effects).empty() && b.selected(b.peer, b.offset, b.effects).empty(), "same tick is silent");
        b.equip("water_cauldron", {items::red_shulker_box, 1}, 1);
        b.click();
        b.tick();
        require(b.engine->player(player)->slots[36].item == items::shulker_box && b.selected(b.effects).empty() &&
                b.selected(b.peer, b.offset, b.effects).empty(), "washing a box stays silent");
    }
}

CIRCUIT_TEST("cauldron overflow appears once before the sound and the private block reply") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Basin b(version);
        b.equip("water_cauldron", {items::glass_bottle, 2}, 1, hotbar_first, true);
        b.click();
        b.tick();
        const std::vector kinds{b.packet("add_entity"), b.packet("sound"), b.packet("block_update")};
        for (const auto& frames : {b.selected(kinds), b.selected(b.peer, b.offset, kinds)}) {
            const auto type = [](const auto& f) { return protocol::open_packet(f)->id; };
            require(frames.size() >= 3 && type(frames.front()) == b.packet("add_entity") &&
                    std::ranges::count(frames, b.packet("add_entity"), type) == 1 &&
                    type(frames.at(2)) == b.packet("block_update"), "one dropped bottle precedes the cauldron change");
            b.sound(frames.at(1), VesselUse::fill_bottle);
        }
    }
}

CIRCUIT_TEST("cauldron and mud sounds use exact feet while the five splashes use the receiver block center") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto check = [&](Vec3 feet, bool in_sound, bool in_splash) {
            WorldDump world;
            world.entity_namespace = ns;
            world.next_entity_id = 1;
            auto& inv = world.players.emplace_back();
            inv.player = {2, 6};
            auto& body = inv.avatar.emplace();
            body.position = feet;
            body.game_mode = 1;
            Basin b(version, &world);
            b.equip("dirt", b.water());
            b.click();
            b.tick();
            const auto actor = b.selected(b.effects);
            const auto observer = b.selected(b.peer, b.offset, b.effects);
            require(actor.size() == 7, "first sound, five single splashes, final sound");
            b.sound(actor.front(), VesselUse::mud);
            b.sound(actor.back(), VesselUse::empty_bottle);
            std::vector<Bytes> expected;
            if (in_sound) expected.push_back(actor.front());
            for (int i = 1; i <= 5; ++i) {
                auto fields = protocol::open_packet(actor.at(i))->fields;
                require(!fields.boolean().value() && !fields.boolean().value(), "normal distance and visibility");
                const Vec3 pos{fields.f64().value(), fields.f64().value(), fields.f64().value()};
                require(pos.x >= 0 && pos.x < 1 && pos.y == 1 && pos.z >= 2 && pos.z < 3 &&
                        actor.at(i) == b.wire.particles(server::Wire::Particle::splash, pos, {}, 1, 1), "one splash above the soil");
                if (in_splash) expected.push_back(actor.at(i));
            }
            if (in_sound) expected.push_back(actor.back());
            require(observer == expected, "both clients see the same selected points and seeds");
        };
        check({16.499, .5, 2.5}, true, true);
        check({16.5, .5, 2.5}, false, true);
        check({.5, 32.999, 2.5}, false, true);
        check({.5, 33, 2.5}, false, false);
    }
}

CIRCUIT_TEST("cauldron washing preserves custom components and uses the loaded dyeable tag and banner registry") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        data->recipe_book.reset();
        const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.protocol);
        {
            const auto patch = data->game->enchanted({{"minecraft:frost_walker",1}});
            require(patch.has_value(), "Frost Walker is registered");
            Basin ice(version, nullptr, data);
            const BlockPos edge{2,-1,2}, outside{3,-1,0}, covered{1,-1,2};
            ice.tick({place(edge, blocks::water_source()), place(outside, blocks::water_source()),
                      place(covered, blocks::water_source()), place(covered.relative(Direction::up), blocks::stone()),
                      SetPlayerSlot{player, 8, {items::diamond_boots, 1, 0, *patch}},
                      PlayerMove{player, spawn, 0, 0, true, false}});
            const auto frozen = [&](BlockPos at) {
                const auto raw = ice.engine->block(DimensionId::overworld, at);
                if (!raw || !raw->is(BlockType::other)) return false;
                const auto key = registry::block_of(raw->registry_state());
                return key && registry::game_name(*key) == "frosted_ice";
            };
            require(frozen(edge) && !frozen(outside) && !frozen(covered),
                    "open water inside the equipped disk, strict boundary, cover");
            ice.tick({place(edge, blocks::water_source())});
            require(!frozen(edge), "stationary boots do not freeze a replacement");
            ice.tick({PlayerMove{player, {1.5,0.,.5}, 0, 0, true, false}});
            require(frozen(edge) && frozen(outside) && !frozen(covered), "new foot cell reapplies the disk");
        }
        {
            const auto patch = data->game->enchanted({{"minecraft:soul_speed",3}});
            require(patch.has_value(), "Soul Speed is registered");
            Basin runner(version, nullptr, data);
            const auto surface = registry::find_block(bundle.schema.content_release, "soul_soil").value();
            runner.tick({place({1,-1,0}, BlockState::registered(registry::block(surface).default_state)),
                         SetPlayerSlot{player, 8, {items::diamond_boots, 1, 0, *patch}},
                         PlayerMove{player, {1.5,0.,.5}, 0, 0, true, false}});
            auto active = [&] { return runner.engine->player(player)->avatar->footsteps.traction; };
            require(active(), "crossing onto soul soil");
            const auto mobility = [&](double speed, double efficiency) {
                const auto value = gameplay::player::attributes(*runner.engine->player(player), data->game.get());
                const auto level = [&](gameplay::attributes::Attribute attr) {
                    return gameplay::attributes::value(value[static_cast<std::size_t>(attr)]);
                };
                require(std::abs(level(gameplay::attributes::Attribute::movement_speed) - speed) < 1.e-7 &&
                        level(gameplay::attributes::Attribute::movement_efficiency) == efficiency,
                        "Soul Speed modifiers follow equipment and terrain");
            };
            mobility(.1615, 1);
            runner.tick({PlayerMove{player, {2.5,1.,.5}, 0, 0, false, false}});
            require(active(), "speed persists through the jump");
            mobility(.1615, 1);
            runner.tick({PlayerMove{player, {3.5,0.,.5}, 0, 0, true, false}});
            require(!active(), "normal ground ends the boost");
            mobility(.1, 0);
        }
        const auto plain = named(items::red_banner, 1, "family", 0, bundle.protocol);
        auto one = plain;
        one.components = codec.with_banner_layer(plain.components, 0, 0, data->components).value();
        auto two = one;
        two.components = codec.with_banner_layer(one.components, 38, 15, data->components).value();
        const auto clean = data->game->place_banner({});
        require(clean.has_value(), "plain banner saves");
        const auto tag = server::banners::data(*clean, bundle.protocol);
        require(tag && tag->keys().size() == (bundle.protocol == 772 ? 1U : 0U) &&
                bool(tag->find("components")) == (bundle.protocol == 772), "blank banner update per release");
        {
            Basin banner(version, nullptr, data);
            banner.tick({place(tap, blocks::stone()), SetPlayerSlot{player, hotbar_first, two}});
            banner.click();
            banner.tick();
            const auto target = tap.relative(Direction::up);
            const auto placed = banner.engine->block_entity(DimensionId::overworld, target);
            require(placed && *placed && !(**placed).saved.empty() &&
                    banner.engine->player(player)->slots[hotbar_first].empty(), "named patterned banner placed");
            const auto& saved = (**placed).saved;
            const auto block = server::banners::data(saved, bundle.protocol, target);
            require(block && block->find("CustomName") && block->find("patterns") &&
                    block->find("patterns")->items().size() == 2 &&
                    data->game->collect_banner(saved) == two.components, "banner name and patterns survive the round trip");
            const auto label = data->game->banner_label(saved);
            require(!label.empty() && std::ranges::equal(label.bytes(), plain.components.added().front().value),
                    "map pin uses release-neutral network text");
            banner.tick({place(tap, blocks::air())});
            require(banner.engine->block(DimensionId::overworld, target)->is_air(), "loss of support breaks the banner");
        }
        for (const bool creative : {false, true}) {
            Basin b(version, nullptr, data, creative ? 1 : 0);
            const auto check = [&](VesselUse action, std::uint8_t slot = hotbar_first) {
                const auto events = of_kind(b.engine->events(), TraceKind::vessel_use);
                require(events.size() == 1 && vessel_use_data(events.front()) == VesselUseEvent{action, slot} &&
                        b.selected(b.effects).empty() && b.selected(b.peer, b.offset, b.effects).empty(),
                        "one successful wash without sound or particles");
            };
            for (const auto item : {items::leather_helmet, items::leather_horse_armor, items::wolf_armor}) {
                const auto clear = named(item, 1, "washable", 0, bundle.protocol);
                auto colored = clear;
                colored.components = codec.with_dyed_color(clear.components, 0x112233, data->components).value();
                b.equip("water_cauldron", colored, 2, offhand_slot);
                b.click(true);
                b.tick();
                check(VesselUse::wash_dye, offhand_slot);
                require(b.engine->player(player)->slots[offhand_slot] == clear, "dye is removed in place in both modes");
                b.click(true);
                b.tick();
                require(of_kind(b.engine->events(), TraceKind::vessel_use).empty(), "no charge for an undyed garment");
            }
            ItemStack chain{items::chainmail_chestplate, 1};
            chain.components = codec.with_dyed_color({}, 0x112233, data->components).value();
            b.equip("water_cauldron", chain, 1);
            b.click();
            b.tick();
            require(of_kind(b.engine->events(), TraceKind::vessel_use).empty() && b.engine->player(player)->slots[36] == chain,
                    "an arbitrary dyed component does not make an item washable");
            b.equip("water_cauldron", two, 2);
            b.click();
            b.tick();
            check(VesselUse::wash_banner);
            const int returned = creative ? 37 : 36;
            require(b.engine->player(player)->slots[returned] == one, "one layer comes off");
            b.click();
            b.tick();
            check(VesselUse::wash_banner);
            auto pair = one;
            pair.count = 2;
            require(b.engine->player(player)->slots[returned] == (creative ? pair : plain) &&
                    (!creative || b.engine->player(player)->slots[36] == two),
                    "survival clears the last layer, creative returns another copy");
        }
    }
}

CIRCUIT_TEST("cauldron pouring checks the water base and custom effects independently of color or display suffix") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        data->recipe_book.reset();
        const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto type = codec.type_id("potion_contents").value();
        Basin b(version, nullptr, data);
        for (const bool base : {false, true}) for (const bool effect : {false, true}) {
            protocol::Writer contents;
            contents.boolean(base);
            if (base) contents.varint(0);
            contents.boolean(true).i32(0x112233).varint(effect ? 1 : 0);
            if (effect) contents.varint(0).varint(0).varint(60).boolean(false).boolean(false).boolean(false).boolean(false);
            contents.boolean(true).string("other");
            const auto patch = ComponentPatch::make(bundle.protocol, {{type, contents.take()}}, {}, {});
            require(codec.potion_contents_of(patch).has_value(), "valid potion contents");
            const ItemStack stack{items::potion, 1, 0, patch};
            for (const auto source : {"cauldron", "coarse_dirt"}) {
                b.equip(source, stack);
                b.click();
                b.tick();
                const bool usable = base && !effect;
                require(of_kind(b.engine->events(), TraceKind::vessel_use).size() == std::size_t(usable) &&
                        b.engine->player(player)->slots[36] == (usable ? ItemStack{items::glass_bottle, 1} : stack),
                        "only a water base without extra effects is consumed");
            }
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
