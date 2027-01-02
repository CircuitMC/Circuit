// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <circuit/gameplay/effects.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("the read-only attribute declaration retains both complete player command graphs") {
    constexpr std::string_view hashes[2][4] = {
        {
            "3b8c90dae0fcf781d996e41ff8dd2b5a7f481d90cdc3a24304180864095e0ea8",
            "33d232ee3342251750c1b7325fdae350604a9dfce931d6c84c80e38e409d951b",
            "f5dd12e6a3a5377f3bdb87ee582b868ad1e5d4c32fae8ad43dc5e1e84cd6a661",
            "396e28af1f90afd69b2ff324305773cecd44ded028086501d414a947e1d6e5db"
        },
        {
            "8a1769cec11c672d346d862ab136864f01e5abd0ed4a33cf1a82fc6465938f76",
            "b7a9db24f7752e579ccca24471ed28065185666d7b4b527ea76476853037ea03",
            "9e3835e2ddddbb1476381e0b044f44b26118eeb1ff1b26f38187b2a70729441b",
            "8a691f532e07b05a5d4a4bc9637577ba05075cf7d5bb3660a05bb5eba117af9a"
        }
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
                const auto hidden = view::operator_menu(bundle, level, true, true, {.effects = true, .spawnpoint = true});
                const auto menu = view::operator_menu(bundle, level, true, true,
                    {.effects = true, .spawnpoint = true, .recipes = true, .spectate = true, .attributes = true});
                require(!attribute_commands(*hidden.help) && attribute_commands(*menu.help) &&
                        command_usage(*menu.help, "attribute bob armor") && !command_usage(*hidden.help, "attribute"),
                        "attribute help only when declared");
                require(storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][2 * (rules == portal_rules) + level.has_value()],
                        "both editions, with and without difficulty and v15 declarations");
            }
        }
    }
}

struct AttributeSession {
    Host h;
    view::Sessions sessions;
    net::ConnId alice{}, bob{};
    std::size_t read{}, peer_read{};
    protocol::Writer transcript;
    std::vector<int> channels;

    explicit AttributeSession(const char* version, bool authorized = true, bool enabled = true, bool verified = false,
                              std::string_view rules = portal_rules)
        : h(version, rules), sessions(h.bundle, [&] {
            view::Sessions::Config config{20, 2, 1, 64, 1000, start};
            config.allow_local_commands = authorized;
            if (authorized) {
                auto menu = view::operator_menu(h.bundle, 2, true, false, {.attributes = enabled});
                config.local_command_tree = h.out.share(menu.packet);
                config.command_help = menu.help;
            }
            return config;
        }(), h.queue), channels{h.packet("system_chat"), h.packet("command_suggestions")} {
        sessions.restore(h.engine->dump());
        auto join = [&](std::string uuid, std::string name, bool trusted) {
            auto connection = h.network.connect(h.bundle.protocol);
            net::JoinRequest request{connection, {uuid, name, trusted, {}}, "en_us", 2, 127, 1};
            h.network.admit(std::move(request));
            h.network.receive(connection->id(), h.play("accept_teleportation").varint(1).take());
            return connection->id();
        };
        alice = h.id = join("40f5db53-a47a-33ee-b1f6-db0e20deded4", "alice", false);
        bob = join("8e289159-2034-3a16-96b9-9fa637848b3b", "bob", verified);
        advance();
        if (authorized) {
            h.command("gamemode creative");
            advance();
            require(sessions.find(alice)->profile.game_mode == 1, "operator starts in creative mode");
        }
    }
    void advance() {
        sessions.process(h.network, h.out, *h.engine);
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
        h.selected(alice, read, channels);
        h.selected(bob, peer_read, channels);
    }
    std::vector<Bytes> query(std::string_view text, int nonce = 0) {
        const auto before = h.queue.size();
        auto body = nonce ? h.play("command_suggestion").varint(nonce).string(text).take()
                          : h.play("chat_command").string(text).take();
        h.input(std::move(body));
        sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(h.queue.size() == before && h.selected(bob, peer_read, channels).empty(), "read only and private");
        const auto result = h.selected(alice, read, channels);
        transcript.i32(static_cast<int>(result.size()));
        for (const auto& packet : result) transcript.string(storage::sha256_hex(packet));
        return result;
    }
    void check(std::string_view earlier, std::string_view later) {
        require(storage::sha256_hex(transcript.take()) == (h.bundle.protocol == 772 ? later : earlier),
                "ordered command replies match the observed packet bodies");
        transcript = protocol::Writer{};
    }
    void settle(CommandBody body) {
        h.queue.admit(std::move(body)).value();
        advance();
    }
    PlayerKey key() const { return sessions.find(bob)->key(); }
};

// The digests cover complete ordered packets, including the receiver's
// original transaction and UTF-16 range for each suggestion.
CIRCUIT_TEST("attribute queries expose every modeled player base and value without changing state") {
    // Modeled after the digests were taken. talk_attributes asks for these.
    static constexpr std::string_view later[]{
        "attack_knockback", "block_break_speed", "camera_distance", "fall_damage_multiplier", "gravity",
        "jump_strength", "scale", "step_height"};
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        AttributeSession test(edition, true, true, false, rules);
        for (std::size_t i = 0; i < attributes::count; ++i) {
            const auto prop = attributes::name(static_cast<attributes::Attribute>(i));
            if (std::ranges::contains(later, prop)) continue;
            for (auto form : {" get", " base get"}) test.query("attribute @s minecraft:" + std::string(prop) + form);
        }
        test.check("3856d73b87a967473b75e2d92d284ffad6fee1f3195060d120af8cb0fc89839c",
                   "9270c26104794a3d753e5af0151de34bd45b8a669eb704060726d0c96c9c4a2a");
    }
}

CIRCUIT_TEST("only the newest rule set learns which modifiers the components of an item have") {
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        const auto* jar = official_jar(version == "1.21.8" ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) return;
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay("java-" + version, rules);
            const auto data = server::load_server_data(bundle, {jar, {}}).value();
            require(bool(data.game->attributes_of) == (rules == portal_rules), "modifiers of worn items");
        }
    }
}

CIRCUIT_TEST("attribute diagnostics and scale parsing include multi-target and numeric edge cases") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        AttributeSession test(edition, true, true, false, rules);
        test.query("attribute");
        test.query("attribute @s");
        test.query("attribute @s max_health");
        test.query("attribute @s generic.max_health get");
        test.query("attribute @s test:max_health get");
        test.query("attribute @s missing get");
        test.query("attribute Nobody max_health get");
        test.query("attribute @a max_health get");
        test.query("attribute @a[name=alice] max_health get");
        test.query("attribute @a[name=bob,limit=1] block_interaction_range get");
        test.query("attribute BOB block_interaction_range get");
        test.query("attribute bob block_interaction_range modifier value get minecraft:creative_mode_block_range");
        test.query("attribute alice block_interaction_range modifier value get minecraft:creative_mode_block_range");
        test.query("attribute @s entity_interaction_range modifier value get creative_mode_entity_range");
        test.query("attribute @s entity_interaction_range modifier value get minecraft:creative_mode_entity_range -4.5");
        test.query("attribute @s armor modifier value get test:missing");
        test.query("attribute @s max_health modifier value get");
        test.query("attribute @s armor modifier value");
        test.query("attribute @s armor base");
        test.query("attribute @s armor bogus");
        test.query("attribute @s armor base bogus");
        test.query("attribute @s armor modifier value bogus");
        test.query("attribute @s armor get 1 extra");
        test.query("attribute @s armor base get -1 trailing");
        test.query("attribute @s block_interaction_range get 2");
        test.query("attribute @s block_interaction_range get -2.5");
        test.query("attribute @s block_interaction_range base get 2.25");
        test.query("attribute @s armor base get .");
        test.query("attribute @s movement_speed base get -0.25");
        test.query("attribute @s armor base get " + std::string(170, '9'));
        test.query("attribute @s movement_speed get -" + std::string(171, '9'));
        test.query("attribute @s block_interaction_range modifier value get minecraft:creative_mode_block_range 0");
        test.query("attribute @s block_interaction_range base get 0." + std::string(90, '0') + "1");
        test.query("attribute @s armor get .5");
        test.query("attribute @s movement_speed get foo");
        test.query("attribute @s movement_speed get +1");
        test.query("attribute @s movement_speed get 1e3");
        test.query("attribute @s armor get NaN");
        test.query("attribute @s armor modifier value get INVALID");
        test.check("d0817f7dcfbe3270463dc54e60afaf443723bae6628582e76a0ee4efacc90fbe",
                   "55699fff699b46bedb072a52fea21494d68881e48981c9de8bbcc5ac131a888b");
    }
}

CIRCUIT_TEST("attribute queries and completions follow effects and armor through committed inputs") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        AttributeSession test(edition, true, true, false, rules);
        test.settle(PlayerEffect{test.key(), effects::id("speed").value(), 2, 2400});
        test.query("attribute bob movement_speed get");
        test.query("attribute bob movement_speed base get");
        test.query("attribute bob movement_speed modifier value get minecraft:effect.speed 10");
        test.settle(PlayerEffect{test.key(), effects::id("strength").value(), 1, 2400});
        test.query("attribute bob attack_damage get");
        test.query("attribute bob attack_damage base get");
        test.query("attribute bob attack_damage modifier value get minecraft:effect.strength");
        test.settle(SetPlayerSlot{test.key(), 6, {items::by_name("minecraft:iron_chestplate").value(), 1}});
        test.query("attribute bob armor get");
        test.query("attribute bob armor base get");
        test.query("attribute bob armor modifier value get minecraft:armor.chestplate");
        test.query("attribute bob armor modifier value get minecraft:armor.chest");
        test.query("attribute @s minecraft:movement_speed get");
        test.check("3a1e218eb008212d41378765affb39d9fb64a4a7d6fb90e2fa8d260024d8c0be",
                   "e41fbfdc4e6af175631d5c3b7674b56bca9ec68e64da97d6af3c89eab1a56420");
        test.query("/attribute @s block_interaction_range modifier value get ", 113);
        test.query("/attribute alice entity_interaction_range modifier value get crea", 114);
        test.query("/attribute alice entity_interaction_range modifier value get mode_", 115);
        test.query("/attribute alice block_interaction_range modifier value get minecraft:crea", 116);
        test.query("/attribute alice block_interaction_range modifier value get minecraft:", 117);
        test.query("/attribute bob block_interaction_range modifier value get ", 118);
        test.query("/attribute Bob movement_speed modifier value get ", 119);
        test.query("/attribute Bob movement_speed modifier value get speed", 120);
        test.query("/attribute bob armor modifier value get ", 121);
        test.query("/attribute @a[limit=1] block_interaction_range modifier value get ", 122);
        test.query("/attribute @a block_interaction_range modifier value get ", 123);
        test.query("/attribute nobody armor modifier value get ", 124);
        test.query("/attribute @s armor modifier value get ", 125);
        test.query("attribute @s entity_interaction_range modifier value get ", 126);
        test.query("/attribute alice block_interaction_range modifier value get minecraft:creative_mode_block_range", 127);
        test.check("aba57ede15afe0fa380a4b854230c72751edc55c490c4deb0145513db726233b",
                   "e0f0470cdb183d7163149817e56ae034199eaa0244f793c437613f8a954a7143");
    }
}

CIRCUIT_TEST("attribute reads and hints respect command visibility and pending equipment changes") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        AttributeSession guest(edition, false);
        guest.query("attribute @s minecraft:max_health get");
        guest.query("attribute @a minecraft:max_health base get");
        guest.query("attribute alice block_interaction_range modifier value get minecraft:creative_mode_block_range");
        guest.query("/attribute alice block_interaction_range modifier value get ", 112);
        guest.check("eb171d5aaab6ff6a166b55ea62aac072acdf51389990a19a48ed03194de7fbde",
                   "162e1463415558f71a4a61a77799a91e4f6dc1ad6ea926630d055b309899ed0b");

        constexpr auto read = "attribute Bob movement_speed get";
        constexpr auto complete = "/attribute Bob movement_speed modifier value get ";
        AttributeSession off(edition, true, false);
        require(off.query(read).empty(), "old menu does not expose this root");
        AttributeSession external(edition, true, true, true);
        AttributeSession test(edition);
        const auto initial = test.query(read);
        require(external.query(read) != initial, "verified accounts outside the local roster are not queried");
        test.h.queue.admit(PlayerEffect{test.key(), effects::id("speed").value(), 2, 2400}).value();
        const auto wait = test.h.wire.system_chat(protocol::nbt::colored_text("Player attributes are not yet available", "red"));
        require(test.query(read) == std::vector<Bytes>{wait}, "no stale read before the effect is applied");
        const auto empty = test.h.wire.suggestions(640, 0, 0, {});
        require(test.query(complete, 640) == std::vector<Bytes>{empty}, "no speculative hint");
        test.advance();
        require(test.query(read) != initial && test.query(read) != std::vector<Bytes>{wait} &&
                test.query(complete, 640) != std::vector<Bytes>{empty}, "effect available after publication");
        test.h.queue.admit(SetPlayerSlot{test.key(), 6, {items::by_name("minecraft:iron_chestplate").value(), 1}}).value();
        require(test.query("attribute Bob armor get") == std::vector<Bytes>{wait}, "equipment read waits for the assignment");
        test.advance();
        require(test.query("attribute Bob armor get") != std::vector<Bytes>{wait}, "the assignment is published");
    }
}

} // namespace
} // namespace circuit::test::avatar
