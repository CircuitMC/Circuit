// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/world_codec.hpp"

namespace circuit::test::avatar {
namespace {
using D = Direction;

std::vector<int> changes(const Host& h) {
    return {h.packet("block_update"), h.packet("block_event"), h.packet("section_blocks_update")};
}

// The event carries a block ID, not a block state ID.
Bytes piston_event_frame(const Host& h, BlockPos pos, D facing, bool sticky, std::uint8_t action) {
    const bool newer = h.bundle.protocol == 772;
    return protocol::Writer{}.varint(newer ? 7 : 8).position({pos.x, pos.y, pos.z})
        .u8(action).u8(static_cast<std::uint8_t>(facing)).varint(sticky ? 128 : newer ? 138 : 135).take();
}

server::BlockPalette palette(const Host& h) {
    return {*protocol::ContentTables::for_protocol(h.bundle.protocol),
            *evidence::ContentMapping::for_game_version(h.bundle.schema.content_release)};
}

Bytes delta(const Host& h, BlockPos pos, int state) {
    return h.wire.block_update({pos.x, pos.y, pos.z}, state);
}

CIRCUIT_TEST("piston actions follow the power change and precede the affected blocks in all six directions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        const auto ids = palette(h);
        struct Setup {
            BlockPos base, drive;
            D facing;
            bool sticky;
        };
        std::vector<Setup> cases;
        std::vector<CommandBody> build;
        for (const bool sticky : {false, true}) {
            for (int i = 0; i < 6; ++i) {
                const auto direction = static_cast<D>(i);
                const BlockPos base{3 + 9 * (i % 2), sticky ? 13 : 5, 2 + 5 * (i / 2)};
                cases.push_back({base, base.relative(opposite(direction)), direction, sticky});
                build.push_back(place(base, blocks::piston(direction, sticky)));
            }
        }
        h.tick(std::move(build));
        h.selected({});
        for (const bool retract : {false, true}) {
            std::vector<CommandBody> inputs;
            const auto power = retract ? blocks::air() : blocks::redstone_block();
            for (const auto& c : cases) inputs.push_back(place(c.drive, power));
            h.tick(std::move(inputs));
            auto frames = h.selected(changes(h));
            require(frames.size() == 3 * cases.size(), "one power update, action and stable state per piston");
            for (const auto& [base, drive, facing, sticky] : cases) {
                const auto trigger = std::ranges::find(frames, delta(h, drive, ids.wire(power)));
                const auto action = std::ranges::find(frames, piston_event_frame(h, base, facing, sticky, retract));
                const auto settled = retract ? delta(h, base.relative(facing), 0)
                                             : delta(h, base, ids.wire(blocks::piston(facing, sticky).with_flag(true)));
                const auto changed = std::ranges::find(frames, settled);
                require(trigger < action && action < changed && changed != frames.end(), "power, action, then base or head");
            }
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            require(h.selected(changes(h)).empty(), "frozen publication cannot repeat an action");
            h.tick();
            require(h.selected(changes(h)).empty(), "no progress packets");
            h.tick();
            require(!h.selected(changes(h)).empty(), "publish arrivals");
        }
    }
}

CIRCUIT_TEST("piston actions use the open radius around the integer cell even without its column") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        constexpr BlockPos base{72, 1, 8}, drive{71, 1, 8};
        h.tick({ticket(37, {4, 0}, 1)});
        h.command("tp Alice 8.0 1 8.0");
        h.command("tp Bob 8.01 1 8.0");
        h.tick({place(base, blocks::piston(D::up))});
        require(h.sessions.find(h.id)->position == Vec3{8, 1, 8} &&
                h.sessions.find(peer->id())->position == Vec3{8.01, 1, 8}, "uncentered radius controls");
        h.confirm(2);
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(2).take());
        std::size_t read = 0;
        require(h.selected(changes(h)).empty() && h.selected(peer->id(), read, changes(h)).empty(),
                "neither observer received the placed base");
        for (const bool retract : {false, true}) {
            h.tick({place(drive, retract ? blocks::air() : blocks::redstone_block())});
            require(h.selected(changes(h)).empty(), "the observer at exactly 64 is excluded");
            require(h.selected(peer->id(), read, changes(h)) ==
                    std::vector<Bytes>{piston_event_frame(h, base, D::up, false, retract)}, "only the event within 64");
            h.tick();
            h.tick();
            require(h.selected(changes(h)).empty() && h.selected(peer->id(), read, changes(h)).empty(),
                    "the event does not subscribe either observer to later block changes");
        }
        h.tick({place(base.relative(D::up), blocks::stone())});
        h.tick({place(drive, blocks::redstone_block())});
        h.tick({place(drive, blocks::air())});
        require(h.selected(changes(h)).empty(), "outside the open radius of a loaded pulse");
        require(h.selected(peer->id(), read, changes(h)) == std::vector<Bytes>{
            piston_event_frame(h, base, D::up, false, 0), piston_event_frame(h, base, D::up, false, 2)},
            "a loaded pulse reaches an observer without the column");
    }
}

CIRCUIT_TEST("piston failure and cancellation leave ordinary changes and legacy rules intact") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) {
            Host h(version, rules);
            h.join();
            h.tick();
            constexpr BlockPos base{3, 5, 5}, drive{2, 5, 5}, front{4, 5, 5};
            const auto ids = palette(h);
            h.tick({place(front, blocks::obsidian()), place(base, blocks::piston(D::east))});
            h.selected({});
            h.tick({place(drive, blocks::redstone_block())});
            require(h.selected(changes(h)) == std::vector<Bytes>{delta(h, drive, ids.wire(blocks::redstone_block()))},
                    "a type match with a blocked movement is not a successful action");
            h.tick({place(drive, blocks::air()), place(front, blocks::air())});
            h.selected({});
            h.tick({place(drive, blocks::redstone_block()), place(drive, blocks::air())});
            require(h.selected(changes(h)).empty(), "withdrawn power cancels a queued event");
            h.tick({place(drive, blocks::redstone_block())});
            const auto frames = h.selected(changes(h));
            const auto temporary = delta(h, front, ids.wire(blocks::moving_piston(D::east, false)));
            const auto action = piston_event_frame(h, base, D::east, false, false);
            require((std::ranges::find(frames, temporary) != frames.end()) == (rules == identity_rules) &&
                    (std::ranges::find(frames, action) != frames.end()) == (rules == player_rules),
                    "a later independent success uses the selected rule set");
        }
    }
}

CIRCUIT_TEST("piston arrivals group only within one section and only after the move") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int x : {6, 14, 15}) {
            Host h(version, player_rules);
            h.join();
            h.tick();
            const auto ids = palette(h);
            const BlockPos base{x, 5, 5}, drive{x - 1, 5, 5}, head{x + 1, 5, 5}, load{x + 2, 5, 5};
            const auto body = blocks::piston(D::east, true);
            const auto power = blocks::redstone_block();
            const auto stone = blocks::stone();
            h.tick({place(base, body), place(head, stone)});
            h.selected({});
            const auto arrived = [&](BlockPos first, BlockState a, BlockPos second, BlockState b) {
                const auto records = h.selected(changes(h));
                if (first.x / 16 != second.x / 16) {
                    require(records == std::vector<Bytes>{delta(h, first, ids.wire(a)), delta(h, second, ids.wire(b))},
                            "distinct sections receive distinct updates");
                    return;
                }
                protocol::Writer packet;
                packet.varint(h.packet("section_blocks_update")).i64(std::int64_t(first.x / 16) << 42).varint(2);
                packet.varlong((std::int64_t(ids.wire(a)) << 12) | ((first.x & 15) << 8) | 0x55);
                packet.varlong((std::int64_t(ids.wire(b)) << 12) | ((second.x & 15) << 8) | 0x55);
                require(records == std::vector<Bytes>{packet.take()}, "exactly the two final blocks in one section");
            };
            h.tick({place(drive, power)});
            require(h.selected(changes(h)) == std::vector<Bytes>{delta(h, drive, ids.wire(power)),
                piston_event_frame(h, base, D::east, true, false), delta(h, base, ids.wire(body.with_flag(true)))},
                "push sends no placeholder for the head or cargo");
            h.tick();
            h.tick();
            arrived(head, BlockState::of(BlockType::piston_head).with_facing(D::east).with_flag(true), load, stone);
            h.tick({place(drive, blocks::air())});
            require(h.selected(changes(h)) == std::vector<Bytes>{delta(h, drive, 0),
                piston_event_frame(h, base, D::east, true, true), delta(h, load, 0)},
                "pull sends no placeholder for the base or cargo");
            h.tick();
            h.tick();
            arrived(base, body, head, stone);
        }
    }
}

CIRCUIT_TEST("piston restoration neither replays an old action nor loses an arrival") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        constexpr BlockPos base{6, 5, 5}, drive{5, 5, 5}, head{7, 5, 5};
        h.tick({place(base, blocks::piston(D::east))});
        auto before = h.engine->dump();
        before.level(level).block_events.push_back({base, BlockType::piston, 0, 5});
        Host pending(version, player_rules, &before);
        pending.join();
        pending.tick({place(drive, blocks::redstone_block())});
        require(pending.selected(changes(pending)) == std::vector<Bytes>{
            piston_event_frame(pending, base, D::east, false, false)}, "restored action, no duplicate initial block data");
        h.tick({place(drive, blocks::redstone_block())});
        const auto state = h.engine->dump();
        Host cold(version, player_rules, &state);
        cold.join();
        cold.tick();
        require(cold.selected(changes(cold)).empty(), "no earlier event or delta for the introduced chunk");
        cold.tick();
        const auto final = BlockState::of(BlockType::piston_head).with_facing(D::east);
        require(cold.selected(changes(cold)) == std::vector<Bytes>{delta(cold, head, palette(cold).wire(final))},
                "the head arrives once on the restored schedule");
    }
}

// Supply G12 roots independently of the final-state feed, including
// intermediate writes which the feed cannot represent.
struct Projection final : runtime::Engine {
    explicit Projection(const runtime::Engine& live) : world(live) {}
    const runtime::Engine& world;
    runtime::ChangeFeed feed;
    std::map<BlockPos, Motion> sampled;
    std::optional<BlockPos> unloaded;
    mutable std::vector<BlockPos> queries;
    std::vector<TraceRecord> records;
    Tick time() const override { return 3; }
    runtime::Globals globals() const override { return {}; }
    const MapData* map(std::int32_t) const override { return nullptr; }
    const runtime::ChangeFeed& changes() const override { return feed; }
    const std::vector<TraceRecord>& events() const override { return records; }
    const std::vector<ChunkKey>& light_candidates() const override {
        static const std::vector<ChunkKey> none;
        return none;
    }
    Result<BlockState> block(DimensionId, BlockPos pos) const override {
        if (unloaded == pos) return std::unexpected(ErrorCode::unloaded_chunk);
        return blocks::air();
    }
    std::optional<Motion> piston_motion_at_start(DimensionId id, BlockPos pos) const override {
        require(id == level, "only the visible level is inspected");
        queries.push_back(pos);
        if (const auto it = sampled.find(pos); it != sampled.end()) return it->second;
        return std::nullopt;
    }
    Result<std::optional<BlockEntity>> block_entity(DimensionId, BlockPos) const override { return std::nullopt; }
    std::optional<runtime::ColumnSnapshot> column(ChunkKey) const override { throw std::logic_error("no new column"); }
    std::optional<PlayerInventory> player(PlayerKey key) const override { return world.player(key); }
    std::optional<Entity> entity(DimensionId, EntityId) const override { throw std::logic_error("no entity"); }
    void advance(const std::vector<Command>&) override { throw std::logic_error("advance"); }
    const std::vector<TraceRecord>& trace() const override { throw std::logic_error("trace"); }
    WorldDump dump() const override { throw std::logic_error("dump"); }
    const runtime::PersistenceChanges& persistence() const override { throw std::logic_error("persistence"); }
    std::pair<std::uint8_t, std::uint8_t> light(DimensionId, BlockPos) const override { throw std::logic_error("light"); }
};

CIRCUIT_TEST("short withdrawal signals only a still extending load in the matching direction") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int gap : {0, 1, 2}) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        std::vector<CommandBody> build, power, withdraw;
        std::vector<Bytes> expected;
        for (const bool sticky : {false, true}) for (int i = 0; i < 6; ++i) for (int load = 0; load < 3; ++load) {
            const auto facing = static_cast<D>(i);
            const BlockPos base{6 + 8 * (i % 2), 4 + 8 * load + 24 * sticky, 6 + 8 * (i / 2)};
            const auto drive = base.relative(opposite(facing));
            const auto front = base.relative(facing);
            build.push_back(place(base, blocks::piston(facing, sticky)));
            if (load) build.push_back(place(front, load == 1 ? blocks::stone() : blocks::slime()));
            if (load == 2) {
                const auto side = facing == D::east || facing == D::west ? D::north : D::east;
                build.push_back(place(front.relative(side), blocks::stone()));
            }
            power.push_back(place(drive, blocks::redstone_block()));
            withdraw.push_back(place(drive, blocks::air()));
            expected.push_back(piston_event_frame(h, base, facing, sticky, load && gap < 2 ? 2 : 1));
        }
        h.tick(std::move(build));
        h.tick(std::move(power));
        require(h.selected({h.packet("block_event")}).size() == expected.size(), "all pistons extend");
        for (int i = 0; i < gap; ++i) h.tick();
        h.tick(std::move(withdraw));
        const auto frames = h.selected({h.packet("block_event")});
        require(frames.size() == expected.size(), "one withdrawal per piston");
        for (const auto& frame : expected) require(std::ranges::count(frames, frame) == 1, "exact interrupted and normal actions");
    }
}

CIRCUIT_TEST("a loaded pulse survives a missing observer and a cold column restart") {
    constexpr BlockPos base{5, 5, 5}, drive{4, 5, 5}, front{6, 5, 5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool sticky : {false, true}) {
        Host h(version, player_rules);
        h.tick({ticket(1, {}, 0)});
        h.tick({place(base, blocks::piston(D::east, sticky)), place(front, blocks::stone())});
        h.tick({place(drive, blocks::redstone_block())});
        const auto active = h.engine->dump();
        h.tick({RemoveTicket{1}});
        h.tick();
        require(!h.engine->block(level, front), "the column stopped ticking");
        const auto saved = h.engine->dump();
        for (auto state : {active, saved}) {
            auto& world = state.level(level);
            require(std::erase_if(world.blocks, [=](const auto& b) { return b.first == drive; }) == 1,
                    "restore with a pending power loss");
            world.block_events.push_back({base, blocks::piston(D::east, sticky).type(), piston_event::retract, 5});
            Host cold(version, player_rules, &state);
            cold.join();
            cold.tick();
            const auto frames = cold.selected({cold.packet("block_event")});
            require(frames == std::vector<Bytes>{piston_event_frame(cold, base, D::east, sticky, 2)},
                    "a live or reloaded extension must be visible on the first withdrawal");
            cold.sessions.publish(*cold.engine, cold.out);
            cold.out.flush();
            require(cold.selected({cold.packet("block_event")}).empty(), "a frozen publication does not repeat the pulse");
        }
    }
}

CIRCUIT_TEST("piston interruption inspects earlier roots once and rejects stale payloads") {
    using enum TraceKind;
    constexpr auto phase = Phase::block_events;
    constexpr BlockPos base{5, 5, 5}, front{6, 5, 5}, load{7, 5, 5};
    constexpr auto type = static_cast<std::uint64_t>(BlockType::piston);
    constexpr auto piston = blocks::piston(D::east), extended = piston.with_flag(true);
    constexpr auto moving = blocks::moving_piston(D::east, false);
    enum Mode { payload, head, pulling, wrong_way, unloaded, other_level, before, restored, later, no_write,
                earlier, no_source, wrong_head, superseded, repeated };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (Mode mode : {payload, head, pulling, wrong_way, unloaded, other_level, before, restored, later, no_write,
                          earlier, no_source, wrong_head, superseded, repeated}) {
            Host h(version, player_rules);
            h.join();
            h.tick();
            h.tick();
            h.selected({});
            Projection x(*h.engine);
            const bool pushes = mode >= earlier && mode <= superseded;
            if (!pushes) x.sampled[load] = {mode == wrong_way ? D::west : D::east, mode != pulling, mode == head};
            if (mode == unloaded) x.unloaded = load;
            x.records.push_back({{3, Phase::commands, 0, 0}, block_event_queued, base, type, 1, 5});
            if (mode == before || mode == other_level || mode == restored) {
                x.records.push_back({{3, Phase::commands, 0, 1}, block_changed, load, moving.raw(), 0});
                if (mode == other_level) x.records.back().dimension = DimensionId::the_nether;
                if (mode == restored) x.records.push_back({{3, Phase::commands, 0, 2}, block_changed, load, 0, moving.raw()});
            }
            if (pushes) {
                const auto dir = mode == wrong_head ? D::west : D::east;
                x.records.push_back({{3, phase, 0, 0}, block_event_executed, base, type, 0, 1});
                x.records.push_back({{3, phase, 0, 1}, block_changed, load, 0, blocks::moving_piston(dir, false).raw()});
                x.records.push_back({{3, phase, 0, 2}, block_changed, front,
                                     mode == no_source ? 0u : blocks::stone().raw(), moving.raw()});
                x.records.push_back({{3, phase, 0, 3}, block_changed, base, piston.raw(), extended.raw()});
                if (mode == superseded) x.records.push_back({{3, phase, 1, 0}, block_changed, load, moving.raw(), 0});
            }
            x.records.push_back({{3, phase, 2, 0}, block_event_executed, base, type, 1, 1});
            if (mode != no_write) x.records.push_back({{3, phase, 2, 1}, block_changed, base, extended.raw(), moving.raw()});
            if (mode == later || mode == repeated) x.records.push_back({{3, phase, 2, 2}, block_changed, load, moving.raw(), 0});
            if (mode == repeated) {
                x.records.push_back({{3, phase, 3, 0}, block_event_queued, base, type, 1, 5});
                x.records.push_back({{3, phase, 4, 0}, block_event_executed, base, type, 1, 1});
                x.records.push_back({{3, phase, 4, 1}, block_changed, base, extended.raw(), moving.raw()});
            }
            std::vector<TraceRecord> observed;
            h.sessions.publish(x, h.out, [&](const auto& e) { observed.push_back(e); });
            h.out.flush();
            require(x.records == observed, "the observer receives the original event and write order");
            require(x.queries == (mode == no_write || mode == unloaded ? std::vector<BlockPos>{} : std::vector{load}),
                    "a single sample independent of repeated withdrawals");
            std::vector<Bytes> expected;
            if (pushes) expected.push_back(piston_event_frame(h, base, D::east, false, 0));
            const bool interrupted = mode == payload || mode == other_level || mode == later || mode == earlier || mode == repeated;
            if (mode != no_write) expected.push_back(piston_event_frame(h, base, D::east, false, interrupted ? 2 : 1));
            if (mode == repeated) expected.push_back(piston_event_frame(h, base, D::east, false, 1));
            require(h.selected({h.packet("block_event")}) == expected, "actual earlier movement only");
        }
    }
}

CIRCUIT_TEST("piston projection requires a matching execution root and keeps unrelated or superseding writes") {
    using enum TraceKind;
    constexpr auto phase = Phase::block_events;
    constexpr auto later = Phase::block_entities;
    constexpr BlockPos base{5, 5, 5}, front{6, 5, 5}, side{5, 6, 5}, behind{4, 5, 5};
    constexpr auto moving = blocks::moving_piston(D::east, false);
    constexpr auto piston = blocks::piston(D::east);
    constexpr auto extended = piston.with_flag(true);
    constexpr auto type = static_cast<std::uint64_t>(BlockType::piston);
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int step = 0; step < 5; ++step) {
            Host h(version, player_rules);
            h.join();
            h.tick();
            h.tick();
            h.selected({});
            Projection x(*h.engine);
            x.records = {
                {{3, Phase::commands, 0, 0}, block_event_queued, base, type, 0, 5},
                {{3, phase, 0, 0}, block_event_executed, base, type, 0, 1},
                {{3, phase, 0, 1}, block_changed, front, 0, moving.raw()},
                {{3, phase, 0, 2}, block_changed, base, piston.raw(), extended.raw()}
            };
            if (step == 0) x.records.back().key.root = 1;
            if (step == 1) x.records.back().key.phase = later;
            if (step == 2) {
                x.records.push_back({{3, phase, 1, 0}, block_changed, front, moving.raw(), 0});
                x.records.push_back({{3, phase, 2, 0}, block_changed, front, 0, moving.raw()});
            }
            if (step == 4) {
                x.records.push_back({{3, phase, 0, 3}, block_event_queued, base, type, 1, 5});
                x.records.push_back({{3, phase, 1, 0}, block_event_executed, base, type, 1, 1});
                x.records.push_back({{3, phase, 1, 1}, block_changed, front, moving.raw(), 0});
                x.records.push_back({{3, phase, 1, 2}, block_changed, base, extended.raw(), moving.raw()});
                x.records.push_back({{3, phase, 2, 0}, block_changed, base, moving.raw(), piston.raw()});
                h.sessions.publish(x, h.out);
                h.out.flush();
                require(h.selected(changes(h)) == std::vector<Bytes>{
                    piston_event_frame(h, base, D::east, false, false), piston_event_frame(h, base, D::east, false, true)},
                    "two successful roots survive same-tick restoration to the initial state without any net block delta");
                continue;
            }
            x.records.push_back({{3, later, 1, 0}, block_changed, side, 0, moving.raw()});
            x.records.push_back({{3, later, 2, 0}, block_changed, behind, moving.raw(), blocks::stone().raw()});
            x.records.push_back({{3, later, 3, 0}, block_changed, behind, blocks::stone().raw(), moving.raw()});
            x.feed.blocks = {{level, behind, moving}, {level, base, extended}, {level, side, moving}, {level, front, moving}};
            std::vector<TraceRecord> observed;
            h.sessions.publish(x, h.out, [&](const auto& e) { observed.push_back(e); });
            h.out.flush();
            require(x.records == observed, "all original events in order");
            const auto ids = palette(h);
            const auto stable = delta(h, base, ids.wire(extended));
            const auto action = piston_event_frame(h, base, D::east, false, false);
            const auto front_update = delta(h, front, ids.wire(moving));
            const auto frames = h.selected(changes(h));
            require(std::ranges::count(frames, action) == int(step >= 2), "success needs the same phase and root");
            require(std::ranges::count(frames, front_update) == int(step != 3), "only the last writer can suppress a delta");
            require(std::ranges::count(frames, delta(h, behind, ids.wire(moving))) == 1 &&
                    std::ranges::count(frames, delta(h, side, ids.wire(moving))) == 1 &&
                    std::ranges::count(frames, stable) == 1, "unrelated moving blocks and the final base stay visible");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
