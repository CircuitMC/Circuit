// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("personal spawn declarations follow the active operator capability and rule set") {
    // The world spawn command shares the switch. Every node of the last two
    // trees of a release matches its official commands report.
    constexpr std::string_view hashes[2][4] = {
        {
            "4b190bdb097325ec5e610dcbd22057f5e67200ab4fca821756fd6549f70e6b78",
            "48516805b528321408c7646461e3732b7a98d8fa4079bc2705fba48deeaff69b",
            "3a77ef7aa78a4be7b99456b331f5ce44ac43e4f17c399c93ed5335207322a5ac",
            "a5f9bd237719741987da215151ba52c8cd616221845031e067f84bc5bb1ef214"
        }, {
            "453414090aa86a6fa02ac6c19a3aa72cf303e7623f709a841926baaed346cca5",
            "96f3c9e736487f84caddd4cd2a6f36fb40373a1ebc1dfcef45af7cc5ac8e2347",
            "9ca74b0d0ebdd86948b75faf75f3ba9097e5ebee887d66ec269146ce36a7230b",
            "5461347fa56e4a22e92b35fc7c265278e5d6b85dd2350ccc0ac61b9f08a2fbe2"
        }
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            const bool active = rules == portal_rules;
            for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
                const auto hidden = view::operator_menu(bundle, level, true, true, {.effects = true});
                const auto menu = view::operator_menu(bundle, level, true, true, {.effects = true, .spawnpoint = true});
                require(!personal_spawn_command(*hidden.help) && personal_spawn_command(*menu.help) == active &&
                        command_usage(*menu.help, "spawnpoint").has_value() == active &&
                        !command_usage(*hidden.help, "spawnpoint"), "menu and help agree");
                require(storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][2 * active + level.has_value()],
                        "independent raw trees with and without difficulty");
            }
        }
    }
}

constexpr PlayerKey alice{0x40f5db53a47a33eeULL, 0xb1f6db0e20deded4ULL};
constexpr PlayerKey other{0x1316d40ca081306eULL, 0x9e2770f5cb544c20ULL};

struct SpawnHost {
    Host h;
    view::Sessions sessions;
    net::ConnId recipient;
    std::size_t read{};

    net::ConnId connect(PlayerKey key, std::string name, bool verified = false) {
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{key.hi, key.lo}.text(), std::move(name), verified, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        return peer->id();
    }
    SpawnHost(const char* version, std::string_view rules = portal_rules, bool allowed = true, bool enabled = true,
              bool verified = false)
        : h(version, rules), sessions(h.bundle, [&] {
            view::Sessions::Config config{20, 2, 1, 64, 1000, [](const net::Identity& who) {
                return Vec3{who.name == "alice" ? -3.25 : 7.5, -60, 6.5};
            }};
            const auto menu = view::operator_menu(h.bundle, 2, true, true, {.spawnpoint = enabled});
            config.allow_local_commands = allowed;
            config.local_command_tree = h.out.share(menu.packet);
            config.command_help = menu.help;
            return config;
        }(), h.queue) {
        sessions.restore(h.engine->dump());
        h.id = connect(alice, "alice");
        recipient = connect(other, "Other", verified);
        process();
        commit();
        h.input(h.play("move_player_rot").f32(35).f32(0).u8(1).take());
        process();
        commit();
        h.selected({});
        h.selected(recipient, read, {});
    }
    void process() {
        sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
    }
    void commit() {
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
    }
    auto replies() { return h.selected({h.packet("system_chat")}); }
};

struct Scenario {
    std::string_view command;
    unsigned targets{}; // one bit per player in join order
    BlockPos point{};
    float angle{};
    DimensionId dimension{level};
};

void check_spawn(const char* version, std::span<const Scenario> examples, std::string_view digest) {
    SpawnHost test(version);
    auto& h = test.h;
    protocol::Writer replies;
    constexpr std::array players{alice, other};
    std::optional<gameplay::RespawnPoint> expected[2];
    for (const auto& example : examples) {
        h.command(example.command);
        const auto first = h.queue.next_admission();
        test.process();
        std::vector<SetPlayerSpawn> writes;
        for (std::size_t i = 0; i < players.size(); ++i) {
            if (!(example.targets & (1u << i))) continue;
            writes.push_back({players[i], example.point, example.angle});
            expected[i] = gameplay::RespawnPoint{example.dimension, example.point, example.angle, true};
        }
        std::size_t at{};
        require(h.queue.size() == writes.size() && h.queue.next_admission() == first + writes.size() &&
                h.queue.all_pending([&](auto id, const auto& body, auto dimension) {
                    const auto* point = contracts::get_if<SetPlayerSpawn>(&body);
                    return point && dimension == example.dimension && id == first + at && *point == writes[at++];
                }), example.command);
        if (!writes.empty()) {
            require(test.replies().empty(), "a pending write is not a verdict");
            test.commit();
        }
        const auto messages = test.replies();
        replies.i32(static_cast<std::int32_t>(messages.size()));
        for (const auto& packet : messages) replies.i32(static_cast<std::int32_t>(packet.size())).raw(packet);
        require(h.selected(test.recipient, test.read, {h.packet("system_chat")}).empty(), "sender-only reply");
        for (std::size_t i = 0; i < players.size(); ++i)
            require(h.engine->player(players[i])->avatar->respawn == expected[i], example.command);
    }
    require(storage::sha256_hex(replies.take()) == digest, "operator feedback including context, in command order");
}

// Two offline players with the source at (-3.25, -60, 6.5), yaw 35.
// Compare all observed writes, both players' state after each request,
// and unframed messages (32-bit big-endian count, then length and bytes).
CIRCUIT_TEST("personal spawn uses the source block and dimension, including local coordinates and repeated sets") {
    constexpr Scenario examples[]{
        {"spawnpoint", 1, {-4, -60, 6}, 0},
        {"spawnpoint @s", 1, {-4, -60, 6}, 0},
        {"spawnpoint Other", 2, {-4, -60, 6}, 0},
        {"spawnpoint @a", 3, {-4, -60, 6}, 0},
        {"spawnpoint @a ~1 ~ ~-2", 3, {-3, -60, 4}, 0},
        {"spawnpoint Other -7 70 3", 2, {-7, 70, 3}, 0},
        {"spawnpoint Other -7 70 3 450", 2, {-7, 70, 3}, 90},
        {"spawnpoint Other -7 70 3 450", 2, {-7, 70, 3}, 90},
        {"spawnpoint @s -7 70 3 ~-90", 1, {-7, 70, 3}, -55},
        {"spawnpoint @s ^1 ^ ^2 ~", 1, {-4, -60, 8}, 35},
        {"spawnpoint @a[name=nobody]"},
        {"spawnpoint Missing"},
        {"spawnpoint @s 1 2"},
        {"spawnpoint @s 0 350 0", 1, {0, 350, 0}, 0},
        {"spawnpoint @s 30000000 60 0"},
        {"spawnpoint @s 1.5 60 2"},
        {"spawnpoint @s ~ ~ ~ 1 extra"},
        {"spawnpoint @s ~ ~ ~ -270", 1, {-4, -60, 6}, 90},
        {"execute in minecraft:the_nether run spawnpoint @a", 3, {-1, -60, 0}, 0, DimensionId::the_nether},
        {"execute in minecraft:the_nether run spawnpoint @s ~ 64 ~ -270", 1, {-1, 64, 0}, 90, DimensionId::the_nether},
        {"spawnpoint Other -7 -60 3 450", 2, {-7, -60, 3}, 90},
    };
    check_spawn("java-1.21.4", examples, "914d2df754fabe308d45bfa409d46c5dc14502734c61139f7b2ff5b0408638f9");
    check_spawn("java-1.21.8", examples, "f637d7515f7cbca7c05ef8ac3f1032de8f3a588d7d538a9a5cbc07d132f3e561");
}

CIRCUIT_TEST("personal spawn validates block bounds independently of build and packed position limits") {
    constexpr Scenario examples[]{
        {"spawnpoint Other -7 -20000001 3 180"},
        {"spawnpoint Other -7 -20000000 3 180", 2, {-7, -20000000, 3}, -180},
        {"spawnpoint Other -7 -19999999 3 180", 2, {-7, -19999999, 3}, -180},
        {"spawnpoint Other -7 19999999 3 180", 2, {-7, 19999999, 3}, -180},
        {"spawnpoint Other -7 20000000 3 180"},
        {"spawnpoint Other -7 20000001 3 180"},
        {"spawnpoint Other -7 -2147483648 3 180"},
        {"spawnpoint Other -7 2147483647 3 180"},
        {"spawnpoint Other -7 -2048 3 180", 2, {-7, -2048, 3}, -180},
        {"spawnpoint Other -7 -2049 3 180", 2, {-7, -2049, 3}, -180},
        {"spawnpoint Other -7 2047 3 180", 2, {-7, 2047, 3}, -180},
        {"spawnpoint Other -7 2048 3 180", 2, {-7, 2048, 3}, -180},
        {"spawnpoint Other -30000000 70 3 -540", 2, {-30000000, 70, 3}, -180},
        {"spawnpoint Other -30000001 70 3"},
        {"spawnpoint Other 29999999 70 3", 2, {29999999, 70, 3}, 0},
        {"spawnpoint Other -7 350 3 ~-90", 2, {-7, 350, 3}, -55},
    };
    check_spawn("java-1.21.4", examples, "06c422c5ba2c24d5a0cef3ec66d59834a9265817d6c7f9268e91478d4e2e4408");
    check_spawn("java-1.21.8", examples, "ca38a28ba77a8913c533da195c18ea3d5b9b31cb792ddb64309b9ce9c5674f98");
}

CIRCUIT_TEST("personal spawn preflights all selected profiles, syntax and queue capacity") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto refuse = [&](SpawnHost& test, std::string_view command) {
            const auto first = test.h.queue.next_admission();
            test.h.command(command);
            test.process();
            require(!test.h.queue.size() && first == test.h.queue.next_admission(), command);
        };
        for (int i = 0; i < 4; ++i) {
            SpawnHost test(version, i == 0 ? player_rules : portal_rules, i != 1, i != 2, i == 3);
            refuse(test, "spawnpoint @a");
            refuse(test, "execute in minecraft:the_end run spawnpoint @a");
        }
        SpawnHost test(version);
        for (auto input : {"spawnpoint @s ^ ^ ~", "spawnpoint @s ~ ~ ~ NaN", "spawnpoint @s ~ ~ ~ ~1e9",
                           "spawnpoint @s 1 2 3 -", "spawnpoint @s ~ ~99999999999999 ~",
                           "spawnpoint @s -0.5 0 0", "spawnpoint @s 0 0 30000000", "spawnpoint @s 0 0 -30000001",
                           "execute in other:world run spawnpoint @s"})
            refuse(test, input);
        test.h.queue = CommandQueue(1, test.h.queue.next_admission());
        refuse(test, "spawnpoint @a");
        test.h.command("spawnpoint other ~-0.75 ~1.5 ~0.75 -360");
        test.process();
        require(test.h.queue.size() == 1 && test.h.queue.all_pending([](auto, const auto& body, auto) {
            const auto* point = contracts::get_if<SetPlayerSpawn>(&body);
            return point && *point == SetPlayerSpawn{other, {-4, -59, 7}, 0} && !std::signbit(point->angle);
        }), "negative zero is normalized before validation");
    }
}

CIRCUIT_TEST("a personal spawn reply belongs to the requesting connection and follows all verdicts") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        SpawnHost test(version);
        auto& h = test.h;
        h.command("spawnpoint Other 8 64 -1");
        test.process();
        const auto original = h.id;
        h.network.leave(original);
        h.id = test.connect({99, 43}, "next");
        h.read = 0;
        test.process();
        test.commit();
        require(original.slot == h.id.slot && original.generation != h.id.generation &&
                h.engine->player(other)->avatar->respawn &&
                h.engine->player(other)->avatar->respawn->position == BlockPos{8, 64, -1}, "slot reused after admission");
        for (const auto& packet : test.replies())
            require(!std::string_view(reinterpret_cast<const char*>(packet.data()), packet.size()).contains(
                "commands.spawnpoint.success"), "no old receipt for the replacement");
    }
}

CIRCUIT_TEST("a failed target prevents a group spawn success and keeps following replies ordered") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        SpawnHost test(version);
        auto& h = test.h;
        h.command("kill Other");
        h.command("spawnpoint @a 8 64 9");
        h.command("spawnpoint @s 10 64 7");
        test.process();
        require(test.replies().empty(), "all three await execution");
        test.commit();
        const auto packets = test.replies();
        const auto text = [&](unsigned i) {
            return std::string_view(reinterpret_cast<const char*>(packets[i].data()), packets[i].size());
        };
        require(packets.size() == 4 && text(1).contains("commands.kill.success.single") &&
                text(2).contains("Could not set all personal spawn points") &&
                text(3).contains("commands.spawnpoint.success.single"), "death, kill, rejected group and single success");
        require(h.engine->player(other)->avatar->living.dead && !h.engine->player(other)->avatar->respawn &&
                h.engine->player(alice)->avatar->respawn &&
                h.engine->player(alice)->avatar->respawn->position == BlockPos{10, 64, 7}, "only living targets changed");
        test.commit();
        require(test.replies().empty(), "no replayed notice");
    }
}

} // namespace
} // namespace circuit::test::avatar
