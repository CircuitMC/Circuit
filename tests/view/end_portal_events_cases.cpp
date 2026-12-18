// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <array>

namespace circuit::test::avatar {
namespace {
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr protocol::WirePosition hit{2,0,1}, origin{3,0,3};

struct EndFrame : Host {
    net::ConnId viewer;
    std::size_t offset{};
    std::vector<int> kinds{packet("level_event"), packet("block_update"), packet("section_blocks_update"),
                           packet("container_set_slot"), packet("block_changed_ack")};
    const protocol::ContentTables& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
    server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release)};
    int portal = palette.wire(registry_block("end_portal"));
    int filled = palette.wire(registry_block("end_portal_frame", {{"eye","true"}, {"facing","south"}}));

    EndFrame(const char* version, int old = 0, bool global = true, bool missing = false)
        : Host(version, player_rules, nullptr, 0, true) {
        join();
        auto peer = network.connect(bundle.protocol);
        viewer = peer->id();
        network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(viewer, play("accept_teleportation").varint(1).take());
        tick();
        std::vector<CommandBody> setup;
        const auto add = [&](BlockPos p, const char* side, bool full = true) {
            setup.push_back(place(p, registry_block("end_portal_frame",
                                  {{"eye",full ? "true" : "false"},{"facing",side}})));
        };
        for (int i = 2; i <= 4; ++i) {
            add({i,0,1}, "south", i != 2);
            add({i,0,5}, "north");
            add({1,0,i}, "east");
            if (!(missing && i == 4)) add({5,0,i}, "west");
            if (old == 3) setup.push_back(place({3,0,i}, registry_block("end_portal")));
        }
        if (!global) setup.push_back(SetGameRule{"globalSoundEvents",0});
        setup.push_back(SetPlayerSlot{player,36,{items::ender_eye,3}});
        tick(std::move(setup));
        mine();
        other();
    }
    std::vector<Bytes> mine() { return selected(kinds); }
    std::vector<Bytes> other() { return selected(viewer, offset, kinds); }
    void insert() {
        input(play("use_item_on").varint(0).position(hit).varint(1).f32(0.5f).f32(1.f).f32(0.5f)
              .boolean(false).boolean(false).varint(42).take());
        tick();
    }
    Bytes section(bool skip) {
        // Decimal XZ labels, in the order delivered inside the single section.
        const auto xs = skip ? std::vector{43,21,42,24,23,44,22} : std::vector{43,32,21,42,24,34,23,44,33,22};
        protocol::Writer w;
        w.varint(packet("section_blocks_update")).i64(0).varint(static_cast<int>(xs.size()));
        for (const auto v : xs) {
            const auto local = ((v/10) << 8) | ((v%10) << 4);
            w.varlong((std::int64_t{v == 21 ? filled : portal} << 12) | local);
        }
        return w.take();
    }
};

CIRCUIT_TEST("End activation precedes predictions and one shared section including any destroyed and recreated cells") {
    for (auto version : releases) for (const int old : {0,3}) {
        EndFrame h(version, old);
        h.insert();
        const bool replace = old && h.bundle.protocol == 772;
        std::vector<Bytes> both{h.wire.level_event(1503,hit,0)};
        if (replace)
            for (int z = 2; z <= 4; ++z) both.push_back(h.wire.level_event(2001,{3,0,z},h.portal));
        both.push_back(h.wire.level_event(1038,origin,0,true));
        auto actor = both;
        actor.push_back(h.wire.block_update(hit,h.filled));
        actor.push_back(h.wire.block_update({2,1,1},0));
        const auto section = h.section(old && !replace);
        actor.push_back(section);
        both.push_back(section);
        actor.push_back(h.wire.container_slot(0,3,36,{h.item(items::ender_eye),2}));
        actor.push_back(h.wire.block_changed_ack(42));
        require(h.mine() == actor, "one eye payment and one receipt after the shared activation");
        require(h.other() == both, "observer has no private corrections, payment or receipt");
        h.tick();
        require(h.mine().empty() && h.other().empty(), "no repeat on a later tick");
    }
}

CIRCUIT_TEST("an incomplete End frame sends just the local insertion and the new rim state") {
    for (auto version : releases) {
        EndFrame h(version, 0, true, true);
        h.insert();
        const auto place = h.wire.level_event(1503,hit,0);
        const auto edge = h.wire.block_update(hit,h.filled);
        require(h.mine() == std::vector<Bytes>{place,edge,h.wire.block_update({2,1,1},0),edge,
                        h.wire.container_slot(0,3,36,{h.item(items::ender_eye),2}),h.wire.block_changed_ack(42)} &&
                h.other() == std::vector<Bytes>{place,edge}, "no global sound or interior section");
    }
}

CIRCUIT_TEST("End sounds use an open 64 block local radius and a personal global source outside watched columns") {
    struct Point {
        const char* text;
        Vec3 feet;
        bool global;
        bool click;
        bool activation;
        protocol::WirePosition at;
    };
    constexpr Point points[]{
        {"65.99 0 1.0",{65.99,0,1},false,true,true,origin},
        {"66.0 0 1.0",{66,0,1},false,false,true,origin},
        {"67.0 0 3.0",{67,0,3},false,false,false,origin},
        {"66.99 0 3.0",{66.99,0,3},false,false,true,origin},
        {"69.25 0 3.5",{69.25,0,3.5},true,false,true,{37,0,3}},
        {"-100.5 0 3.5",{-100.5,0,3.5},true,false,true,{-69,0,3}},
        {"3.5 100.25 3.5",{3.5,100.25,3.5},true,false,true,{3,68,3}},
        {"3.5 0.5 3.5",{3.5,0.5,3.5},true,true,true,origin},
    };
    for (auto version : releases) for (const auto& x : points) {
        EndFrame h(version,0,x.global);
        h.command(std::string("tp Bob ") + x.text);
        h.tick();
        h.network.receive(h.viewer, h.play("accept_teleportation").varint(2).take());
        h.tick();
        require(h.sessions.find(h.viewer)->position == x.feet, "actual observer position");
        h.other();
        h.insert();
        std::vector<Bytes> expected;
        if (x.click) expected.push_back(h.wire.level_event(1503,hit,0));
        if (x.activation) expected.push_back(h.wire.level_event(1038,x.at,0,x.global));
        require(h.selected(h.viewer,h.offset,{h.packet("level_event")}) == expected,
                "only applicable effects at this listener, with the exact global bit");
        require(h.selected({h.packet("level_event")}) == std::vector<Bytes>{
                    h.wire.level_event(1503,hit,0),h.wire.level_event(1038,origin,0,x.global)},
                "the closer listener still hears the original coordinate");
    }
}
} // namespace
} // namespace circuit::test::avatar
