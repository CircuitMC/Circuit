// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {
constexpr PlayerKey bob{0x8e28915920343a16ULL, 0x96b99fa637848b3bULL};
constexpr PlayerKey carol{0xf88bed65b990367dULL, 0xb3e947d677a8dda4ULL};

struct DefaultHost {
    Host h;
    view::Sessions sessions;

    DefaultHost(const char* game, std::string_view rules = portal_rules, bool allowed = true, bool enabled = true,
                std::uint8_t initial = 0, const WorldDump* saved = nullptr, bool force = false)
        : h(game, rules, saved), sessions(h.bundle, [&] {
            view::Sessions::Config config{6, 2, 1, 64, 1000, start, initial};
            auto menu = view::operator_menu(h.bundle, 2, true, false, {.default_mode = enabled});
            config.allow_local_commands = allowed;
            config.local_command_tree = h.out.share(menu.packet);
            config.command_help = menu.help;
            config.force_game_mode = force;
            return config;
        }(), h.queue) {
        sessions.restore(h.engine->dump());
    }
    net::ConnId connect(PlayerKey id, std::string name, bool verified = false) {
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{id.hi, id.lo}.text(), std::move(name), verified, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        return peer->id();
    }
    void begin(bool verified = false) {
        h.id = connect(player, "alice", verified);
        process();
        commit();
        h.selected({});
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

CIRCUIT_TEST("default game mode menu and adventure argument help follow the v15 operator scope") {
    // Independent projections of both full operator command packets.
    constexpr std::string_view hashes[2][2]{
        {"c085d5b8217c4abc78b16a4153527b7cd4bd14776b407649357cb9e161550f9e",
         "db6300f4f63b8e2c6714825221ea450b254145fb6392ab59f9418e2908a5f1e3"},
        {"1fb7f100f676e440ddb49b4d7927259829cef7e302931f89cd764260722bc128",
         "35103912cdd67b16ff6804678d8e2ff43da468a15ec4f28cedae19bc743fec21"}
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            for (std::optional<std::uint8_t> difficulty : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
                const auto plain = view::operator_menu(bundle, difficulty, true);
                const auto menu = view::operator_menu(bundle, difficulty, true, false, {.default_mode = true});
                require(!command_usage(*plain.help, "defaultgamemode") &&
                        command_usage(*menu.help, "defaultgamemode").has_value() == (rules == portal_rules),
                        "hidden without a v15 operator declaration");
                if (rules != portal_rules) {
                    require(menu.packet == plain.packet, "no extra legacy nodes");
                    continue;
                }
                require(storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][difficulty.has_value()] &&
                        command_usage(*menu.help, "defaultgamemode").value() ==
                            std::vector<std::string>{"/defaultgamemode <gamemode>"} &&
                        command_usage(*menu.help, "defaultgamemode adventure")->empty() &&
                        command_usage(*menu.help, "gamemode adventure").value() ==
                            std::vector<std::string>{"/gamemode adventure [<target>]"}, "declaration and help");
            }
        }
    }
}

// Big-endian i32 packet count, then i32 length and unframed body per message.
void append_replies(protocol::Writer& bytes, const std::vector<Bytes>& packets) {
    bytes.i32(static_cast<std::int32_t>(packets.size()));
    for (const auto& packet : packets) bytes.i32(static_cast<std::int32_t>(packet.size())).raw(packet);
}

CIRCUIT_TEST("default game mode matches sender feedback and does not change connected players") {
    struct Request { std::string_view command; int expected{-1}; };
    constexpr Request cases[]{
        {"defaultgamemode"}, {"defaultgamemode survival", 0}, {"defaultgamemode Creative"},
        {"defaultgamemode 1"}, {"defaultgamemode creative bob"}, {"defaultgamemode creative", 1},
        {"defaultgamemode creative", 1}, {"defaultgamemode adventure", 2}, {"defaultgamemode spectator", 3},
        {"defaultgamemode survival", 0}, {"defaultgamemode adventure", 2}, {"defaultgamemode"}
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DefaultHost t(game);
        auto& h = t.h;
        const auto guest = t.connect(bob, "bob");
        t.begin();
        std::size_t read{};
        h.selected(guest, read, {});
        protocol::Writer transcript;
        for (const auto& [command, expected] : cases) {
            const auto old = h.engine->globals().default_game_mode;
            const auto first = h.queue.next_admission();
            h.command(command);
            t.process();
            const bool accepted = expected >= 0;
            require(h.queue.size() == std::size_t(accepted) && h.queue.next_admission() == first + accepted &&
                    h.engine->globals().default_game_mode == old, command);
            if (accepted) {
                require(t.replies().empty() && h.queue.all_pending([&](auto, const CommandBody& body, auto dimension) {
                    return dimension == level && contracts::get<SetDefaultGameMode>(body).mode == expected;
                }), "a write waits for the simulation verdict");
                t.commit();
                require(h.engine->globals().default_game_mode == expected, command);
            }
            append_replies(transcript, t.replies());
            require(!h.engine->player(player)->avatar->game_mode && !h.engine->player(bob)->avatar->game_mode &&
                    h.selected(guest, read, {h.packet("system_chat"), h.packet("player_abilities"),
                                              h.packet("game_event"), h.packet("player_info_update")}).empty(),
                    "neither a targeted mode change nor a notification");
        }
        constexpr std::string_view hashes[]{
            "73bee6d38a036efaabfcf8f1a52f6cd87d12d42c5f0cd562ef9fd2081ecd10e2",
            "781940c32c128d10a0abb19d5d48b160413efd8498bd1f537c83128042ce7c9b"
        };
        require(storage::sha256_hex(transcript.take()) == hashes[h.bundle.protocol == 772], "including unchanged modes");

        DefaultHost guest_only(game, portal_rules, false);
        guest_only.begin();
        protocol::Writer denied;
        for (const auto command : {"defaultgamemode creative", "defaultgamemode"}) {
            guest_only.h.command(command);
            guest_only.process();
            require(!guest_only.h.queue.size(), "a guest cannot set the default");
            append_replies(denied, guest_only.replies());
        }
        constexpr std::string_view hidden[]{
            "99ff5221bb5671bab30593a96dc4db60eb78328f7b2e82ed90d31a3775b9b17d",
            "ebb54546474ed6264293de36df6dba67f317353b1a2d761993837a19518ec0cb"
        };
        require(storage::sha256_hex(denied.take()) == hidden[h.bundle.protocol == 772], "root hidden before parsing");
    }
}

CIRCUIT_TEST("new arrivals see earlier default writes while saved and same-batch reconnects keep their modes") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DefaultHost t(game, portal_rules, true, true, 1);
        auto& h = t.h;
        t.begin();
        require(h.engine->player(player)->avatar->game_mode == 1, "configuration fallback");
        h.command("defaultgamemode survival");
        h.command("defaultgamemode spectator");
        const auto b = t.connect(bob, "bob");
        h.command("defaultgamemode adventure");
        const auto c = t.connect(carol, "carol");
        t.process();
        require(t.sessions.find(b)->profile.game_mode == 3 && t.sessions.find(c)->profile.game_mode == 2 &&
                !h.engine->globals().default_game_mode, "use the last earlier admission for each new identity");
        std::size_t offset{};
        require(h.selected(b, offset, {h.packet("player_abilities")}) ==
                std::vector<Bytes>{h.wire.player_abilities(7, .05f, .1f)}, "spectator login abilities");
        t.commit();
        require(h.engine->player(bob)->avatar->game_mode == 3 && h.engine->player(carol)->avatar->game_mode == 2 &&
                h.engine->globals().default_game_mode == 2, "individual modes committed");
        h.network.leave(b);
        h.command("defaultgamemode survival");
        const auto again = t.connect(bob, "bob");
        t.process();
        require(t.sessions.find(again)->profile.game_mode == 3, "retained mode at the departure boundary");
        t.commit();
        const auto saved = h.engine->dump();
        DefaultHost restored(game, portal_rules, true, true, 3, &saved);
        const auto prior = restored.connect(carol, "carol");
        const auto fresh = restored.connect({3, 19}, "dave");
        restored.process();
        require(restored.sessions.find(prior)->profile.game_mode == 2 && !restored.sessions.find(fresh)->profile.game_mode,
                "persisted zero differs from an absent default");
    }
}

CIRCUIT_TEST("default game mode respects queue boundaries and connection generations") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DefaultHost t(game);
        auto& h = t.h;
        t.begin();
        const auto first = h.queue.next_admission();
        h.queue = CommandQueue(0, first);
        h.command("defaultgamemode creative");
        t.process();
        require(h.queue.next_admission() == first && t.replies().size() == 1, "failed admission reports a failure");
        h.queue = CommandQueue(50, first);
        require(h.queue.cancel(h.queue.admit(SetDefaultGameMode{2}).value()), "cancel a host write");
        const auto b = t.connect(bob, "bob");
        t.process();
        require(!t.sessions.find(b)->profile.game_mode, "failed and cancelled writes are absent");
        t.commit();
        h.command("defaultgamemode adventure");
        t.process();
        h.network.leave(h.id);
        const auto replacement = t.connect(player, "alice");
        t.process();
        require(replacement.slot == h.id.slot && replacement.generation != h.id.generation, "changed generation");
        std::size_t read{};
        h.selected(replacement, read, {});
        t.commit();
        require(h.engine->globals().default_game_mode == 2 &&
                h.selected(replacement, read, {h.packet("system_chat")}).empty(), "no reply to a later connection");

        for (int refusal : {0, 1, 2}) {
            DefaultHost denied(game, refusal == 0 ? player_rules : portal_rules, true, refusal != 1);
            denied.begin(refusal == 2);
            denied.h.command("defaultgamemode spectator");
            denied.process();
            require(!denied.h.queue.size(), "old rules, disabled menu or authenticated identity");
        }
        bool threw = false;
        try { DefaultHost legacy(game, player_rules, true, true, 3); }
        catch (const std::invalid_argument&) { threw = true; }
        require(threw, "legacy configuration still rejects a spectator default");
    }
}

CIRCUIT_TEST("force game mode reapplies an unchanged default and confirms the group in login order") {
    constexpr std::array players{
        PlayerKey{0x40f5db53a47a33eeULL, 0xb1f6db0e20deded4ULL}, bob, carol,
        PlayerKey{0xc2583fbf5ec93d18ULL, 0xb0b19b4ceaff58d6ULL},
        PlayerKey{0xdfb32744b9323aefULL, 0x984dacbd34578003ULL}};
    constexpr std::array names{"alice", "bob", "carol", "dave", "eve"};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DefaultHost t(game, portal_rules, true, true, 1, nullptr, true);
        auto& h = t.h;
        std::array<net::ConnId, players.size()> ids;
        std::array<std::size_t, players.size()> read{};
        for (std::size_t i = 0; i < players.size(); ++i) ids[i] = t.connect(players[i], names[i]);
        h.id = ids.front();
        t.process();
        t.commit();
        const auto types = std::vector{h.packet("player_abilities"), h.packet("player_info_update"),
                                       h.packet("game_event"), h.packet("system_chat")};
        protocol::Writer transcript;
        for (bool repeated : {false, true}) {
            if (repeated) {
                h.command("gamemode survival bob");
                t.process();
                t.commit();
                require(h.engine->player(bob)->avatar->game_mode == 0, "personal change");
            }
            for (std::size_t i = 0; i < players.size(); ++i) h.selected(ids[i], read[i], {});
            h.command("defaultgamemode adventure");
            t.process();
            std::size_t index{};
            require(h.queue.all_pending([&](auto, const CommandBody& body, auto dimension) {
                if (dimension != level) return false;
                if (!index++) return contracts::get<SetDefaultGameMode>(body).mode == 2;
                const auto target = repeated ? bob : players.at(index - 2);
                return contracts::get<PlayerMode>(body) == PlayerMode{target, 2, false, true};
            }) && index == (repeated ? 2 : 6), "one global change followed by just the affected players");
            for (std::size_t i = 0; i < players.size(); ++i)
                require(h.selected(ids[i], read[i], types).empty(), "no early mode confirmation");
            t.commit();
            for (std::size_t i = 0; i < players.size(); ++i) {
                require(h.engine->player(players[i])->avatar->game_mode == 2, "everyone is now in adventure");
                append_replies(transcript, h.selected(ids[i], read[i], types));
            }
        }
        constexpr std::string_view hash[]{
            "b99e1eb2adbd7bb2740c1d31ea11cfa8395a1050d40afb24001dacd9f9845ad3",
            "d5d3b3feaea7bd1a6675da0cd0241022f506dfd93aa432f668f1f6841060d36f"
        };
        require(storage::sha256_hex(transcript.take()) == hash[h.bundle.protocol == 772],
                "five recipients in each round and only the issuer's aggregate reply");
    }
}

CIRCUIT_TEST("force game mode validates the entire group and tracks reconnects in the same prefix") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DefaultHost t(game, portal_rules, true, true, 1, nullptr, true);
        auto& h = t.h;
        const auto b = t.connect(bob, "bob");
        t.begin();
        const auto first = h.queue.next_admission();
        h.queue = CommandQueue(2, first);
        h.command("defaultgamemode adventure");
        t.process();
        require(h.queue.next_admission() == first && t.replies().size() == 1 &&
                t.sessions.find(b)->profile.game_mode == 1, "no partial admission or projection");
        h.queue = CommandQueue(50, first);
        h.command("gamemode survival bob");
        t.process();
        t.commit();
        h.network.leave(b);
        const auto old = t.connect(bob, "bob");
        t.process();
        require(t.sessions.find(old)->profile.game_mode == 1, "configuration before any explicit default");
        t.commit();
        h.command("defaultgamemode spectator");
        h.network.leave(old);
        const auto again = t.connect(bob, "bob");
        t.process();
        require(t.sessions.find(again)->profile.game_mode == 3 && again.generation != old.generation &&
                !h.engine->globals().default_game_mode, "a pending write wins over the saved mode");
        std::size_t read{};
        h.selected(again, read, {});
        t.commit();
        require(h.engine->player(bob)->avatar->game_mode == 3 &&
                h.selected(again, read, {h.packet("game_event"), h.packet("system_chat")}).empty(),
                "the previous connection's confirmation is not forwarded");
        t.connect(carol, "carol", true);
        t.process();
        t.commit();
        h.selected({});
        h.command("defaultgamemode creative");
        t.process();
        require(!h.queue.size() && t.replies().size() == 1 && h.engine->globals().default_game_mode == 3,
                "the offline command cannot target a verified peer");
        bool refused{};
        try { DefaultHost legacy(game, player_rules, true, true, 0, nullptr, true); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "force is opt-in and requires v15");
    }
}

CIRCUIT_TEST("forced changes during death preserve the absent body until the player requests respawn") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DefaultHost t(game, portal_rules, true, true, 0, nullptr, true);
        auto& h = t.h;
        auto b = t.connect(bob, "bob");
        t.begin();
        std::size_t read{};
        const auto command = [&](std::string_view text) {
            h.command(text);
            t.process();
            t.commit();
        };
        const auto mode = [&](int expected, bool dead) {
            const auto a = h.engine->player(bob)->avatar.value();
            require(a.game_mode == expected && a.living.dead == dead && t.sessions.find(b)->profile.game_mode == expected,
                    "same mode in the saved and connected player");
        };
        command("gamemode adventure bob");
        int teleport = 1;
        for (int round = 0; round < 4; ++round) {
            if (round == 2) command("gamemode survival bob");
            h.selected(b, read, {});
            command("kill bob");
            require(h.engine->player(bob)->avatar->living.dead, "kill");
            if (round == 1 || round == 3) {
                command("defaultgamemode creative");
                mode(1, true);
            }
            if (round == 2) {
                h.network.leave(b);
                command("defaultgamemode adventure");
                b = t.connect(bob, "bob");
                teleport = 1;
                read = 0;
                t.process();
                t.commit();
            }
            if (round == 3) command("defaultgamemode survival");
            constexpr int modes[]{2, 1, 2, 0};
            mode(modes[round], true);
            require(h.selected(b, read, {h.packet("respawn")}).empty(), "no automatic respawn");
            h.network.receive(b, h.play("client_command").varint(0).take());
            t.process();
            t.commit();
            mode(modes[round], false);
            require(h.selected(b, read, {h.packet("respawn")}).size() == 1, "one manual respawn");
            h.network.receive(b, h.play("accept_teleportation").varint(++teleport).take());
        }
    }
}

CIRCUIT_TEST("a rejected personal mode cannot mask a forced mode before respawn") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DefaultHost t(game, portal_rules, true, true, 0, nullptr, true);
        auto& h = t.h;
        const auto b = t.connect(bob, "bob");
        t.begin();
        h.command("kill bob");
        t.process();
        t.commit();
        std::size_t read{};
        h.selected(b, read, {});
        require(h.engine->player(bob)->avatar->living.dead, "waiting for a respawn request");
        h.command("gamemode creative bob");
        h.command("defaultgamemode creative");
        h.command("defaultgamemode creative");
        t.process();
        std::vector<PlayerMode> changes;
        (void)h.queue.all_pending([&](auto, const CommandBody& body, auto) {
            if (const auto* m = contracts::get_if<PlayerMode>(&body); m && m->player == bob) changes.push_back(*m);
            return true;
        });
        require(changes == std::vector<PlayerMode>{{bob, 1}, {bob, 1, false, true}},
                "ordinary request followed by one forced change");
        t.commit();
        const auto inv = h.engine->player(bob);
        require(inv->avatar->game_mode == 1 && inv->avatar->living.dead &&
                    t.sessions.find(b)->profile.game_mode == 1, "no revival and no provisional shadow");
        require(h.selected(b, read, {h.packet("game_event"), h.packet("respawn")}) ==
                    std::vector<Bytes>{h.wire.game_event(3, 1)}, "exactly one confirmed change");
    }
}

CIRCUIT_TEST("force game mode on a saved credits screen leaves the End absent") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        WorldDump saved;
        saved.next_entity_id = 1;
        saved.entity_namespace = ns;
        auto& inv = saved.players.emplace_back();
        inv.player = bob;
        auto& a = inv.avatar.emplace();
        a.position = {100.5, 49, .5};
        a.dimension = DimensionId::the_end;
        a.awaiting_credits = true;
        DefaultHost t(game, portal_rules, true, true, 3, &saved, true);
        const auto b = t.connect(bob, "bob");
        t.begin();
        const auto check = [&](int mode) {
            const auto state = t.h.engine->player(bob)->avatar.value();
            require(state.awaiting_credits && state.game_mode == mode && t.sessions.find(b)->profile.game_mode == mode &&
                    t.h.engine->dump().level(DimensionId::the_end).presences.empty(), "still awaiting acknowledgement");
        };
        check(3);
        t.h.command("defaultgamemode survival");
        t.process();
        t.commit();
        check(0);
    }
}
} // namespace
} // namespace circuit::test::avatar
