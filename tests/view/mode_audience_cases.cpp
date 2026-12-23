// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {
constexpr PlayerKey alice_mode{0x40f5db53a47a33eeULL, 0xb1f6db0e20deded4ULL};
constexpr PlayerKey bob_mode{0x8e28915920343a16ULL, 0x96b99fa637848b3bULL};
constexpr PlayerKey carol_mode{0xf88bed65b990367dULL, 0xb3e947d677a8dda4ULL};

auto mode_peer(Host& h, PlayerKey key, std::string name) {
    auto peer = h.network.connect(h.bundle.protocol);
    h.network.admit({peer, {protocol::Uuid{key.hi, key.lo}.text(), std::move(name), false, {}}, "en_us", 2, 127, 1});
    h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
    return peer;
}

std::vector<int> mode_packets(const Host& h) {
    return {h.packet("player_abilities"), h.packet("player_info_update"), h.packet("game_event"), h.packet("system_chat")};
}

CIRCUIT_TEST("adventure mode changes follow the two connected players' individual ability and feedback packets") {
    constexpr PlayerKey other{0x1316d40ca081306eULL, 0x9e2770f5cb544c20ULL};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, true);
        const auto a = mode_peer(h, alice_mode, "alice");
        const auto b = mode_peer(h, other, "Other");
        h.id = a->id();
        h.tick();
        h.command("gamemode creative");
        h.tick();
        const std::array ids{h.id, b->id()};
        std::size_t read[2]{};
        for (int i = 0; i < 2; ++i) h.selected(ids[i], read[i], {});
        const auto types = mode_packets(h);
        // Length-prefixed bodies per command and then per recipient.
        const auto append = [](Bytes& trace, const auto& frames) {
            for (const auto& packet : frames) {
                auto n = static_cast<std::uint32_t>(packet.size());
                for (int shift : {24, 16, 8, 0}) trace.push_back(static_cast<std::byte>(n >> shift));
                trace.insert(trace.end(), packet.begin(), packet.end());
            }
        };
        Bytes trace;
        const auto apply = [&](std::string_view command, int changes, int issuer, int target) {
            const auto first = h.queue.next_admission();
            h.command(command);
            h.tick();
            require(h.queue.next_admission() == first + changes, command);
            require(h.engine->player(alice_mode)->avatar->game_mode == issuer &&
                    h.engine->player(other)->avatar->game_mode == target, "the confirmed player states match the replies");
            for (int i = 0; i < 2; ++i) {
                const auto frames = h.selected(ids[i], read[i], types);
                if (!changes && target == 0 && issuer == 2) require(frames.empty(), "no duplicate reply");
                append(trace, frames);
            }
        };
        apply("gamemode adventure", 1, 2, 0);
        apply("gamemode adventure", 0, 2, 0);
        apply("gamemode adventure Other", 1, 2, 2);
        apply("gamemode survival @a[gamemode=adventure]", 2, 0, 0);
        apply("gamemode creative @a[gamemode=!survival]", 0, 0, 0);
        apply("gamemode creative", 1, 1, 0);
        constexpr std::string_view hash[]{
            "e5794eb5c35b3ad87f5ec27522efd074a44e4f33a5c3048c3adf2ec5d2eaa93e",
            "3cb71cf4a330c483f38be67f8313911f78135490d96f52dd9e80e69cd030b62e"
        };
        require(storage::sha256_hex(trace) == hash[h.bundle.protocol == 772], "both recipients in command order");

        Host guest(game, portal_rules);
        guest.join();
        guest.tick();
        guest.selected({});
        const auto admission = guest.queue.next_admission();
        guest.command("gamemode adventure");
        guest.tick();
        Bytes denied;
        append(denied, guest.selected(mode_packets(guest)));
        constexpr std::string_view refused[]{
            "e1d10e7ffd97655726ba43d230489f6116a161dfe407abef4928cc3a6c7d832e",
            "d65831280a5742e821190d0654bfc9e139f3da8f6abdbbe783212bad76ee1385"
        };
        require(guest.queue.next_admission() == admission && guest.engine->player(player)->avatar->game_mode == 0 &&
                storage::sha256_hex(denied) == refused[h.bundle.protocol == 772], "hidden mode root and no admission");
    }
}

CIRCUIT_TEST("adventure requires v15 and enough room for all selected players") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host legacy(game, player_rules, nullptr, 1, true);
        legacy.join();
        legacy.tick();
        const auto prior = legacy.queue.next_admission();
        legacy.command("gamemode adventure");
        legacy.command("gamemode survival @a[gamemode=!adventure]");
        legacy.tick();
        require(legacy.queue.next_admission() == prior && legacy.engine->player(player)->avatar->game_mode == 1,
                "neither the new mode nor its negative filter can change an old player");

        Host current(game, portal_rules, nullptr, 0, true);
        current.join();
        const auto bob = mode_peer(current, bob_mode, "bob");
        current.tick();
        const auto initial = current.queue.next_admission();
        current.queue = CommandQueue(1, initial);
        current.command("gamemode adventure @a");
        current.sessions.process(current.network, current.out, *current.engine);
        require(!current.queue.size() && current.queue.next_admission() == initial &&
                !current.sessions.find(current.id)->profile.game_mode &&
                !current.sessions.find(bob->id())->profile.game_mode, "preflight the entire group");
        current.command("gamemode adventure");
        current.sessions.process(current.network, current.out, *current.engine);
        const auto entries = current.queue.drain();
        require(entries.size() == 1 && contracts::get<PlayerMode>(entries.front().body) == PlayerMode{player, 2, true},
                "use the distinct v15 operation even when writing only one target");
    }
}

CIRCUIT_TEST("game mode groups project each changed player in order and skip unchanged selections") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, true, {}, false, 3);
        const auto a = mode_peer(h, alice_mode, "alice");
        h.id = a->id();
        const auto b = mode_peer(h, bob_mode, "bob");
        const auto c = mode_peer(h, carol_mode, "carol");
        h.tick();
        h.command("gamemode creative");
        h.command("tp bob 1.5 0 0.5");
        h.command("tp carol -2.5 0 0.5");
        h.tick();
        for (auto id : {b->id(), c->id()}) h.network.receive(id, h.play("accept_teleportation").varint(2).take());
        h.tick();
        const auto ids = std::array{h.id, b->id(), c->id()};
        std::size_t cursor[3]{};
        for (int i = 0; i < 3; ++i) h.selected(ids[i], cursor[i], {});
        const auto types = mode_packets(h);
        // Offline operator controls, concatenated in command and recipient
        // order with a four-byte big-endian length per uncompressed body.
        Bytes trace;
        const auto save = [&](const auto& frames) {
            for (const auto& body : frames) {
                const auto n = static_cast<std::uint32_t>(body.size());
                for (int shift : {24, 16, 8, 0}) trace.push_back(static_cast<std::byte>(n >> shift));
                trace.insert(trace.end(), body.begin(), body.end());
            }
        };
        struct Step { const char* command; int changed; };
        constexpr Step sequence[] = {
            {"gamemode creative @a", 2},
            {"gamemode creative @a", 0},
            {"gamemode survival @a[name=!bob]", 2},
            {"gamemode spectator @a[name=!alice]", 2},
            {"gamemode spectator @a[gamemode=spectator]", 0},
            {"gamemode creative @a[name=absent]", 0},
            {"gamemode creative @a[gamemode=spectator]", 2},
            {"gamemode survival", 0},
            {"gamemode creative @s", 1},
            {"gamemode survival @a[sort=furthest,limit=2]", 2},
            {"gamemode creative @a[sort=nearest,limit=2]", 1},
            {"gamemode survival @a", 2},
            {"gamemode spectator @a", 3},
            {"gamemode spectator @a", 0},
            {"gamemode survival @a", 3},
            {"gamemode creative @a[name=!alice]", 2},
            {"gamemode spectator @a[gamemode=survival]", 1},
            {"gamemode creative @s", 1},
            {"gamemode survival @a", 3}
        };
        for (const auto& step : sequence) {
            const auto admission = h.queue.next_admission();
            h.command(step.command);
            h.tick();
            require(h.queue.next_admission() == admission + step.changed, step.command);
            for (int i = 0; i < 3; ++i) {
                const auto frames = h.selected(ids[i], cursor[i], types);
                require(frames.empty() == (!step.changed && (i || std::string_view(step.command) != "gamemode creative @a[name=absent]")),
                        "only the empty selection reports a failure");
                save(frames);
            }
        }
        constexpr std::string_view hash[] = {
            "1d3a638dee33afeba658cb050a90b65e028c9c91dc6e9b965457279cf9a77758",
            "cd66d0ddc233c1596a46414846c2d19955681e4316c660f4b85907620dadae6e"
        };
        require(storage::sha256_hex(trace) == hash[h.bundle.protocol == 772], "all observers, inline receipt order and ability flags");
        for (auto key : {alice_mode, bob_mode, carol_mode})
            require(h.engine->player(key)->avatar->game_mode == 0, "final survival mode");
    }
}

CIRCUIT_TEST("group mode capacity and delayed acknowledgements preserve the initiating connection") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 1, true);
        h.join();
        auto b = mode_peer(h, bob_mode, "bob");
        h.tick();
        h.selected({});
        std::size_t seen{};
        h.selected(b->id(), seen, {});
        const auto first = h.queue.next_admission();
        h.queue = CommandQueue(1, first);
        h.command("gamemode survival @a");
        h.command("gamemode adventure @a");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto types = mode_packets(h);
        require(!h.queue.size() && h.queue.next_admission() == first && h.selected(types).empty() &&
                h.selected(b->id(), seen, types).empty() && h.sessions.find(b->id())->profile.game_mode == 1,
                "full group required before any display or queue change");
        h.command("gamemode survival @s");
        h.tick();
        h.selected({});
        h.selected(b->id(), seen, {});
        h.command("gamemode survival @a[limit=2]");
        h.tick();
        require(h.engine->player(player)->avatar->game_mode == 0 && h.engine->player(bob_mode)->avatar->game_mode == 0 &&
                    h.queue.next_admission() == first + 2, "only changed players consume capacity");

        h.queue = CommandQueue(16, first + 2);
        h.command("gamemode creative @a");
        h.sessions.process(h.network, h.out, *h.engine);
        h.network.leave(h.id);
        const auto next = mode_peer(h, player, "Alice");
        h.tick();
        std::size_t fresh{};
        const auto chats = h.selected(next->id(), fresh, {h.packet("system_chat")});
        require(next->id().slot == h.id.slot && next->id().generation != h.id.generation &&
                std::ranges::none_of(chats, [](const auto& frame) {
                    return std::string_view(reinterpret_cast<const char*>(frame.data()), frame.size()).contains("gamemode.success");
                }), "a new session cannot inherit operator receipts");
    }
}

CIRCUIT_TEST("mode changes in a frozen batch still project early but confirm only after the verdict") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true);
        h.join();
        auto b = mode_peer(h, bob_mode, "bob");
        h.tick();
        h.selected({});
        std::size_t seen{};
        h.selected(b->id(), seen, {});
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.command("gamemode creative @a");
        h.sessions.process(h.network, h.out, *h.engine);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto types = mode_packets(h);
        const auto early = h.selected(types);
        require(early.size() == 5 && h.selected(b->id(), seen, types).size() == 5 &&
                    h.engine->player(player)->avatar->game_mode == 0, "ability, mode and roster projection during freeze");
        h.tick();
        require(h.selected(types).size() == 2 && h.selected(b->id(), seen, types).size() == 1 &&
                    h.engine->player(bob_mode)->avatar->game_mode == 1, "the step commits both updates and releases replies");
        h.command("kill bob");
        h.tick();
        h.selected({});
        h.selected(b->id(), seen, {});
        h.command("gamemode spectator bob");
        h.tick();
        const auto rejected = h.selected(b->id(), seen, {h.packet("system_chat"), h.packet("game_event")});
        require(h.selected({h.packet("system_chat")}).empty() &&
                    rejected == std::vector<Bytes>{h.wire.game_event(3, 1)} &&
                    h.sessions.find(b->id())->profile.game_mode == 1,
                "a rejected change to a dead player confirms only the actual mode");
    }
}
} // namespace
} // namespace circuit::test::avatar
