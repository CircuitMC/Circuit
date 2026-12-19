// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/contracts/container_use.hpp>
#include <algorithm>
#include <bit>
#include <span>

namespace circuit::test::avatar {
namespace {
constexpr BlockPos source{0, 0, 2};

struct Harvest : Host {
    net::ConnId peer{};
    std::size_t offset{};
    int seq{};

    explicit Harvest(const char* release, const WorldDump* state = nullptr)
        : Host(release, portal_rules, state, 0, false, {}, false, 2, false, engine_under_test()) {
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
    void equip(BlockState block, ItemStack stack, std::uint8_t slot = hotbar_first, bool full = false) {
        std::vector<CommandBody> commands{place(source, block), SetPlayerSlot{player, hotbar_first, {}},
                                          SetPlayerSlot{player, offhand_slot, {}}};
        if (full) for (std::uint8_t i = 9; i < offhand_slot; ++i) commands.emplace_back(SetPlayerSlot{player, i, {items::stone, 64}});
        commands.emplace_back(SetPlayerSlot{player, slot, stack});
        tick(std::move(commands));
        selected({});
        selected(peer, offset, {});
    }
    void direct(bool off = false) {
        input(play("use_item").varint(off).varint(++seq).f32(0).f32(21).take());
    }
    void click(bool off = false) {
        input(play("use_item_on").varint(off).position({source.x, source.y, source.z}).varint(1)
              .f32(.5F).f32(1).f32(.5F).boolean(false).boolean(false).varint(++seq).take());
    }
    void heard(const Bytes& frame, ContainerUse action, Vec3 at = spawn, float pitch = 1) const {
        const auto expected = wire.container_sound(action, at, pitch, 0);
        const auto n = expected.size() - 8;
        require(frame.size() == expected.size() && std::ranges::equal(std::span(frame).first(n), std::span(expected).first(n)),
                "the observer hears the recorded action at its origin");
    }
    BlockState hive() const {
        const auto block = registry::find_block(bundle.schema.content_release, "beehive").value();
        const std::array props{registry::Property{"facing", "south"}, registry::Property{"honey_level", "5"}};
        return BlockState::registered(registry::state_of(block, props).value());
    }
};

CIRCUIT_TEST("source and hive sound holders, categories and positions match both official sessions") {
    using enum ContainerUse;
    for (const auto version : {769, 772}) {
        server::Wire wire(version);
        const bool old = version == 769;
        const auto check = [&](ContainerUse action, int holder, int category, std::uint64_t seed) {
            const auto at = action <= take_snow ? Vec3{.5, -60, .5} :
                            action == evaporate ? Vec3{.5, 97.5, 2.5} : Vec3{.5, -58.5, 2.5};
            const auto pitch = action == place_snow ? .8f :
                               action == evaporate ? std::bit_cast<float>(old ? 0x404f12cdU : 0x40296d10U) : 1.f;
            const auto expected = protocol::Writer{}.varint(old ? 0x6f : 0x6e).varint(holder).varint(category)
                .i32(4).i32(action <= take_snow ? -480 : action == evaporate ? 780 : -468)
                .i32(action <= take_snow ? 4 : 20).f32(action == evaporate ? .5f : 1.f).f32(pitch)
                .i64(std::bit_cast<std::int64_t>(seed)).take();
            require(wire.container_sound(action, at, pitch, std::bit_cast<std::int64_t>(seed)) == expected,
                    "recorded sound bytes");
        };
        check(bottle_water, 185, 6, old ? 0x3e1fd52e4b390b6bULL : 0x7b62259d1e14f6dbULL);
        check(bottle_honey, 185, 4, old ? 0x14d24d6a0a279581ULL : 0xa77f1b7635bb611dULL);
        check(shear_hive, 154, 4, old ? 0x62002e6c05dd9a35ULL : 0x27c2c64df77e54c3ULL);
        check(take_water, 218, 7, old ? 0x6710e8363aff2023ULL : 0x05016c390e3565b3ULL);
        check(take_lava, 221, 7, old ? 0xfaeb76c87e28e18fULL : 0x272c2baf8daccd8aULL);
        check(take_snow, 222, 7, old ? 0x800b8feba24dcd9cULL : 0x38d5ead93edde3d5ULL);
        check(pour_water, 212, 4, old ? 0xf5167b8c334f9bcbULL : 0x425d6b2f5510f59aULL);
        check(pour_lava, 215, 4, old ? 0xa390b3182e54d57bULL : 0xec0bf2a02cccde11ULL);
        check(place_snow, 216, 4, old ? 0x5c2b24aa7a4ebc88ULL : 0x5ffcd38b648b91f5ULL);
        check(evaporate, old ? 541 : 554, 4, old ? 0x77317037cf412ef9ULL : 0x50a9ff96e81beb14ULL);
    }
}

CIRCUIT_TEST("source and hive water bottles send one typed menu per glass and sound only to the listener") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool off : {false, true}) {
        Harvest b(version);
        b.equip(blocks::water_source(), {items::glass_bottle, 3}, off ? offhand_slot : hotbar_first);
        for (int n = 0; n < 3; ++n) b.direct(off);
        b.tick();
        const auto frames = b.selected({b.packet("sound"), b.packet("block_update"), b.packet("container_set_content"),
                                        b.packet("block_changed_ack")});
        const auto others = b.selected(b.peer, b.offset, {b.packet("sound"), b.packet("block_update")});
        require(frames.size() == 4 && frames.back() == b.wire.block_changed_ack(b.seq) && others.size() == 3,
                "only three private menus, three public sounds and one private acknowledgement");
        std::vector<server::WireStack> slots(player_slots);
        const auto slot = off ? offhand_slot : hotbar_first;
        const auto water = server::WireStack{b.item(items::potion), 1, 0, b.water().components};
        for (int i = 0; i < 3; ++i) {
            b.heard(others.at(i), ContainerUse::bottle_water);
            auto window = protocol::open_packet(frames.at(i)).value();
            require(window.id == b.packet("container_set_content") && window.fields.varint() == 0, "player menu");
            slots[slot] = i == 2 ? water : server::WireStack{b.item(items::glass_bottle), 2 - i};
            if (i < 2) slots[hotbar_first + !off + i] = water;
            require(frames.at(i) == b.wire.container_content(0, window.fields.varint().value(), slots, {}),
                    "every intermediate bottle has the complete water components");
        }
        b.sessions.publish(*b.engine, b.out);
        b.out.flush();
        require(b.selected({b.packet("container_set_content")}).empty() &&
                b.selected(b.peer, b.offset, {b.packet("sound")}).empty(), "publishing the same tick again is silent");
    }
}

CIRCUIT_TEST("source and hive bucket pickup sends a snow break before sound and a menu before the block") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool snow : {false, true}) {
        Harvest b(version);
        const auto block = registry::find_block(b.bundle.schema.content_release, "powder_snow").value();
        b.equip(snow ? BlockState::registered(registry::block(block).default_state) : blocks::water_source(), {items::bucket, 1});
        b.direct();
        b.tick();
        const std::vector kinds{b.packet("level_event"), b.packet("block_update"), b.packet("container_set_content"),
                                b.packet("sound"), b.packet("block_changed_ack")};
        const auto self = b.selected(kinds);
        const auto peer = b.selected(b.peer, b.offset, kinds);
        const auto empty = b.wire.block_update({source.x, source.y, source.z}, 0);
        const std::size_t i = snow;
        require(self.size() == i + 3 && peer.size() == i + 2 && self[i + 1] == empty && peer[i + 1] == empty &&
                protocol::open_packet(self[i])->id == b.packet("container_set_content") && self.back() == b.wire.block_changed_ack(b.seq),
                "the changed source follows the private menu and the listener sound");
        b.heard(peer[i], snow ? ContainerUse::take_snow : ContainerUse::take_water);
        if (snow)
            require(self[0] == peer[0] && self[0] == b.wire.level_event(2001, {0, 0, 2}, b.bundle.protocol == 769 ? 23331 : 23378),
                    "both receive the previous powder snow state first");
    }
}

CIRCUIT_TEST("source and hive bundles precede the owner's inventory or broken tool status") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool shear : {false, true}) {
        Harvest b(version);
        if (shear) {
            b.equip(b.hive(), {items::shears, 1, 237}, offhand_slot);
            b.click(true);
        } else {
            b.equip(blocks::water_source(), {items::glass_bottle, 2}, offhand_slot, true);
            b.direct(true);
        }
        b.tick();
        const std::vector kinds{b.packet("add_entity"), b.packet("sound"), b.packet("entity_event"),
                                b.packet("block_update"), b.packet("container_set_content")};
        const auto owner = b.selected(kinds);
        const auto peer = b.selected(b.peer, b.offset, kinds);
        const auto type = [](const Bytes& f) { return protocol::open_packet(f)->id; };
        require(owner.size() >= 2 && peer.size() >= 2 && type(owner[0]) == b.packet("add_entity") &&
                type(peer[1]) == b.packet("add_entity") && std::ranges::count(peer, b.packet("add_entity"), type) == 1 &&
                std::ranges::count(owner, b.packet("sound"), type) == 0, "one visible bundle, no owner echo");
        b.heard(peer[0], shear ? ContainerUse::shear_hive : ContainerUse::bottle_water);
        if (shear)
            require(type(owner[1]) == b.packet("entity_event") && owner[1].back() == std::byte{48} && peer.at(2) == owner[1] &&
                    std::ranges::count(owner, b.packet("entity_event"), type) == 1, "one offhand break after honeycomb");
        else
            require(type(owner[1]) == b.packet("container_set_content") && b.engine->player(player)->slots[offhand_slot].count == 1,
                    "the dropped potion precedes the private menu");
    }
}
} // namespace
} // namespace circuit::test::avatar
