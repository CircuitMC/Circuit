// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <bit>
#include <chrono>

namespace circuit::test::avatar {
namespace {
constexpr auto on = blocks::lever(true, Direction::south, blocks::LeverFace::floor);
constexpr auto off = blocks::lever(false, Direction::south, blocks::LeverFace::floor);
constexpr BlockPos handle{2, 0, 2};
constexpr auto side = handle.relative(Direction::east);

struct InteractionHost : Host {
    net::ConnId watcher;
    std::size_t offset{};
    std::vector<int> kinds{packet("block_update"), packet("section_blocks_update"), packet("block_changed_ack")};
    const protocol::ContentTables& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
    server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release)};

    explicit InteractionHost(const char* version, view::ChunkProjection mode = view::ChunkProjection::current)
        : Host(version, player_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test(),
               std::numeric_limits<std::size_t>::max(), mode) {
        join();
        auto peer = network.connect(bundle.protocol);
        watcher = peer->id();
        network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(watcher, play("accept_teleportation").varint(1).take());
        tick();
    }

    std::vector<Bytes> mine() { return selected(kinds); }
    std::vector<Bytes> other() { return selected(watcher, offset, kinds); }
    void prepare(BlockPos at = handle, std::optional<BlockPos> lamp = {}) {
        std::vector<CommandBody> setup;
        if (lamp) setup.push_back(place(*lamp, blocks::lamp(false)));
        setup.push_back(place(at, off));
        tick(std::move(setup));
        require(engine->block(level, at) == off, "unpowered starting lever");
        mine();
        other();
    }
    Bytes cell(BlockPos at, BlockState state) const {
        return wire.block_update({at.x, at.y, at.z}, palette.wire(state));
    }
    Bytes pair(BlockPos a, BlockState first, BlockPos b, BlockState second) const {
        const auto column = chunk_of(a);
        const auto x = std::uint64_t(column.x) & 0x3fffff;
        const auto z = std::uint64_t(column.z) & 0x3fffff;
        const auto packed = (x << 42) | (z << 20) | ((a.y >> 4) & 0xfffff);
        const auto record = [&](BlockPos p, BlockState state) {
            return std::int64_t{palette.wire(state)} * 4096 + (p.x & 15) * 256 + (p.z & 15) * 16 + (p.y & 15);
        };
        protocol::Writer writer;
        return writer.varint(packet("section_blocks_update")).i64(std::bit_cast<std::int64_t>(packed)).varint(2)
                  .varlong(record(a, first)).varlong(record(b, second)).take();
    }
    void use(net::ConnId who, int sequence, BlockPos at = handle, Direction face = Direction::east) {
        network.receive(who, play("use_item_on").varint(0).position({at.x, at.y, at.z}).varint(static_cast<int>(face))
                             .f32(0.5f).f32(0.5f).f32(0.5f).boolean(false).boolean(false).varint(sequence).take());
    }
    // Each simulation step represents 50 ms, independent of the cost of
    // advancing the selected engine. A frozen publication advances no time.
    view::Sessions::Clock::time_point now{};
    void tick(std::vector<CommandBody> extra = {}) {
        sessions.process(network, out, *engine, {}, now);
        for (auto& body : extra) queue.admit(std::move(body)).value();
        sessions.prepare_tick(*engine);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
        now += std::chrono::milliseconds{50};
    }
    void publish_only() {
        sessions.process(network, out, *engine, {}, now);
        sessions.publish(*engine, out);
        out.flush();
    }
};
} // namespace

CIRCUIT_TEST("two committed toggles share the restored cell only in the current projection") {
    for (auto version : {"java-1.21.4", "java-1.21.8"})
    for (auto projection : {view::ChunkProjection::current, view::ChunkProjection::first_generation}) {
        InteractionHost h(version, projection);
        h.prepare();
        const auto up = h.cell(handle, on), down = h.cell(handle, off), air = h.cell(side, blocks::air());
        h.use(h.id, 17);
        h.use(h.id, 7);
        h.tick();
        require(h.engine->changes().blocks.empty() && h.engine->block(level, handle) == off &&
                    std::ranges::count_if(h.engine->events(), [](const auto& e) {
                        return e.kind == TraceKind::block_changed && e.dimension == level && e.pos == handle;
                    }) == 2, "two real writes without a net change");
        if (projection == view::ChunkProjection::current) {
            require(h.mine() == std::vector<Bytes>{up, air, down, air, down, h.wire.block_changed_ack(17)} &&
                    h.other() == std::vector<Bytes>{down}, "private pairs, one shared final cell and the highest receipt");
        } else {
            require(h.mine() == std::vector<Bytes>{up, air, down, air, h.wire.block_changed_ack(17),
                                                   h.wire.block_changed_ack(7)} && h.other().empty(),
                    "recorded projections retain both receipts and no shared update");
        }
        h.publish_only();
        require(h.mine().empty() && h.other().empty(), "repeated publication does not repeat the restored cell");
    }
}

CIRCUIT_TEST("different actors share the final restoration once without duplicating private repairs") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        InteractionHost h(version);
        h.prepare();
        const auto up = h.cell(handle, on), down = h.cell(handle, off), air = h.cell(side, blocks::air());
        h.use(h.id, 8);
        h.use(h.watcher, 9);
        h.tick();
        require(h.mine() == std::vector<Bytes>{up, air, down, h.wire.block_changed_ack(8)} &&
                h.other() == std::vector<Bytes>{down, air, down, h.wire.block_changed_ack(9)},
                "both receive the shared final write after their own correction");
    }
}

CIRCUIT_TEST("paired neighbour writes share a section even if the clicked cell is restored") {
    for (auto version : {"java-1.21.4", "java-1.21.8"})
    for (int x : {2, 1, -1, 3})
    for (bool twice : {false, true}) {
        InteractionHost h(version);
        const auto face = x == 2 ? Direction::east : Direction::west;
        const BlockPos at{x, 0, 2}, lamp = at.relative(face);
        h.prepare(at, lamp);
        h.use(h.id, 3, at, face);
        if (twice) h.use(h.id, 4, at, face);
        h.tick();
        const auto lit = h.cell(lamp, blocks::lamp(true));
        const auto dark = h.cell(lamp, blocks::lamp(false));
        const auto changed = x == 3 ? h.pair(at, twice ? off : on, lamp, blocks::lamp(true))
                                    : h.pair(lamp, blocks::lamp(true), at, twice ? off : on);
        std::vector<Bytes> expected{h.cell(at, on), lit};
        if (twice) {
            expected.push_back(h.cell(at, off));
            expected.push_back(lit);
        }
        expected.push_back(changed);
        expected.push_back(h.wire.block_changed_ack(twice ? 4 : 3));
        require(h.engine->changes().blocks.size() == (twice ? 1u : 2u) &&
                h.mine() == expected && h.other() == std::vector<Bytes>{changed},
                "one shared section, same final lamp and lever on either side of zero");
        if (!twice) continue;
        for (int i = 0; i < 4; ++i) h.tick();
        require(h.mine() == std::vector<Bytes>{dark} && h.other() == std::vector<Bytes>{dark},
                "scheduled lamp update is separate and shared once");
    }
}

CIRCUIT_TEST("vertical interaction collisions use the first actual write order") {
    // Local cells 0x32 and 0x31 have the same initial slot. The lever
    // writes first even though the lamp precedes it in the change feed.
    constexpr BlockPos at{0, 2, 3}, lamp{0, 1, 3};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        InteractionHost h(version);
        h.prepare(at, lamp);
        h.use(h.id, 5, at, Direction::down);
        h.tick();
        const auto section = h.pair(lamp, blocks::lamp(true), at, on);
        require(h.mine() == std::vector<Bytes>{h.cell(at, on), h.cell(lamp, blocks::lamp(true)), section,
                                              h.wire.block_changed_ack(5)} && h.other() == std::vector<Bytes>{section},
                "the second inserted key occupies the next slot and is sent first");
    }
}

CIRCUIT_TEST("overlapping correction pairs from independent roots do not create a joint section") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        InteractionHost h(version);
        h.prepare();
        h.tick({place(side, off)});
        h.mine();
        h.other();
        h.use(h.id, 14);
        h.use(h.watcher, 15, side, Direction::west);
        h.tick();
        const auto left = h.cell(handle, on), right = h.cell(side, on);
        require(h.mine() == std::vector<Bytes>{left, h.cell(side, off), left, right, h.wire.block_changed_ack(14)} &&
                h.other() == std::vector<Bytes>{right, left, left, right, h.wire.block_changed_ack(15)},
                "private corrections are per actor, shared changes remain independent");
    }
}

CIRCUIT_TEST("adjacent changes spanning columns stay separate from the restored cell") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        InteractionHost h(version);
        constexpr BlockPos at{-1, 0, 2}, lamp{0, 0, 2};
        h.prepare(at, lamp);
        h.use(h.id, 4, at);
        h.use(h.id, 6, at);
        h.tick();
        const auto lit = h.cell(lamp, blocks::lamp(true)), down = h.cell(at, off);
        require(h.mine() == std::vector<Bytes>{h.cell(at, on), lit, down, lit, lit, down, h.wire.block_changed_ack(6)} &&
                h.other() == std::vector<Bytes>{lit, down}, "no neighbouring column in a section payload");
    }
}

CIRCUIT_TEST("a non-player overwrite keeps its private repair and cannot manufacture a shared restoration") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        InteractionHost h(version);
        h.prepare();
        h.use(h.id, 11);
        h.tick({place(handle, off)});
        require(h.engine->changes().blocks.empty() && h.mine() == std::vector<Bytes>{
                    h.cell(handle, on), h.cell(side, blocks::air()), h.cell(handle, off), h.wire.block_changed_ack(11)} &&
                h.other().empty(), "mixed roots retain the private terminal correction");
    }
}

CIRCUIT_TEST("a frozen double toggle reaches an existing watcher after replacement of the acting connection") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        InteractionHost h(version);
        h.prepare();
        for (int seq : {13, 3}) {
            h.use(h.id, seq);
            h.publish_only();
            require(h.mine() == std::vector<Bytes>{h.wire.block_changed_ack(seq)} && h.other().empty(),
                    "only receipts while no world tick has run");
        }
        const auto old = h.id;
        h.network.leave(old);
        h.join();
        h.read = 0;
        h.tick();
        require(h.id.slot == old.slot && h.id.generation != old.generation && h.mine().empty() &&
                h.other() == std::vector<Bytes>{h.cell(handle, off)},
                "replacement gets only its baseline and the old watcher receives exactly one final state");
    }
}

CIRCUIT_TEST("both sides of a chunk boundary publish the observed lever and lamp packets to each participant") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        InteractionHost h(version);
        std::vector<CommandBody> floor;
        for (int x = 14; x <= 17; ++x)
            for (int z = 4; z <= 6; ++z) floor.push_back(place({x, -61, z}, blocks::stone()));
        h.tick(std::move(floor));
        h.command("gamemode survival Bob");
        h.command("tp Alice 15.5 -60 6.5");
        h.command("tp Bob 16.5 -60 6.5");
        h.tick();
        h.confirm(2);
        h.network.receive(h.watcher, h.play("accept_teleportation").varint(2).take());
        h.tick();
        require(h.sessions.find(h.id)->position == Vec3{15.5, -60, 6.5} &&
                h.sessions.find(h.watcher)->position == Vec3{16.5, -60, 6.5} &&
                h.sessions.find(h.watcher)->profile.game_mode == 0, "confirmed creative and survival observers");

        // The two releases agree on these sequences and differ in state IDs.
        const bool newer = h.bundle.protocol == 772;
        require(h.palette.wire(on) == (newer ? 5804 : 5795) && h.palette.wire(off) == (newer ? 5805 : 5796) &&
                h.palette.wire(blocks::lamp(true)) == (newer ? 8201 : 8191) &&
                h.palette.wire(blocks::lamp(false)) == (newer ? 8202 : 8192), "observed floor lever and lamp states");
        for (int x : {14, 17}) {
            const BlockPos at{x, -60, 4};
            const auto face = x == 14 ? Direction::east : Direction::west;
            const auto lamp = at.relative(face);
            h.prepare(at, lamp);
            const int sequence = x == 14 ? 100 : 110;
            const auto lit = h.cell(lamp, blocks::lamp(true)), dark = h.cell(lamp, blocks::lamp(false));
            const auto up = h.cell(at, on), down = h.cell(at, off);
            const auto active = h.pair(lamp, blocks::lamp(true), at, on);
            const auto restored = h.pair(lamp, blocks::lamp(true), at, off);
            const auto click = [&](net::ConnId id, int seq) {
                h.network.receive(id, h.play("use_item_on").varint(0).position({at.x, at.y, at.z})
                                     .varint(static_cast<int>(face)).f32(x == 14 ? 1.0f : 0.0f).f32(.5f).f32(.5f)
                                     .boolean(false).boolean(false).varint(seq).take());
            };
            const auto pending = [&] {
                for (int i = 0; i < 4; ++i) h.tick();
                require(h.mine() == std::vector<Bytes>{dark} && h.other() == std::vector<Bytes>{dark},
                        "the scheduled dark lamp arrives once at both players");
            };
            click(h.watcher, sequence);
            h.tick();
            require(h.mine() == std::vector<Bytes>{active} &&
                    h.other() == std::vector<Bytes>{up, lit, active, h.wire.block_changed_ack(sequence)},
                    "the shared section follows both private cells for the survival player");
            click(h.id, sequence + 1);
            h.tick();
            require(h.mine() == std::vector<Bytes>{down, lit, down, h.wire.block_changed_ack(sequence + 1)} &&
                    h.other() == std::vector<Bytes>{down}, "creative deactivation has a single shared lever");
            pending();
            click(h.watcher, sequence + 5);
            click(h.watcher, sequence + 3);
            h.tick();
            require(h.mine() == std::vector<Bytes>{restored} &&
                    h.other() == std::vector<Bytes>{up, lit, down, lit, restored, h.wire.block_changed_ack(sequence + 5)},
                    "the final section reports the lamp first and the original lever state second");
            pending();
        }
    }
}

CIRCUIT_TEST("three actions on one lever preserve intermediate corrections and reset the next receipt") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        InteractionHost h(version);
        constexpr BlockPos at{18, -60, 7};
        const auto target = at.relative(Direction::east);
        std::vector<CommandBody> floor;
        for (int x = 15; x <= 19; ++x)
            for (int z = 6; z <= 7; ++z) floor.push_back(place({x, -61, z}, blocks::stone()));
        h.tick(std::move(floor));
        h.command("gamemode survival Bob");
        h.command("tp Alice 15.5 -60 6.5");
        h.command("tp Bob 16.5 -60 6.5");
        h.tick();
        h.confirm(2);
        h.network.receive(h.watcher, h.play("accept_teleportation").varint(2).take());
        h.tick();
        require(h.sessions.find(h.id)->position == Vec3{15.5, -60, 6.5} &&
                h.sessions.find(h.watcher)->position == Vec3{16.5, -60, 6.5} &&
                h.sessions.find(h.watcher)->profile.game_mode == 0, "both observers have confirmed their positions");

        h.prepare(at);
        const auto up = h.cell(at, on), down = h.cell(at, off), air = h.cell(target, blocks::air());
        const auto click = [&](int sequence) {
            h.network.receive(h.watcher, h.play("use_item_on").varint(0).position({at.x, at.y, at.z})
                                  .varint(static_cast<int>(Direction::east)).f32(1.f).f32(.5f).f32(.5f)
                                  .boolean(false).boolean(false).varint(sequence).take());
        };
        for (int sequence : {556, 558, 555}) click(sequence);
        h.tick();
        require(h.engine->block(level, at) == on &&
                std::ranges::count_if(h.engine->events(), [](const auto& e) {
                    return e.kind == TraceKind::block_changed && e.dimension == level && e.pos == BlockPos{18, -60, 7};
                }) == 3, "three committed lever writes in one tick");
        require(h.mine() == std::vector<Bytes>{up} &&
                h.other() == std::vector<Bytes>{up, air, down, air, up, air, up, h.wire.block_changed_ack(558)},
                "the watcher sees only the final cell, the actor receives each pair before the shared cell");
        h.publish_only();
        require(h.mine().empty() && h.other().empty(), "idle publication does not repeat the packets");
        click(4);
        h.tick();
        require(h.engine->block(level, at) == off && h.mine() == std::vector<Bytes>{down} &&
                h.other() == std::vector<Bytes>{down, air, down, h.wire.block_changed_ack(4)},
                "a later publication acknowledges its own lower sequence");
    }
}

} // namespace circuit::test::avatar
