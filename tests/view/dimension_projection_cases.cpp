// SPDX-License-Identifier: AGPL-3.0-only
#include "dimension_fixture.hpp"
#include <circuit/gameplay/item_ids.hpp>

namespace circuit::test::avatar::worlds {
namespace {
struct Scene : Fixture {
    explicit Scene(const char* version) : Fixture(version) {}

    void project() {
        h.engine->advance(h.queue.drain());
        Probe::project(sessions, *h.engine, h.out);
        h.out.flush();
    }
    void put(DimensionId dimension, BlockPos pos, BlockState state) {
        h.queue.admit(place(pos, state), dimension).value();
    }
    Bytes update(BlockPos pos, BlockState state) const {
        const server::BlockPalette palette{*protocol::ContentTables::for_protocol(h.bundle.protocol),
                                            *evidence::ContentMapping::for_game_version(h.bundle.schema.content_release)};
        return h.wire.block_update({pos.x, pos.y, pos.z}, palette.wire(state));
    }
    void split() {
        require(move(a, nether), "first destination");
        flush();
        clear();
    }
};

CIRCUIT_TEST("players at identical coordinates see only the changes in their own world") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Scene f(version);
        const auto c = f.join(carol, "Carol");
        f.tick();
        require(f.move(c, end), "third dimension");
        f.split();
        f.cursors[c] = f.h.network.delivered(c).frames.size();
        const BlockPos pos{3, 3, 3};
        f.put(level, pos, blocks::stone());
        f.put(nether, pos, blocks::redstone_block());
        f.put(end, pos, blocks::obsidian());
        f.project();
        const std::vector kinds{f.h.packet("block_update"), f.h.packet("section_blocks_update")};
        for (const auto& [id, state] : {std::pair{f.b, blocks::stone()}, std::pair{f.a, blocks::redstone_block()},
                                        std::pair{c, blocks::obsidian()}}) {
            require(f.take(id, kinds) == std::vector<Bytes>{f.update(pos, state)}, "one state despite three writers");
        }
        const auto command_changes = std::ranges::count_if(f.h.engine->events(), [&](const auto& e) {
            return e.key.phase == Phase::commands && e.key.level == 0 && e.kind == TraceKind::block_changed && e.pos == pos;
        });
        require(command_changes == 3, "all command writes have the same ordering level");
    }
}

CIRCUIT_TEST("equal piston coordinates in two worlds have separate writes, actions and ordered parameter queues") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Scene f(version);
        f.split();
        const BlockPos base{5, 6, 5};
        const auto east = Direction::east, south = Direction::south;
        f.put(level, base, blocks::piston(east, false));
        f.put(nether, base, blocks::piston(south, true));
        f.project();
        f.clear();
        const auto power = blocks::redstone_block();
        f.put(nether, base.relative(opposite(south)), power);
        f.put(level, base.relative(opposite(east)), power);
        f.project();
        for (const auto& [id, facing, sticky] : {std::tuple{f.a, south, true}, std::tuple{f.b, east, false}}) {
            const auto expected = f.h.wire.block_event({5, 6, 5}, 0, static_cast<std::uint8_t>(facing),
                                                       sticky ? 128 : f.h.bundle.protocol == 772 ? 138 : 135);
            const auto packets = f.take(id, {f.h.packet("block_update"), f.h.packet("block_event"),
                                             f.h.packet("section_blocks_update")});
            require(packets == std::vector<Bytes>{f.update(base.relative(opposite(facing)), power), expected,
                        f.update(base, blocks::piston(facing, sticky).with_flag(true))}, "power, own action, own base");
        }
    }
}

CIRCUIT_TEST("the End activation sound crosses worlds only while global and never forwards its local block changes") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool global : {true, false}) {
        Scene f(version);
        const auto frame = [&](BlockPos pos, const char* facing, bool eye = true) {
            f.put(level, pos, registry_block("end_portal_frame", {{"eye", eye ? "true" : "false"}, {"facing", facing}}));
        };
        for (int i = 2; i <= 4; ++i) {
            frame({i, 0, 1}, "south", i != 2);
            frame({i, 0, 5}, "north");
            frame({1, 0, i}, "east");
            frame({5, 0, i}, "west");
        }
        if (!global) f.h.queue.admit(SetGameRule{"globalSoundEvents", 0}).value();
        f.h.queue.admit(SetPlayerSlot{{2, 6}, 36, {items::ender_eye, 3}}).value();
        f.tick();
        f.split();
        f.h.network.receive(f.b, f.h.play("use_item_on").varint(0).position({2, 0, 1}).varint(1)
                                     .f32(.5f).f32(1).f32(.5f).boolean(false).boolean(false).varint(123).take());
        f.sessions.process(f.h.network, f.h.out, *f.h.engine);
        // A subsequent write in another world must not break the section group.
        const BlockPos at{3, 0, 3};
        f.put(nether, at, blocks::stone());
        f.project();
        auto& h = f.h;
        const auto activation = h.wire.level_event(1038, {3, 0, 3}, 0, global);
        const std::vector kinds{h.packet("level_event"), h.packet("section_blocks_update"), h.packet("block_update")};
        const auto actor = f.take(f.b, kinds);
        require(actor.size() == 5 && actor[0] == h.wire.level_event(1503, {2, 0, 1}, 0) && actor[1] == activation &&
                protocol::open_packet(actor[4])->id == h.packet("section_blocks_update"), "complete local activation");
        const auto stone = f.update(at, blocks::stone());
        require(f.take(f.a, kinds) == (global ? std::vector<Bytes>{activation, stone} : std::vector<Bytes>{stone}),
                "own block only, plus the explicitly global event");
    }
}

CIRCUIT_TEST("a dispenser reports a new item, sound and smoke only in its dimension") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Scene f(version);
        f.split();
        const BlockPos at{3, 4, 3};
        f.put(nether, at, blocks::dispenser(Direction::east));
        f.h.queue.admit(insert(at, 0, items::stone, 1), nether).value();
        f.project();
        f.put(nether, at.relative(Direction::west), blocks::redstone_block());
        for (int i = 0; i < 5; ++i) f.project();
        const std::vector kinds{f.h.packet("level_event"), f.h.packet("add_entity"), f.h.packet("set_entity_data")};
        const auto sent = f.take(f.a, kinds);
        // The data of a new body is told twice (seen/sessions).
        require(sent.size() == 5 && protocol::open_packet(sent[0])->id == kinds[1] &&
                protocol::open_packet(sent[1])->id == kinds[2] && sent[2] == sent[1] &&
                sent[3] == f.h.wire.level_event(1000, {3, 4, 3}, 0) &&
                sent[4] == f.h.wire.level_event(2000, {3, 4, 3}, 5), "full item before both effects");
        require(f.take(f.b, kinds).empty(), "no foreign item or effects");
    }
}
} // namespace
} // namespace circuit::test::avatar::worlds
