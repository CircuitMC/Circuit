// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/sound_seed.hpp"
#include "avatar_fixture.hpp"
#include "../../src/view/ignition.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <bit>
#include <map>

namespace circuit::test::avatar {
namespace {
constexpr auto releases = std::array{"java-1.21.4", "java-1.21.8"};

struct Frame : Host {
    net::ConnId viewer;
    std::size_t offset{};
    bool south, split;
    const protocol::ContentTables& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
    server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release)};
    std::vector<int> kinds{packet("block_update"), packet("section_blocks_update"), packet("level_event"),
                           packet("sound"), packet("entity_event"), packet("container_set_slot"),
                           packet("set_equipment"), packet("block_changed_ack")};

    Frame(const char* version, bool z, bool across, ItemStack stack, bool missing = false,
          view::ChunkProjection camera = view::ChunkProjection::current)
        : Host(version, player_rules, nullptr, 0, false, {}, false, 2, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), camera), south(z), split(across) {
        join();
        auto peer = network.connect(bundle.protocol);
        viewer = peer->id();
        network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(viewer, play("accept_teleportation").varint(1).take());
        tick();
        std::vector<CommandBody> create;
        for (int i : {0, 1}) for (int j : {-1, 3}) create.push_back(place(at(i, j), blocks::obsidian()));
        for (int i : {-1, 2}) for (int j : {0, 1, 2})
            if (!missing || i != 2 || j != 1) create.push_back(place(at(i, j), blocks::obsidian()));
        create.push_back(SetPlayerSlot{player, 36, stack});
        tick(std::move(create));
        mine();
        other();
    }

    BlockPos at(int u, int v) const {
        const int plane = (split ? -1 : 1) + u;
        return south ? BlockPos{3, 1 + v, plane} : BlockPos{plane, 1 + v, 3};
    }
    int state() const { return (bundle.protocol == 769 ? 6033 : 6043) + south; }
    void click(BlockPos p, int face, int seq, int hand = 0) {
        input(play("use_item_on").varint(hand).position({p.x,p.y,p.z}).varint(face)
                  .f32(face == 5 ? 1.f : 0.5f).f32(face == 1 ? 1.f : 0.5f).f32(face == 3 ? 1.f : 0.5f)
                  .boolean(false).boolean(false).varint(seq).take());
    }
    std::vector<Bytes> mine() { return selected(kinds); }
    std::vector<Bytes> other() { return selected(viewer, offset, kinds); }
    Bytes single(BlockPos p, int id) { return wire.block_update({p.x, p.y, p.z}, id); }
    Bytes sound(bool charge, BlockPos at, std::uint64_t seed = 0) {
        const auto kind = charge ? SoundEvent::fire_charge_use : SoundEvent::flint_and_steel_use;
        const auto& events = engine->events();
        const auto marker = std::ranges::find_if(events, [&](const auto& e) {
            return e.kind == TraceKind::sound_played && e.pos == at && (e.a & 255) == static_cast<unsigned>(kind);
        });
        require(marker != events.end(), "the rule recorded the actual item's sound");
        return wire.sound(kind, at, std::bit_cast<float>(static_cast<std::uint32_t>(marker->a >> 32)), seed);
    }
    std::vector<Bytes> grouped(std::optional<BlockPos> broken = {}) {
        // Independently predicted vectors at both sides of the column seam.
        // Index u*3+v selects a portal cell, index 6 is the removed frame.
        std::array<int,7> order{2,5,3,0,1,4,6};
        if (split) order = broken ? std::array{1,2,6,0,3,4,5} : std::array{1,2,6,0,4,3,5};
        if (south) order = split ? std::array{1,6,0,2,3,5,4} : std::array{4,6,0,1,2,3,5};
        std::map<ChunkPos, std::vector<std::pair<BlockPos,int>>> packets;
        for (int index : order) {
            if (index == 6 && !broken) continue;
            const auto p = index == 6 ? *broken : at(index/3,index%3);
            packets[chunk_of(p)].emplace_back(p,broken ? 0 : state());
        }
        std::vector<Bytes> result;
        for (const auto& [column, cells] : packets) {
            if (cells.size() == 1) {
                result.push_back(single(cells.begin()->first, cells.begin()->second));
                continue;
            }
            const auto packed = ((std::uint64_t(column.x) & 0x3fffff) << 42) |
                                ((std::uint64_t(column.z) & 0x3fffff) << 20);
            protocol::Writer packet;
            packet.varint(this->packet("section_blocks_update")).i64(std::bit_cast<std::int64_t>(packed))
                  .varint(static_cast<int>(cells.size()));
            for (const auto& [p, id] : cells) {
                const auto offset = ((p.x & 15) << 8) | ((p.z & 15) << 4) | (p.y & 15);
                packet.varlong((std::int64_t(id) << 12) | offset);
            }
            result.push_back(packet.take());
        }
        return result;
    }
};
} // namespace

CIRCUIT_TEST("flint and fire charges precede the initial personal corrections and the shared portal sections") {
    for (auto version : releases) for (bool z : {false,true}) for (bool split : {false,true})
    for (bool charge : {false,true}) for (bool last : {false,true}) {
        const auto tool = charge ? items::fire_charge : items::flint_and_steel;
        Frame h(version,z,split,{tool, static_cast<std::uint8_t>(charge && !last ? 3 : 1),
                                 static_cast<std::uint16_t>(!charge && last ? 63 : 0)});
        const auto hit = h.at(-1,1);
        h.click(hit, z ? 3 : 5, 7);
        h.tick();
        const auto target = h.at(0,1);
        require(h.palette.wire(h.engine->block(level,target).value()) == h.state(), "unsupported side ignites a complete frame");
        const auto use = h.sound(charge, target);
        std::vector<Bytes> actor, observer{use};
        if (charge) actor.push_back(use);
        const auto number = h.sessions.find(h.id)->number;
        if (!charge && last) {
            actor.push_back(h.wire.entity_event(number, 47));
            observer.push_back(actor.back());
        }
        actor.push_back(h.single(hit, h.palette.wire(blocks::obsidian())));
        actor.push_back(h.single(target, h.state()));
        for (const auto& packet : h.grouped()) {
            actor.push_back(packet);
            observer.push_back(packet);
        }
        server::WireStack after{};
        if (!last) {
            after = charge ? server::WireStack{h.item(tool), 2} : server::WireStack{h.item(tool), 1, 1};
        }
        actor.push_back(h.wire.container_slot(0,3,36,after));
        actor.push_back(h.wire.block_changed_ack(7));
        const std::vector<std::pair<std::uint8_t,server::WireStack>> hand{{0,after}};
        observer.push_back(h.wire.set_equipment(number,hand));
        require(h.mine() == actor, "actor sound or break, private corrections, shared sections, slot and receipt");
        require(h.other() == observer, "observer sound, optional break, shared sections, then equipment");
        h.sessions.publish(*h.engine,h.out);
        h.out.flush();
        require(h.mine().empty() && h.other().empty(), "no repeat on an idle turn");
    }
}

CIRCUIT_TEST("the six destruction effects carry the old portal state and precede all cleared sections") {
    for (auto version : releases) for (bool z : {false,true}) for (bool split : {false,true}) {
        Frame h(version,z,split,{items::fire_charge,1});
        h.click(h.at(0,-1),1,8);
        h.tick();
        h.mine(); h.other();
        const auto top = h.at(0,3);
        h.tick({place(top,blocks::air())});
        std::vector<Bytes> expected;
        for (auto index : {2,5,4,1,0,3}) {
            const auto p = h.at(index / 3,index % 3);
            require(h.engine->block(level,p)->is_air(), "removed plane now contains air");
            expected.push_back(h.wire.level_event(2001,{p.x,p.y,p.z},h.state()));
        }
        const auto sections = h.grouped(top);
        expected.insert(expected.end(),sections.begin(),sections.end());
        require(h.mine() == expected && h.other() == expected, "all effects precede the grouped air cells for each connection");
    }
}

CIRCUIT_TEST("a missing post with a suspended side emits neither sound nor gear or portal change") {
    for (auto version : releases) for (bool z : {false,true}) {
        Frame h(version,z,false,{items::flint_and_steel,1,63},true);
        const auto left = h.at(-1,1), inside = h.at(0,1);
        h.click(left,z ? 3 : 5,3);
        h.tick();
        require(h.mine() == std::vector<Bytes>{h.single(left,h.palette.wire(blocks::obsidian())),
                h.single(inside,0),h.wire.block_changed_ack(3)} && h.other().empty(),
                "failed attempt has only the private pair and receipt");
    }
}


CIRCUIT_TEST("destruction data maps the previous registered state and rejects truncated or invisible states") {
    for (auto version : releases) {
        Frame h(version,false,false,{items::fire_charge,1});
        const auto id = gameplay::registry::find_block(h.bundle.schema.content_release, "nether_portal").value();
        for (bool z : {false,true}) {
            const auto portal = gameplay::registry::state_of(id, std::array{gameplay::registry::Property{"axis",z?"z":"x"}}).value();
            const auto raw = BlockState::registered(portal).raw();
            const auto data = h.state() + z;
            require(view::ignition::destroyed(h.palette,raw) == data && std::uint64_t(data) != raw, "stored state is not a wire ID");
        }
        require(view::ignition::destroyed(h.palette,blocks::obsidian().raw()) == (h.bundle.protocol == 769 ? 2397 : 2400),
                "modeled states also use the release palette");
        for (std::uint64_t bad : std::array<std::uint64_t,3>{0,UINT32_MAX,std::uint64_t{1} << 32 | blocks::obsidian().raw()}) {
            bool refused = false;
            try { (void)view::ignition::destroyed(h.palette,bad); }
            catch (const std::logic_error&) { refused = true; }
            require(refused, "an invalid trace cannot become an air effect or a truncated state");
        }
    }
}

CIRCUIT_TEST("separate charge actions preserve each sound and correction pair before the shared changes") {
    for (auto version : releases) {
        Frame h(version,false,false,{items::fire_charge,3},true);
        const BlockPos p{1,-1,1},q{2,-1,1};
        h.click(p,1,71);
        h.click(q,1,72);
        h.tick();
        const auto a = p.relative(Direction::up), b = q.relative(Direction::up);
        const auto fire = h.bundle.protocol == 769 ? 2434 : 2437;
        const auto sa = h.sound(true,a), sb = h.sound(true,b,server::scatter(1));
        const auto left = h.single(a,fire), right = h.single(b,fire);
        const server::WireStack after{h.item(items::fire_charge),1};
        const std::vector<std::pair<std::uint8_t,server::WireStack>> hand{{0,after}};
        require(h.mine() == std::vector<Bytes>{sa,h.single(p,1),left,sb,h.single(q,1),right,left,right,
              h.wire.container_slot(0,3,36,after),h.wire.block_changed_ack(72)}, "each sound belongs to one command");
        require(h.other() == std::vector<Bytes>{sa,sb,left,right,h.wire.set_equipment(h.sessions.find(h.id)->number,hand)},
                "same-section neighbors belonging to two commands do not acquire a combined packet");
    }
}

CIRCUIT_TEST("removing the support of ordinary fire groups only that pair in the section") {
    for (auto version : releases) {
        Frame h(version,false,false,{items::fire_charge,1},true);
        const auto base = h.at(0,-1), above = h.at(0,0);
        h.click(base,1,71);
        h.tick();
        h.mine();
        h.other();
        require(h.palette.wire(*h.engine->block(level,above)) == (h.bundle.protocol == 769 ? 2434 : 2437),
                "the incomplete frame carries ordinary fire");
        const BlockPos separate{4,1,3};
        h.tick({place(base,blocks::air()),place(separate,blocks::stone())});
        protocol::Writer packet;
        packet.varint(h.packet("section_blocks_update")).i64(0).varint(2).varlong(0x131).varlong(0x130);
        const std::vector<Bytes> expected{h.single(separate,1),packet.take()};
        require(h.mine() == expected && h.other() == expected,"the other root stays independent of fire and its support");
    }
}

CIRCUIT_TEST("a later replacement of a portal cell stays out of the earlier destruction section") {
    for (auto version : releases) {
        Frame h(version,false,false,{items::fire_charge,1});
        h.click(h.at(0,-1),1,21);
        h.tick();
        h.mine();
        h.other();
        const auto top = h.at(0,3), replacement = h.at(0,0);
        h.tick({place(top,blocks::air()),place(replacement,blocks::stone())});
        auto expected = std::vector<Bytes>{};
        for (auto index : {2,5,4,1,0,3}) {
            const auto p = h.at(index / 3,index % 3);
            expected.push_back(h.wire.level_event(2001,{p.x,p.y,p.z},h.state()));
        }
        expected.push_back(h.single(replacement,1));
        protocol::Writer packet;
        packet.varint(h.packet("section_blocks_update")).i64(0).varint(6);
        for (auto local : {0x133,0x233,0x231,0x132,0x232,0x134}) packet.varlong(local);
        expected.push_back(packet.take());
        require(h.mine() == expected && h.other() == expected,"destruction is at the old state and only untouched cells share its packet");
    }
}

CIRCUIT_TEST("the active hand supplies the broken tool status and leaves the decoy in the other hand untouched") {
    for (auto version : releases) for (bool missing : {false,true})
    for (const auto& stack : {ItemStack{items::flint_and_steel,1,63}, ItemStack{items::flint_and_steel,1,62},
                             ItemStack{items::fire_charge,1}}) {
        const bool charge = stack.item == items::fire_charge;
        const bool broken = !charge && stack.damage == 63;
        const auto decoy = charge ? ItemStack{items::flint_and_steel,1,63} : ItemStack{items::fire_charge,3};
        Frame h(version,false,false,decoy,missing);
        h.tick({SetPlayerSlot{player,45,stack}});
        h.mine();
        h.other();
        const auto base = h.at(0,-1), target = h.at(0,0);
        h.click(base,1,12,1);
        h.tick();
        const auto use = h.sound(charge,target);
        const auto number = h.sessions.find(h.id)->number;
        const auto inventory = h.engine->player(player).value();
        require(inventory.slots[36] == decoy, "only the offhand was used");
        std::vector<Bytes> owner, follower{use};
        if (charge) owner.push_back(use);
        if (broken) {
            owner.push_back(h.wire.entity_event(number,48));
            follower.push_back(owner.back());
        }
        const auto state = missing ? (h.bundle.protocol == 769 ? 2434 : 2437) : h.state();
        owner.push_back(h.single(base,h.palette.wire(blocks::obsidian())));
        owner.push_back(h.single(target,state));
        auto group = missing ? std::vector<Bytes>{h.single(target,state)} : h.grouped();
        for (const auto& packet : group) {
            owner.push_back(packet);
            follower.push_back(packet);
        }
        server::WireStack after{};
        if (!charge && !broken) after = {h.item(stack.item),1,63};
        owner.push_back(h.wire.container_slot(0,4,45,after));
        owner.push_back(h.wire.block_changed_ack(12));
        const std::vector<std::pair<std::uint8_t,server::WireStack>> hands{{1,after}};
        follower.push_back(h.wire.set_equipment(number,hands));
        require(h.mine()==owner && h.other()==follower,
                "the last flint sends 48 to both peers before changes, a charge and an intact tool never do");
    }
}

CIRCUIT_TEST("two users igniting adjacent cells in one tick keep their own break status and correction order") {
    for (auto version : releases) {
        Frame h(version,false,false,{items::flint_and_steel,1,63},true);
        h.tick({SetPlayerSlot{{2,6},45,{items::flint_and_steel,1,63}}});
        h.mine();
        h.other();
        const BlockPos p{1,-1,1}, q{2,-1,1};
        h.click(p,1,91);
        h.network.receive(h.viewer,h.play("use_item_on").varint(1).position({q.x,q.y,q.z}).varint(1)
                          .f32(.5f).f32(1.f).f32(.5f).boolean(false).boolean(false).varint(7).take());
        h.tick();
        const auto left = p.relative(Direction::up), right = q.relative(Direction::up);
        const auto fire = h.bundle.protocol == 769 ? 2434 : 2437;
        const auto a = h.wire.entity_event(h.sessions.find(h.id)->number,47);
        const auto b = h.wire.entity_event(h.sessions.find(h.viewer)->number,48);
        h.kinds = {h.packet("block_update"),h.packet("section_blocks_update"),h.packet("sound"),
                   h.packet("entity_event"),h.packet("block_changed_ack")};
        const auto l = h.single(left,fire), r = h.single(right,fire);
        require(h.mine() == std::vector<Bytes>{a,h.single(p,1),l,h.sound(false,right,server::scatter(1)),b,l,r,h.wire.block_changed_ack(91)},
                "the other player's sound and status follow the first private corrections");
        require(h.other() == std::vector<Bytes>{h.sound(false,left),a,b,h.single(q,1),r,l,r,h.wire.block_changed_ack(7)},
                "the offhand status belongs to its actual user, not the first connection");
    }
}

CIRCUIT_TEST("the historical camera keeps the older order of individual changes and ordinary flint effects") {
    for (auto version : releases) {
        Frame h(version,false,false,{items::flint_and_steel,1,63},false,view::ChunkProjection::first_generation);
        h.click(h.at(0,-1),1,32);
        h.tick();
        auto actor = h.mine(), follower = h.other();
        require(actor.size()==10 && follower.size()==8,"two corrections, six changes, then personal or observed updates");
        for (int i=0;i<6;++i) {
            const auto cell = h.single(h.at(i/3,i%3),h.state());
            require(actor[2+i]==cell && follower[i]==cell,"the historical projection still sends each individual cell");
        }
        require(follower[6]==h.sound(false,h.at(0,0)) && actor.back()==h.wire.block_changed_ack(32),
                "no early flint status or grouped change is introduced into the historical stream");
    }
}

namespace {
// Isolate the delivery contract from command legality. Explicitly keep
// effects without a block delta and entries for an unobserved dimension.
struct Events : runtime::Engine {
    const runtime::Engine& source;
    std::vector<TraceRecord> records;
    runtime::ChangeFeed feed;
    explicit Events(const runtime::Engine& engine) : source(engine) {}
    void advance(const std::vector<Command>&) override { throw std::logic_error("read only"); }
    Tick time() const override { return source.time(); }
    const std::vector<TraceRecord>& events() const override { return records; }
    const std::vector<TraceRecord>& trace() const override { return records; }
    const runtime::ChangeFeed& changes() const override { return feed; }
    const runtime::PersistenceChanges& persistence() const override { return source.persistence(); }
    WorldDump dump() const override { return source.dump(); }
    runtime::Globals globals() const override { return source.globals(); }
    const MapData* map(std::int32_t id) const override { return source.map(id); }
    std::optional<runtime::ColumnSnapshot> column(ChunkKey k) const override { return source.column(k); }
    const std::vector<ChunkKey>& light_candidates() const override { return source.light_candidates(); }
    Result<BlockState> block(DimensionId d, BlockPos p) const override { return source.block(d,p); }
    Result<std::optional<BlockEntity>> block_entity(DimensionId d, BlockPos p) const override {
        return source.block_entity(d,p);
    }
    std::optional<Motion> piston_motion_at_start(DimensionId d, BlockPos p) const override {
        return source.piston_motion_at_start(d,p);
    }
    std::optional<PlayerInventory> player(PlayerKey p) const override { return source.player(p); }
    std::optional<Entity> entity(DimensionId d, EntityId id) const override { return source.entity(d,id); }
    std::pair<std::uint8_t,std::uint8_t> light(DimensionId d, BlockPos p) const override { return source.light(d,p); }
};
} // namespace

CIRCUIT_TEST("late destruction without a block change sends the old state once in the current dimension") {
    for (auto version : releases) for (auto camera : {view::ChunkProjection::current,view::ChunkProjection::first_generation}) {
        Frame h(version,false,false,{items::fire_charge,1},false,camera);
        h.engine->advance({});
        Events next(*h.engine);
        const auto p = h.at(1,1);
        const auto raw = blocks::obsidian().raw();
        next.records = {
            {{next.time(),Phase::commands,1},TraceKind::level_event,p,2001,raw,0,DimensionId::the_nether},
            {{next.time(),Phase::commands,2},TraceKind::sound_played,p,
             static_cast<unsigned>(SoundEvent::fire_charge_use),0,0,DimensionId::the_nether},
            {{next.time(),Phase::block_ticks,1},TraceKind::level_event,p,2001,raw},
            {{next.time(),Phase::block_ticks,2},TraceKind::level_event,p,1500,1},
        };
        std::vector<TraceRecord> observed;
        h.sessions.publish(next,h.out,[&](const auto& e){ observed.push_back(e); });
        h.sessions.publish(next,h.out,[&](const auto& e){ observed.push_back(e); });
        h.out.flush();
        const auto loc = protocol::WirePosition{p.x,p.y,p.z};
        const std::vector<Bytes> expected{h.wire.level_event(2001,loc,h.palette.wire(blocks::obsidian())),
                                          h.wire.level_event(1500,loc,1)};
        require(h.mine()==expected && h.other()==expected && observed==next.records,
                "the full trace is observed once and neither cross-level packet is delivered");
    }
}


CIRCUIT_TEST("portal section growth and local zero keep the complete observed cell order") {
    // Raw local offsets from single-section activations in both releases.
    // The side cases have the same set as a bottom click, but the first
    // trace write is a different cell that collides with an earlier one.
    const auto run = [](const char* version, bool south, int x, int y, int plane, int width, int height,
                        int ignition, const std::vector<int>& expected) {
        Frame h(version,south,false,{});
        h.engine->advance({});
        Events next(*h.engine);
        const auto id = gameplay::registry::find_block(h.bundle.schema.content_release, "nether_portal").value();
        const auto portal = BlockState::registered(gameplay::registry::state_of(
            id, std::array{gameplay::registry::Property{"axis",south?"z":"x"}}).value());
        std::vector<BlockPos> order;
        for (int i = 0; i < width; ++i) for (int j = 0; j < height; ++j)
            order.push_back(south ? BlockPos{plane,y+j,x+i} : BlockPos{x+i,y+j,plane});
        std::ranges::sort(order);
        for (auto p : order) next.feed.blocks.push_back({level,p,portal});
        std::ranges::sort(order, {}, [](BlockPos p) { return std::tuple{p.z,p.y,p.x}; });
        const auto first = std::ranges::find(order, ignition, [](BlockPos p) { return (p.x<<8) | (p.z<<4) | p.y; });
        require(first!=order.end() && order.size()==expected.size(),"valid activating cell");
        std::rotate(order.begin(), first, first+1);
        std::uint32_t seq{};
        for (auto p : order)
            next.records.push_back({{next.time(),Phase::commands,1,seq++},TraceKind::block_changed,p,
                                     blocks::air().raw(),portal.raw()});
        h.sessions.publish(next,h.out);
        h.out.flush();
        protocol::Writer packet;
        packet.varint(h.packet("section_blocks_update")).i64(0).varint(width*height);
        for (auto local : expected) packet.varlong((std::int64_t(h.state())<<12) | local);
        const std::vector<Bytes> both{packet.take()};
        require(h.mine()==both && h.other()==both,"the selected tool cell does not reorder the published rectangle");
    };
    for (auto version : releases) {
        run(version,false,0,0,0,2,3,0,{0,2,258,256,1,257});
        run(version,false,5,5,0,2,3,1543,{1286,1543,1541,1542,1287,1285});
        run(version,true,5,5,0,2,3,103,{103,101,102,85,87,86});
        run(version,false,1,5,7,6,4,885,{1144,1142,1655,375,886,1653,373,888,1397,1399,1398,1143,
                                      632,374,1141,1654,885,887,1656,376,630,629,631,1400});
        run(version,true,1,5,0,5,5,69,{70,25,37,54,53,69,71,24,57,23,22,21,39,56,89,55,72,73,38,88,40,85,87,86,41});
    }
}

CIRCUIT_TEST("a portal spanning horizontal and vertical boundaries sends each isolated change by itself") {
    for (auto version : releases) {
        Frame h(version,false,false,{});
        h.engine->advance({});
        Events next(*h.engine);
        const auto id = gameplay::registry::find_block(h.bundle.schema.content_release, "nether_portal").value();
        const auto portal = BlockState::registered(gameplay::registry::state_of(
            id, std::array{gameplay::registry::Property{"axis","x"}}).value());
        std::uint32_t seq{};
        for (int x : {15,16}) for (int y : {15,16,17}) {
            const BlockPos p{x,y,12};
            next.feed.blocks.push_back({level,p,portal});
            next.records.push_back({{next.time(),Phase::commands,1,seq++},TraceKind::block_changed,p,0,portal.raw()});
        }
        h.sessions.publish(next,h.out);
        h.out.flush();
        std::vector<Bytes> expected;
        for (int column : {0,1}) {
            const int x = 15 + column;
            expected.push_back(h.single({x,15,12},h.state()));
            protocol::Writer packet;
            packet.varint(h.packet("section_blocks_update")).i64((std::int64_t(column)<<42) | 1).varint(2);
            for (int local : {0,1}) packet.varlong((std::int64_t(h.state())<<12) | ((x&15)<<8) | (12<<4) | local);
            expected.push_back(packet.take());
        }
        require(h.mine()==expected && h.other()==expected,"two singleton packets and two two-cell sections");
    }
}

CIRCUIT_TEST("destruction uses the open radius from the integer block independently of column delivery") {
    using view::ChunkProjection;
    for (auto version : releases) for (auto rules : {identity_rules, player_rules}) {
        for (auto camera : {ChunkProjection::current, ChunkProjection::first_generation}) {
            Host h(version, rules, nullptr, 1, true, {}, false, 2, false, runtime::server_engine_factory(),
                   std::numeric_limits<std::size_t>::max(), camera);
            h.join();
            const auto peer = h.network.connect(h.bundle.protocol);
            h.network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
            h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
            h.tick();
            h.command("tp Alice 8.0 1 8.0");
            h.command("tp Bob 8.01 1 8.0");
            h.tick();
            require(h.sessions.find(h.id)->position == Vec3{8, 1, 8} &&
                    h.sessions.find(peer->id())->position == Vec3{8.01, 1, 8}, "two distinct listeners");
            h.confirm(2);
            h.network.receive(peer->id(), h.play("accept_teleportation").varint(2).take());
            h.tick();
            constexpr BlockPos east{72, 1, 8}, west{-56, 1, 8}, below{8, -63, 8}, inside{71, 1, 8};
            const auto raw = blocks::obsidian().raw();
            h.engine->advance({});
            Events next(*h.engine);
            next.records = {
                {{next.time(), Phase::commands, 0}, TraceKind::level_event, east, 2001, raw},
                {{next.time(), Phase::block_ticks, 0}, TraceKind::level_event, west, 2001, raw},
                {{next.time(), Phase::block_ticks, 1}, TraceKind::level_event, below, 2001, raw},
                {{next.time(), Phase::block_ticks, 2}, TraceKind::level_event, inside, 2001, raw},
                {{next.time(), Phase::block_ticks, 3}, TraceKind::level_event, west, 1500, 1},
            };
            h.sessions.publish(next, h.out);
            h.out.flush();
            const server::BlockPalette palette{*protocol::ContentTables::for_protocol(h.bundle.protocol),
                *evidence::ContentMapping::for_game_version(h.bundle.schema.content_release)};
            const auto effect = [&](BlockPos p) {
                return h.wire.level_event(2001, {p.x, p.y, p.z}, palette.wire(blocks::obsidian()));
            };
            const auto old = h.wire.level_event(1500, {west.x, west.y, west.z}, 1);
            const std::vector<Bytes> centered{effect(west), effect(below), effect(inside), old};
            const bool current = rules == player_rules && camera == ChunkProjection::current;
            const std::vector<Bytes> boundary{effect(inside), old}, close{effect(east), effect(inside), old};
            std::size_t read = 0;
            require(h.selected({h.packet("level_event")}) == (current ? boundary : centered) &&
                    h.selected(peer->id(), read, {h.packet("level_event")}) == (current ? close : centered),
                    "only current destruction uses integer coordinates and excludes exactly 64 blocks");
        }
    }
}

} // namespace circuit::test::avatar
