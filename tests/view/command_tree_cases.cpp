// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {

// Project the earlier declarations by pruning roots and their descendants. This
// keeps both previously verified hashes meaningful as the tree grows.
Bytes earlier_branches(const Bytes& packet, bool modern, bool difficulty, bool keep_sky = false) {
    protocol::Reader in(packet);
    const auto id = in.varint().value();
    const auto count = in.varint().value();
    require(id == (modern ? 16 : 17) && count == (modern ? 149 : 133) + (difficulty ? 5 : 0),
            "expanded operator declaration");
    struct Node {
        std::uint8_t flags{};
        std::vector<int> children;
        std::span<const std::byte> suffix;
        bool keep{};
        int index{-1};
    };
    std::vector<Node> graph(count);
    int index = 0, times = 0, durations = 0, positions = 0, blocks = 0;
    for (int i = 0; i < count; ++i) {
        auto& node = graph[i];
        node.flags = in.u8().value();
        const auto children = in.length(count).value();
        for (std::size_t j = 0; j < children; ++j) {
            const auto child = in.varint().value();
            require(child > i && child < count, "forward edge in the expanded tree");
            node.children.push_back(child);
        }
        const auto start = in.rest();
        if (!i) {
            require(!node.flags && children == (difficulty ? 7u : 6u), "expanded command roots");
            if (!keep_sky) node.children.resize(children - 2);
            node.children.erase(node.children.begin() + (difficulty ? 4 : 3)); // setblock
            node.children.erase(node.children.begin() + (difficulty ? 1 : 0)); // fill
            node.keep = true;
        } else {
            const auto name = in.string().value();
            if (node.flags == 2) {
                require(in.varint() == 8 && children == 1 && (name == "from" || name == "to" || name == "pos"),
                        "a block position followed by another argument");
                ++positions;
            } else if (node.flags == 6) {
                const auto parser = in.varint().value();
                if (parser == 12) {
                    require(!children && name == "block", "only the plain block placement leaf");
                    ++blocks;
                } else if (parser == (modern ? 43 : 42)) {
                    require(!children && (name == "time" || name == "duration") &&
                            in.i32() == (name == "time" ? 0 : 1), "minimum ticks for each time parser");
                    if (name == "time") ++times;
                    else ++durations;
                } else if (parser == 3) {
                    const auto bounds = in.u8().value();
                    if (bounds) require(bounds == 3 && in.i32() == 0 && in.i32() == 32, "bounded rule");
                } else require(parser == 0 || parser == 9, "boolean or column");
            }
        }
        node.suffix = start.first(start.size() - in.remaining());
        if (node.keep) {
            node.index = index++;
            for (int child : node.children) graph[child].keep = true;
        }
    }
    require(positions == 3 && blocks == 2, "both placement paths");
    require(times == 2 && durations == 3 && in.varint() == 0 && !in.remaining(), "distinct leaves and complete graph");
    protocol::Writer previous;
    previous.varint(id).varint(index);
    for (const auto& node : graph) {
        if (!node.keep) continue;
        previous.u8(node.flags).varint(static_cast<int>(node.children.size()));
        for (int child : node.children) previous.varint(graph[child].index);
        previous.raw(node.suffix);
    }
    return previous.varint(0).take();
}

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

void exercise(const char* version, bool enabled, bool supplied, bool targets = false) {
    Host h(version, player_rules);
    view::Sessions::Config config{2, 2, 1, 64, 1000, start};
    config.allow_local_commands = enabled;
    if (supplied) config.local_command_tree = h.out.share(view::local_command_tree(h.bundle, {}, false, targets));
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
    if (enabled && supplied && targets) {
        require(joined.front() == view::local_command_tree(h.bundle, {}, false, true) &&
                joined.front() != view::local_command_tree(h.bundle), "expanded player grammar only when requested");
    } else if (enabled && supplied) {
        const bool modern = h.bundle.protocol == 772;
        require(storage::sha256_hex(joined.front()) == (modern
            ? "19e10381213170aaf0f690dbd6e9ea450acb08039f935c66ce2657d0a06b1e19"
            : "00d90b91a7cb3bee7f8dd67133db093693414eacaa3bc35f094203c8f82b4af5"),
            "official projection with basic setblock and fill");
        require(storage::sha256_hex(earlier_branches(joined.front(), modern, false, true)) == (modern
            ? "cfdc08d2785ec74cb2a82c17cde7f65ee6477b3693e3c992b70020dc4a0e32d0"
            : "47ba80543e86fd4644ea88d60508e6e59ab7108eb6b34aa09a258e78eacb83d4"),
            "official four branches in order with time and weather, sharing day only in 769");
        check_tree(earlier_branches(joined.front(), modern, false), modern);
        const auto full = view::local_command_tree(h.bundle, 1);
        const auto previous = earlier_branches(full, modern, true, true);
        require(storage::sha256_hex(previous) == (modern
            ? "57bbbf2b8911bbe8e0a1d6b9a6dca9e46bc728625b11ec37bec310a79039a13d"
            : "85478c7b69c00cf39ddfd7b38bf6bacbae7c0637760190a6dfd950b5b9f0b899"),
            "prior five-branch declaration");
        for (auto rules : {std::string_view{"circuit-reference-rules-v12"}, identity_rules}) {
            const auto& old = **BundleRegistry::select_for_replay(version, rules);
            require(view::local_command_tree(old, 1) == previous &&
                    view::local_command_tree(old) == earlier_branches(joined.front(), modern, false, true),
                    "legacy command declarations remain unchanged");
        }
        require(storage::sha256_hex(earlier_branches(full, modern, true)) == (modern
            ? "109c9e35cf7772ee44b7bbe6a042c1df2bd8745547bf46059b0aab07130f009c"
            : "c36ddb3abce59dac148a59a52e178b0712a1acc1fd16d15e1ffb39402eee46c3"),
            "original difficulty, forceload and gamerule projection");
    } else require(joined.front() == h.wire.empty_commands(), "empty tree without both permission and declarations");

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

CIRCUIT_TEST("player command declarations require permission and repeat on respawn") {
    for (auto version : {"java-1.21.4", "java-1.21.8"})
        for (bool enabled : {false, true})
            for (bool supplied : {false, true}) exercise(version, enabled, supplied, true);
}

} // namespace
} // namespace circuit::test::avatar
