// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {

// Official operator packets with only the forceload and gamerule branches.
// Preserve node and edge order, renumbering retained nodes consecutively.
void check_tree(const Bytes& packet, bool modern) {
    protocol::Reader reader(packet);
    const auto count = modern ? 122 : 107;
    require(reader.varint() == (modern ? 16 : 17) && reader.varint() == count, "commands id and node count");
    int columns = 0, booleans = 0, integers = 0, bounded = 0;
    for (int i = 0; i < count; ++i) {
        const auto flags = reader.u8().value();
        const auto children = reader.varint().value();
        require(children >= 0 && children < count, "valid child count");
        for (int j = 0; j < children; ++j) {
            const auto child = reader.varint().value();
            require(child > i && child < count, "forward edge inside the projection");
        }
        if (!i) {
            require(!flags && children == 2, "only the two declared commands");
            continue;
        }
        const auto name = reader.string().value();
        if (i <= 2) {
            require(name == (i == 1 ? "forceload" : "gamerule") && flags == (modern ? 33 : 1),
                    "ordered local commands and protocol-specific restriction flag");
            continue;
        }
        if (flags == 1 || flags == 5) continue;
        require(flags == 6, "executable argument without redirects or custom suggestions");
        switch (reader.varint().value()) {
        case 9:
            require(name == "from" || name == "to" || name == "pos", "column position");
            ++columns;
            break;
        case 0:
            require(name == "value" && !children, "boolean rule");
            ++booleans;
            break;
        case 3:
            require(name == "value" && !children, "integer rule");
            ++integers;
            if (const auto bounds = reader.u8().value()) {
                require(bounds == 3 && reader.i32() == 0 && reader.i32() == 32, "spawnChunkRadius bounds");
                ++bounded;
            }
            break;
        default: require(false, "unexpected argument parser");
        }
    }
    require(columns == 5 && booleans == (modern ? 44 : 41) && integers == (modern ? 11 : 2) && bounded == 1,
            "769 shares the unbounded integer argument, 772 has one per rule");
    require(reader.varint() == 0 && !reader.remaining(), "root index and end of packet");
    require(storage::sha256_hex(packet) == (modern
        ? "af5157058dbadc114f6deb9028cb84114499e45873fc472e9f7f2a7edf0a9ceb"
        : "b8e38eb0914e93c67c2c24f6512cd4dc023fdd38e97affef843b1acafc12157f"),
        "all literals, flags, edges, parsers and properties match the official projection");
}

void exercise(const char* version, bool enabled, bool supplied) {
    Host h(version, player_rules);
    view::Sessions::Config config{2, 2, 1, 64, 1000, start};
    config.allow_local_commands = enabled;
    if (supplied) config.local_command_tree = h.out.share(view::local_command_tree(h.bundle));
    view::Sessions sessions(h.bundle, std::move(config), h.queue);
    sessions.restore(h.engine->dump());
    const auto tick = [&] {
        sessions.process(h.network, h.out, *h.engine);
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
    };
    h.join();
    tick();
    const auto joined = h.selected({h.packet("commands")});
    require(joined.size() == 1, "one command tree on join");
    if (enabled && supplied) check_tree(joined.front(), h.bundle.protocol == 772);
    else require(joined.front() == h.wire.empty_commands(), "empty tree without both permission and declarations");

    h.command("gamerule randomTickSpeed 11");
    tick();
    require(h.engine->dump().game_rules.contains("randomTickSpeed") == enabled, "execution depends only on permission");
    h.queue.admit(PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}).value();
    tick();
    h.input(h.play("client_command").varint(0).take());
    tick();
    require(!h.engine->player(player)->avatar->living.dead && h.selected({h.packet("commands")}) == joined,
            "send the same command tree exactly once on respawn");
}

CIRCUIT_TEST("command tree projects the official local branches on join and respawn") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) exercise(version, true, true);
}

CIRCUIT_TEST("command tree remains empty for unauthorized and execution-only sessions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        exercise(version, false, false);
        exercise(version, false, true);
        exercise(version, true, false);
    }
}

} // namespace
} // namespace circuit::test::avatar
