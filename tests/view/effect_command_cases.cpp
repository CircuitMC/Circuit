// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_error.hpp"
#include "../../src/view/command_feedback.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("the optional client effect commands retain both full projected declaration graphs") {
    constexpr std::string_view hashes[2][4] = {
        {
            "4b190bdb097325ec5e610dcbd22057f5e67200ab4fca821756fd6549f70e6b78",
            "48516805b528321408c7646461e3732b7a98d8fa4079bc2705fba48deeaff69b",
            "844943e9ed7b06cf43949fab0ed6313131496bfee8e7ac698bae356a3edebadf",
            "1f7910471da895b663ede45d3324fc179ed0b48f7d08ae28c9a83151b2e5a8cf"
        }, {
            "453414090aa86a6fa02ac6c19a3aa72cf303e7623f709a841926baaed346cca5",
            "96f3c9e736487f84caddd4cd2a6f36fb40373a1ebc1dfcef45af7cc5ac8e2347",
            "747724517cabc4e88f285aaf40664d40ed1006206684b328c80e65e29e1f28e5",
            "baae8ac89e552e6d555aa3e19bcef638bf5ea1e706d3e394809d89f3089f023e"
        }
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
                const auto plain = view::operator_menu(bundle, level, true, true);
                const auto menu = view::operator_menu(bundle, level, true, true, {.effects = true});
                const int variant = 2 * (rules == portal_rules) + level.has_value();
                require(!effect_commands(*plain.help) && effect_commands(*menu.help) &&
                        storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][variant],
                        "sound and particle arguments, with optional difficulty and v15 branches");
                require(command_usage(*menu.help, "particle") && command_usage(*menu.help, "playsound") &&
                        command_usage(*menu.help, "stopsound") && !command_usage(*plain.help, "playsound"),
                        "help follows the active menu");
            }
        }
    }
}

struct Effects {
    Host h;
    view::Sessions sessions;
    std::array<net::ConnId, 3> peers{};
    std::array<std::size_t, 3> read{};
    static constexpr std::array ids{"40f5db53-a47a-33ee-b1f6-db0e20deded4", "8e289159-2034-3a16-96b9-9fa637848b3b",
                                    "f88bed65-b990-367d-b3e9-47d677a8dda4"};
    static constexpr std::array names{"alice", "bob", "carol"};

    Effects(const char* version, bool authorized = true, bool enabled = true, bool limited = false, bool verified = false)
        : h(version, portal_rules), sessions(h.bundle, [&] {
            view::Sessions::Config config{20, 2, 1, 64, 1000, [](const net::Identity& who) {
                return Vec3{who.name == "alice" ? 8.5 : who.name == "bob" ? 9.5 : 5.5, -60, 6.5};
            }};
            const auto menu = view::operator_menu(h.bundle, 2, true, true, {.effects = enabled});
            config.allow_local_commands = authorized;
            config.local_command_tree = h.out.share(menu.packet);
            config.command_help = menu.help;
            return config;
        }(), h.queue) {
        sessions.restore(h.engine->dump());
        for (unsigned i = 0; i < peers.size(); ++i) {
            auto connection = h.network.connect(h.bundle.protocol);
            peers[i] = connection->id();
            net::JoinRequest request{connection, {ids[i], names[i], verified && !i, {}}, "en_us", 2, 127, 1};
            if (limited && i == 1) request.registry_layout = net::RegistryLayout::minimal;
            h.network.admit(std::move(request));
            h.network.receive(peers[i], h.play("accept_teleportation").varint(1).take());
        }
        h.id = peers[0];
        sessions.process(h.network, h.out, *h.engine);
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
        for (unsigned i = 0; i < peers.size(); ++i) h.selected(peers[i], read[i], {});
    }

    void visibility(unsigned i, int value) {
        h.network.receive(peers[i], h.play("client_information").string("en_us").i8(2).varint(value)
            .boolean(false).u8(127).varint(1).boolean(false).boolean(true).varint(0).take());
    }
    void pump() {
        const auto before = h.queue.next_admission();
        sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(before == h.queue.next_admission() && !h.queue.size(), "no world actions");
    }
    std::vector<Bytes> poll(unsigned i) {
        return h.selected(peers[i], read[i], {h.packet("system_chat"), h.packet("sound"), h.packet("stop_sound"), h.packet("level_particles")});
    }
    void record(protocol::Writer& writer, std::string_view command) {
        h.command(command);
        pump();
        std::optional<std::array<std::byte, 8>> seed;
        for (unsigned i = 0; i < peers.size(); ++i) {
            auto rows = poll(i);
            writer.i32(static_cast<std::int32_t>(rows.size()));
            for (auto& body : rows) {
                if (protocol::open_packet(body)->id == h.packet("sound")) {
                    require(body.size() >= 8, "sound seed present");
                    std::array<std::byte, 8> value;
                    std::copy(body.end() - 8, body.end(), value.begin());
                    require(!seed || *seed == value, "one seed shared by all listeners");
                    seed = value;
                    std::fill(body.end() - 8, body.end(), std::byte{});
                }
                writer.i32(static_cast<std::int32_t>(body.size())).raw(body);
            }
        }
    }
};

CIRCUIT_TEST("effects follow authorized declarations and cannot use a verified sender") {
    for (int guard = 0; guard < 3; ++guard) {
        Effects m("java-1.21.8", guard != 0, guard != 1, false, guard == 2);
        for (auto command : {"playsound custom master @a", "stopsound @a", "particle flame"}) m.h.command(command);
        m.pump();
        std::vector<Bytes> expected;
        if (guard == 0) {
            using namespace view::command_feedback;
            for (auto text : {"playsound custom master @a", "stopsound @a", "particle flame"}) {
                auto denial = diagnostic(text, {translated("command.unknown.command"), 0}, true);
                expected.push_back(m.h.wire.system_chat(denial.message));
                expected.push_back(m.h.wire.system_chat(denial.context.value()));
            }
        }
        require(m.poll(0) == expected, "only the disabled operator roots return diagnostics to the sender");
        for (unsigned i = 1; i < m.peers.size(); ++i) require(m.poll(i).empty(), "effect command denied");
    }
}

CIRCUIT_TEST("operator sounds and simple particles match three recipients through range and setting changes") {
    // Official selector order, feedback and effect packets. Each input
    // contributes three packet counts followed by the length and bytes
    // of each body. Only the per-invocation sound seeds are normalized.
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Effects m(version);
        const bool modern = m.h.bundle.protocol == 772;
        protocol::Writer sources;
        for (auto command : {
                 "playsound lab:signal/key master @a", "stopsound @a master lab:signal/key",
                 "playsound lab:signal/key music @a", "stopsound @a music lab:signal/key",
                 "playsound lab:signal/key record @a", "stopsound @a record lab:signal/key",
                 "playsound lab:signal/key weather @a", "stopsound @a weather lab:signal/key",
                 "playsound lab:signal/key block @a", "stopsound @a block lab:signal/key",
                 "playsound lab:signal/key hostile @a", "stopsound @a hostile lab:signal/key",
                 "playsound lab:signal/key neutral @a", "stopsound @a neutral lab:signal/key",
                 "playsound lab:signal/key player @a", "stopsound @a player lab:signal/key",
                 "playsound lab:signal/key ambient @a", "stopsound @a ambient lab:signal/key",
                 "playsound lab:signal/key voice @a", "stopsound @a voice lab:signal/key",
                 "playsound lab:signal/key ui @a", "stopsound @a ui lab:signal/key"})
            m.record(sources, command);
        require(storage::sha256_hex(sources.take()) == (modern
            ? "447182726f9895f162b68aece75c8aeec65a692854537a7340983a197a896354"
            : "9d21440e2b929067fafbc8b976164c1ecd317044aec1bbfb2b30c367be822c6b"), "full sources sequence");

        protocol::Writer positions;
        for (auto command : {
                 "playsound custom", "playsound minecraft:block.note_block.harp", "playsound signal master",
                 "playsound signal record bob", "playsound signal block @a ~ ~ ~",
                 "playsound signal player @a ^2 ^1 ^3 1.5 1.25", "playsound signal weather @a 8 -60 6",
                 "playsound signal master bob -0.21 -60.9 1.2 1.0 1.0",
                 "playsound signal music @a[name=!bob]", "playsound signal music @a[distance=1..]",
                 "playsound minecraft:block.note_block.harp master @a ~1 ~2 ~3 0.5 0.75 0.2",
                 "playsound signal music @a ~ ~ ~ 0 0 0", "playsound signal ambient @s 24.5 -60 6.5 0 2",
                 "playsound signal ambient @s 40.5 -60 6.5 2", "playsound signal ambient @s 24.5 -60 6.5",
                 "playsound signal block @s 24.499 -60 6.5", "playsound signal block @s 24.501 -60 6.5",
                 "playsound signal ambient @a 25.0 -60 6.5",
                 "playsound signal ambient @a 25.0 -60 6.5 1 1.25 0.5",
                 "playsound signal weather @a 80 -30 90 1 2 0",
                 "playsound signal music @a 80 -30 90 1 0 0.25", "playsound signal music @a ^ ^ ^20 1 1 1",
                 "playsound signal music Bob"})
            m.record(positions, command);
        require(storage::sha256_hex(positions.take()) == (modern
            ? "752c120ee8163f0fb390e0ea6628ba7686b58f30a1fdf0b873bd059ee1ebfc47"
            : "6a223919a0a3b88a4008658af44596f3ac0624df86ff520dc4784db352c65234"), "full positions sequence");

        protocol::Writer sound_errors;
        for (auto command : {
                 "playsound signal block @s ~ ~ ~ -0.1", "playsound signal block @s ~ ~ ~ 1 2.001",
                 "playsound signal block @s ~ ~ ~ 1 -0.01", "playsound signal block @s ~ ~ ~ 1 1 1.01",
                 "playsound signal invalid", "playsound signal music missing",
                 "playsound signal music @a[name=nobody]", "playsound signal music @a ~ ~",
                 "playsound signal music @s ~ ^ ~", "playsound signal music @s ~ ~ ~ 1 1 1 0",
                 "playsound A:B master @s", "playsound foo:bar:baz", "playsound"})
            m.record(sound_errors, command);
        require(storage::sha256_hex(sound_errors.take()) == (modern
            ? "cf5a9cb4b7809499bd6a0c9bdabeab1469a9872e9ca127c62dde33321dbcad64"
            : "c32f452b24866a5e987b5de8500cced9b7b0818dc361536b89dec36e6c5357f1"), "full sound errors sequence");

        protocol::Writer filters;
        for (auto command : {
                 "stopsound", "stopsound @s", "stopsound @a", "stopsound bob record", "stopsound @a block",
                 "stopsound @a * lab:signal/key", "stopsound @s *", "stopsound @a music custom",
                 "stopsound @a players", "stopsound nobody", "stopsound @a block signal trailing",
                 "stopsound Bob master signal"})
            m.record(filters, command);
        require(storage::sha256_hex(filters.take()) == (modern
            ? "6b47981034ebec53798646755d25d3848d97c1d21beb7cb8e108cd793b947b53"
            : "3f3d1ae748cece0336208b17a1d7f2db7aa821dacef1baa9c3bae6cbed7ec607"), "full filters sequence");

        protocol::Writer types;
        for (auto command : {
                 "particle angry_villager", "particle ash", "particle bubble", "particle bubble_column_up",
                 "particle bubble_pop", "particle campfire_cosy_smoke", "particle campfire_signal_smoke",
                 "particle cherry_leaves", "particle cloud", "particle composter", "particle crimson_spore",
                 "particle crit", "particle current_down", "particle damage_indicator", "particle dolphin",
                 "particle dragon_breath", "particle dripping_dripstone_lava",
                 "particle dripping_dripstone_water", "particle dripping_honey", "particle dripping_lava",
                 "particle dripping_obsidian_tear", "particle dripping_water", "particle dust_plume",
                 "particle effect", "particle egg_crack", "particle elder_guardian",
                 "particle electric_spark", "particle enchant", "particle enchanted_hit",
                 "particle end_rod", "particle explosion", "particle explosion_emitter",
                 "particle falling_dripstone_lava", "particle falling_dripstone_water",
                 "particle falling_honey", "particle falling_lava", "particle falling_nectar",
                 "particle falling_obsidian_tear", "particle falling_spore_blossom",
                 "particle falling_water", "particle firefly", "particle firework", "particle fishing",
                 "particle flame", "particle flash", "particle glow", "particle glow_squid_ink",
                 "particle gust", "particle gust_emitter_large", "particle gust_emitter_small",
                 "particle happy_villager", "particle heart", "particle infested",
                 "particle instant_effect", "particle item_cobweb", "particle item_slime",
                 "particle item_snowball", "particle landing_honey", "particle landing_lava",
                 "particle landing_obsidian_tear", "particle large_smoke", "particle lava",
                 "particle mycelium", "particle nautilus", "particle note", "particle ominous_spawning",
                 "particle pale_oak_leaves", "particle poof", "particle portal", "particle raid_omen",
                 "particle rain", "particle reverse_portal", "particle scrape", "particle sculk_charge_pop",
                 "particle sculk_soul", "particle small_flame", "particle small_gust", "particle smoke",
                 "particle sneeze", "particle snowflake", "particle sonic_boom", "particle soul",
                 "particle soul_fire_flame", "particle spit", "particle splash",
                 "particle spore_blossom_air", "particle squid_ink", "particle sweep_attack",
                 "particle totem_of_undying", "particle trial_omen", "particle trial_spawner_detection",
                 "particle trial_spawner_detection_ominous", "particle underwater",
                 "particle vault_connection", "particle warped_spore", "particle wax_off",
                 "particle wax_on", "particle white_ash", "particle white_smoke", "particle witch"})
            m.record(types, command);
        require(storage::sha256_hex(types.take()) == (modern
            ? "7d915a07628504aa5c6de05e105fa5fbc2c1f35fb520864feb7d0f8be4cb3eda"
            : "efb5921202e7c4e281c27f7c0c39742a4b3f9473c6131d7ea27130062f8b41bc"), "full types sequence");

        protocol::Writer particles;
        for (auto command : {
                 "particle minecraft:flame", "particle flame 8 -60 6",
                 "particle flame 8 -60 6 1 2 3 .75 10", "particle flame ~1 ~2 ~3 ~ ~1 ~-1 0 1",
                 "particle flame ^1 ^ ^2 0 0 0 0 0 normal", "particle flame ^ ^2 ^ ^1 ^ ^2 1 2 force",
                 "particle flame ~ ~ ~ 0.1 0.2 -0.3 1.4 1 normal @a[name=!bob]",
                 "particle flame ~ ~ ~ 0 0 0 0 3 force bob",
                 "particle flame 64.5 -60 6.5 1 2 3 1 1 normal @a",
                 "particle flame 41.0 -59.5 6.5 0 0 0 0 1 normal @a",
                 "particle flame 64.5 -60 6.5 1 2 3 1 1 force @a",
                 "particle flame ~ ~ ~ 0 0 0 0 1 force @a[name=nobody]",
                 "particle flame ~ ~ ~ 0 0 0 -.01 1", "particle flame ~ ~ ~ 0 0 0 1 -1",
                 "particle flame ~ ~ ~ 0", "particle flame ~ ~ ~ 0 0 0 0 1 maybe",
                 "particle flame ~ ~ ~ 0 0 0 0 1 normal @a extra", "particle", "particle foo:missing",
                 "particle flame{}", "particle flame ~ ~ ~ 0 0 0 0 1 normal Bob"})
            m.record(particles, command);
        require(storage::sha256_hex(particles.take()) == (modern
            ? "fd4e01044554250863df09e8003e1f347948462f8d0fea6a92a1b449d206be68"
            : "c9f048a4b19dc6b7f0b5fdb1dcb3c2701740721869501eeca3c7fd8bb23b3d13"), "full particles sequence");

        protocol::Writer distances;
        for (auto command : {
                 "particle flame 39.9000 -59.5 6.5 0 0 0 0 1 normal @s",
                 "particle flame 39.9000 -60 6.5 0 0 0 0 1 normal @s",
                 "particle flame 40.4900 -59.5 6.5 0 0 0 0 1 normal @s",
                 "particle flame 40.4900 -60 6.5 0 0 0 0 1 normal @s",
                 "particle flame 40.4990 -59.5 6.5 0 0 0 0 1 normal @s",
                 "particle flame 40.4990 -60 6.5 0 0 0 0 1 normal @s",
                 "particle flame 40.5000 -59.5 6.5 0 0 0 0 1 normal @s",
                 "particle flame 40.5000 -60 6.5 0 0 0 0 1 normal @s",
                 "particle flame 40.5010 -59.5 6.5 0 0 0 0 1 normal @s",
                 "particle flame 40.5010 -60 6.5 0 0 0 0 1 normal @s",
                 "particle flame 40.5100 -59.5 6.5 0 0 0 0 1 normal @s",
                 "particle flame 40.5100 -60 6.5 0 0 0 0 1 normal @s",
                 "particle flame 519.9000 -59.5 6.5 0 0 0 0 1 force @s",
                 "particle flame 519.9000 -60 6.5 0 0 0 0 1 force @s",
                 "particle flame 520.4900 -59.5 6.5 0 0 0 0 1 force @s",
                 "particle flame 520.4900 -60 6.5 0 0 0 0 1 force @s",
                 "particle flame 520.4990 -59.5 6.5 0 0 0 0 1 force @s",
                 "particle flame 520.4990 -60 6.5 0 0 0 0 1 force @s",
                 "particle flame 520.5000 -59.5 6.5 0 0 0 0 1 force @s",
                 "particle flame 520.5000 -60 6.5 0 0 0 0 1 force @s",
                 "particle flame 520.5010 -59.5 6.5 0 0 0 0 1 force @s",
                 "particle flame 520.5010 -60 6.5 0 0 0 0 1 force @s",
                 "particle flame 520.5100 -59.5 6.5 0 0 0 0 1 force @s",
                 "particle flame 520.5100 -60 6.5 0 0 0 0 1 force @s"})
            m.record(distances, command);
        require(storage::sha256_hex(distances.take()) == (modern
            ? "349f825f9adcbca25a031fca7d4065bbbcee94ffed607c4621c4943366533745"
            : "210aa456f1cad6875478047c625909f1bf20d6ee0aad3173cd0f1da83777b9ba"), "full distances sequence");

        protocol::Writer visibility;
        m.visibility(1, 1);
        m.visibility(2, 2);
        m.record(visibility, "playsound custom master @a");
        m.visibility(0, 1);
        m.record(visibility, "playsound custom master @a");
        m.visibility(0, 0);
        m.record(visibility, "playsound custom master @a");
        m.record(visibility, "stopsound @a");
        m.visibility(0, 1);
        m.record(visibility, "stopsound @a");
        m.visibility(0, 0);
        m.record(visibility, "stopsound @a");
        m.record(visibility, "particle flame");
        m.visibility(0, 1);
        m.record(visibility, "particle flame");
        m.visibility(0, 0);
        m.record(visibility, "particle flame");
        require(storage::sha256_hex(visibility.take()) == (modern
            ? "b2e7fa34a7923021b27b10ee5994b6db1794c244b842b3d4d43d0d4f196b41e2"
            : "30c8e0f2352702aa6f7ba4b97a9d012fab576018a15360d65d1af1236368108a"), "full visibility sequence");

        for (auto text : {"particle block", "particle block_crumble", "particle block_marker",
                          "particle dust", "particle dust_color_transition", "particle dust_pillar",
                          "particle entity_effect", "particle falling_dust", "particle item", "particle sculk_charge",
                          "particle shriek", "particle tinted_leaves", "particle trail", "particle vibration",
                          "particle flame{foo:1}",
                          "particle flame ~ ~ ~ 0 0 0 0 2147483648", "playsound signal music @a ~ ~ ~ NaN",
                          "playsound signal music @a ~ ~ ~ 1 inf", "stopsound @a player Bad"}) {
            m.h.command(text);
            m.pump();
            const auto messages = m.poll(0);
            require(!messages.empty() && std::ranges::all_of(messages, [&](const auto& packet) {
                return protocol::open_packet(packet)->id == m.h.packet("system_chat");
            }) && m.poll(1).empty() && m.poll(2).empty(), "invalid effect cannot reach any audience");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
