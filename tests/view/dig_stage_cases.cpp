// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/gameplay/block_registry.hpp>

// Recorded on both official servers (cracks): who sees the cracks of a dig,
// which numbers they get and when a dig takes them back.
namespace circuit::test::avatar {
namespace {
constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};
constexpr BlockPos target{1, 0, 2}, second{2, 0, 2};

struct Dig : Host {
    net::ConnId viewer{};
    std::size_t offset{};

    explicit Dig(const char* version) : Host(version, portal_rules, nullptr, 0, true) {
        join();
        tick();
        const auto peer = network.connect(bundle.protocol);
        viewer = peer->id();
        network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(viewer, play("accept_teleportation").varint(1).take());
        tick();
        // On the ground: a floating player digs five times slower.
        move(0.5);
        tick({place(target, blocks::stone()), place(second, blocks::stone())});
        seen();
    }
    void dig(int status, BlockPos at = target) {
        input(play("player_action").varint(status).position({at.x, at.y, at.z}).i8(1).varint(1).take());
    }
    BlockState dirt() const {
        const auto block = registry::find_block(bundle.schema.content_release, "dirt").value();
        return BlockState::registered(registry::block(block).default_state);
    }
    std::vector<Bytes> seen() { return selected(viewer, offset, {packet("block_destruction")}); }
    Bytes stage(int value, BlockPos at = target) const {
        return wire.block_destruction(sessions.find(id)->number, {at.x, at.y, at.z}, value);
    }
    void none(std::string_view why) { require(seen().empty(), why); }
    void only(const std::vector<Bytes>& expected, std::string_view why) {
        const auto got = seen();
        require(got == expected, std::format("{}: {} packets for {}, the last byte {}", why, got.size(), expected.size(),
                                             got.empty() || got.back().empty() ? -1 : std::to_integer<int>(got.back().back())));
    }
};

CIRCUIT_TEST("others see the cracks of a dig at the recorded ticks and the digger does not") {
    for (auto version : versions) {
        Dig h(version);
        h.selected({});
        h.dig(0);
        h.tick();
        const auto first = h.seen();
        require(first == std::vector<Bytes>{h.stage(0)}, "the first stage with the start");
        protocol::Reader in(first.front());
        require(in.varint().value() == (h.bundle.protocol == 769 ? 6 : 5) && in.varint().value() == h.sessions.find(h.id)->number,
                "packet and digger");
        require(in.position().value().x == target.x && in.u8().value() == 0 && !in.remaining(), "one byte of stage");
        // Bare hands on stone: 150 ticks, a tenth every fifteen.
        std::vector<int> ticks;
        for (int turn = 1; turn <= 44; ++turn) {
            h.tick();
            const auto now = h.seen();
            if (now.empty()) continue;
            ticks.push_back(turn);
            require(now == std::vector<Bytes>{h.stage(static_cast<int>(ticks.size()))}, "one step at a time");
        }
        require(ticks == std::vector<int>{14, 29, 44}, "ticks 14, 29 and 44");
        require(h.selected({h.packet("block_destruction")}).empty(), "the digger gets none");
    }
}

CIRCUIT_TEST("cancelling takes back both positions while another start and a distant cancel take back none") {
    for (auto version : versions) {
        Dig h(version);
        h.dig(1);
        h.tick();
        h.only({h.stage(-1)}, "a cancel without a dig");
        h.dig(0);
        h.tick();
        h.dig(0, second);
        h.tick();
        h.only({h.stage(0), h.stage(0, second)}, "the new position alone");
        h.dig(1);
        h.tick();
        h.only({h.stage(-1, second), h.stage(-1)}, "the dig and the named block");
        h.dig(0);
        h.tick();
        h.seen();
        h.command("tp Alice 20.5 0 0.5");
        h.tick();
        h.dig(1);
        // The client has not said that it stands there, so it digs as in the air.
        for (int i = 0; i < 80; ++i) h.tick();
        h.only({h.stage(1)}, "out of reach the cancel is ignored and the cracks grow");
    }
}

CIRCUIT_TEST("cracks end with the block and follow a replaced one") {
    for (auto version : versions) {
        Dig h(version);
        h.dig(0);
        h.tick();
        h.tick({place(target, blocks::air())});
        h.only({h.stage(0), h.stage(-1)}, "a vanished block");
        for (int i = 0; i < 20; ++i) h.tick();
        h.none("the dig is over");
        h.dig(0, second);
        for (int i = 0; i < 10; ++i) h.tick();
        h.only({h.stage(0, second)}, "stone so far");
        h.tick({place(second, h.dirt())});
        // Dirt takes 15 ticks: the eleventh of them shows 7.
        h.only({h.stage(7, second)}, "the new block counts from the old start");
    }
}

CIRCUIT_TEST("an unfinished dig shows every stage without a limit") {
    for (auto version : versions) {
        Dig h(version);
        h.tick({place(target, h.dirt())});
        h.dig(0);
        for (int i = 0; i < 31; ++i) h.tick();
        const auto all = h.seen();
        require(all.size() > 10 && all.back() == h.stage(20) && h.engine->block(level, target) == h.dirt(),
                "past ten, and the block stays");
        h.dig(2);
        h.tick();
        h.only({h.stage(-1)}, "a complete dig ends its cracks");
        require(h.engine->block(level, target)->is_air(), "broken");
        // A finish that comes early lets the server complete the dig.
        h.tick({place(target, h.dirt())});
        h.dig(0);
        h.tick();
        h.dig(2);
        for (int i = 0; i < 20; ++i) h.tick();
        const auto early = h.seen();
        require(!early.empty() && early.front() == h.stage(0) && early.back() == h.stage(10) &&
                    h.engine->block(level, target)->is_air(), "ends with ten and no removal");
    }
}

CIRCUIT_TEST("cracks reach a viewer less than 32 blocks from the corner of the block") {
    for (auto version : versions) {
        Dig h(version);
        for (const auto& [x, sees] : {std::pair{"32.9", true}, std::pair{"33.1", false}}) {
            h.command(std::string("tp Bob ") + x + " 0 2");
            h.tick();
            h.tick();
            h.seen();
            h.dig(0);
            h.tick();
            require(h.seen().size() == (sees ? 1u : 0u), x);
        }
    }
}

CIRCUIT_TEST("a walking player digs what both ends of the step reach") {
    for (auto version : versions) {
        Dig h(version);
        const auto moss = BlockState::registered(
            registry::block(registry::find_block(h.bundle.schema.content_release, "slime_block").value()).default_state);
        // From x 0.5 the sixth block is in reach, the seventh only after the step.
        constexpr BlockPos near{5, 0, 0}, far{6, 0, 0};
        h.tick({place(near, moss), place(far, moss)});
        require(!h.engine->block(level, near)->is_air() && !h.engine->block(level, far)->is_air(), "two blocks that break at once");
        require(h.sessions.find(h.id)->position.x == 0.5, std::format("starts at {}", h.sessions.find(h.id)->position.x));
        h.move(0.7);
        h.dig(0, near);
        h.dig(0, far);
        h.tick();
        require(h.engine->block(level, near)->is_air(), "the step and the dig share a tick");
        require(!h.engine->block(level, far)->is_air(), "the step alone does not extend the reach");
        h.move(0.9);
        h.dig(0, far);
        h.tick();
        require(h.engine->block(level, far)->is_air(), "once there, it does");
    }
}
} // namespace
} // namespace circuit::test::avatar
