// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("the recipe menu declares both target groups and the edition's wildcard sharing") {
    constexpr std::string_view hashes[2][4] = {
        {
            "55f76874e1fe7c51df25889d68bfd54168d0f9625f798bc9e4d49baae15cf646",
            "29e0c16a8e9589662318ea007bc1560a67faa9e8a725b0bb5aaa4b9ca0cfac0e",
            "b03162090e8232d0437d69a8eabbdbc39b5b69da2e0f256de7de9b6237c4826b",
            "b1d7036886bf07c91d62e9ecf862add1c3f872af5f0c708dd432f87933368c95"
        }, {
            "c5add79c3c16ec567d932cbfe915cda202e04b46587060901577ad29854aec4f",
            "5a1454335426a1d44f064a9a439553fe084a250e05c6340575a0cbfdc8c7093a",
            "5c5ee9bcc82ccb799ca100b9a3972a9a635fdf91db556b7342cb8b3a4836ce2c",
            "2e22b616d0ea5371c2409ae33ba819fbaf8791797e1d73c089cb1f9492534017"
        }
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
                const auto hidden = view::operator_menu(bundle, level, true, true, {.effects = true, .spawnpoint = true});
                const auto menu = view::operator_menu(bundle, level, true, true,
                    {.effects = true, .spawnpoint = true, .recipes = true});
                require(!recipe_commands(*hidden.help) && recipe_commands(*menu.help) &&
                        command_usage(*menu.help, "recipe give @a") && !command_usage(*hidden.help, "recipe"),
                        "recipe help only when declared");
                require(storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][2 * (rules == portal_rules) + level.has_value()],
                        "both editions, with and without difficulty and v15 declarations");
            }
        }
    }
}

struct RecipeHost {
    Host h;
    view::Sessions sessions;
    std::array<net::ConnId, 3> peers{};
    std::array<std::size_t, 3> read{};
    static constexpr std::array ids{"40f5db53-a47a-33ee-b1f6-db0e20deded4", "8e289159-2034-3a16-96b9-9fa637848b3b",
                                    "f88bed65-b990-367d-b3e9-47d677a8dda4"};
    static constexpr std::array names{"alice", "bob", "carol"};

    RecipeHost(const char* version, const std::shared_ptr<const server::ServerData>& data,
               bool authorized = true, bool verified = false)
        : h(version, player_rules, nullptr, 0, authorized, data), sessions(h.bundle, [&] {
            view::Sessions::Config config{20, 2, 1, 64, 1000, [](const net::Identity& who) {
                return Vec3{who.name == "alice" ? 8.5 : who.name == "bob" ? 9.5 : 5.5, -60, 6.5};
            }};
            config.data = data;
            const auto menu = view::operator_menu(h.bundle, 2, true, true, {.recipes = true});
            config.allow_local_commands = authorized;
            config.local_command_tree = h.out.share(menu.packet);
            config.command_help = menu.help;
            return config;
        }(), h.queue) {
        sessions.restore(h.engine->dump());
        for (unsigned i = 0; i < peers.size(); ++i) {
            auto connection = h.network.connect(h.bundle.protocol);
            peers[i] = connection->id();
            h.network.admit({connection, {ids[i], names[i], verified && i == 2, {}}, "en_us", 2, 127, 1});
            h.network.receive(peers[i], h.play("accept_teleportation").varint(1).take());
        }
        h.id = peers.front();
        sessions.process(h.network, h.out, *h.engine);
        commit();
        if (h.queue.size()) commit();
        require(!h.queue.size(), "initial recipe awards committed before commands");
        sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        for (unsigned i = 0; i < peers.size(); ++i) h.selected(peers[i], read[i], {});
    }
    void commit() {
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
    }
    void command(std::string_view text) {
        h.command(text);
        sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
    }
    std::vector<Bytes> poll(unsigned i) {
        return h.selected(peers[i], read[i], {h.packet("system_chat"), h.packet("recipe_book_add"), h.packet("recipe_book_remove")});
    }

    // One sequence per command and recipient. Each record contains
    // the number of packets followed by ordered SHA-256 digests.
    void record(protocol::Writer& result, std::string_view input) {
        command(input);
        for (unsigned i = 0; i < peers.size(); ++i) {
            const auto packets = poll(i);
            result.i32(static_cast<std::int32_t>(packets.size()));
            for (const auto& packet : packets) result.string(storage::sha256_hex(packet));
        }
    }
};

void limits(const char* version, const std::shared_ptr<const server::ServerData>& data) {
    RecipeHost test(version, data);
    auto& h = test.h;
    const auto first = h.queue.next_admission();
    h.queue = CommandQueue(2, first);
    test.command("recipe give @a diamond_sword");
    require(!h.queue.size() && h.queue.next_admission() == first && test.poll(1).empty() && test.poll(2).empty() &&
            test.poll(0).size() == 1, "refuse before touching any recipient");
    test.command("recipe give carol diamond_sword");
    require(h.queue.size() == 1 && test.poll(2).size() == 1, "last player could still unlock the recipe");
    test.command("recipe give @a diamond_sword");
    require(h.queue.size() == 1 && test.poll(1).empty() && test.poll(2).empty(), "two more mutations would not fit");
    test.commit();
    test.poll(0);
    test.command("recipe give @a diamond_sword");
    require(h.queue.size() == 2 && test.poll(0).size() == 2 && test.poll(1).size() == 1 && test.poll(2).empty(),
            "charge only actual crafting changes");
    require(h.queue.all_pending([](auto, const auto& body, auto) {
        const auto* update = contracts::get_if<KnowRecipes>(&body);
        return update && update->known && !update->replace && update->recipes.size() == 1;
    }), "one crafting admission per changed recipient");
    test.commit();
    test.command("recipe take @a diamond_sword");
    require(!h.queue.size() && test.poll(1).empty() && test.poll(2).empty(), "no partial removals");
    h.queue = CommandQueue(3, h.queue.next_admission());
    test.command("recipe take @a diamond_sword");
    require(h.queue.size() == 3 && h.queue.all_pending([](auto, const auto& body, auto) {
        const auto* update = contracts::get_if<KnowRecipes>(&body);
        return update && !update->known && update->recipes.size() == 1;
    }), "all three still had the recipe");
    test.commit();
    for (bool verified : {false, true}) {
        RecipeHost restricted(version, data, verified, verified);
        restricted.command("recipe give @a diamond_sword");
        require(!restricted.h.queue.size() && restricted.poll(1).empty() && restricted.poll(2).empty(),
                "disabled commands and mixed verification both deny the entire group");
    }
}

CIRCUIT_TEST("operator recipe sequences match both independent three-recipient sessions and preflight capacity") {
    constexpr std::string_view inputs[]{
        "recipe take @a diamond_sword",
        "recipe give bob diamond_sword",
        "recipe give bob minecraft:diamond_sword",
        "recipe give @a diamond_sword",
        "recipe give @a diamond_sword",
        "recipe take @a[name=bob] diamond_sword",
        "recipe take @a diamond_sword",
        "recipe take @a diamond_sword",
        "recipe give @s oak_planks",
        "recipe take @p minecraft:oak_planks",
        "recipe give BOB oak_planks",
        "recipe take BoB oak_planks",
        "recipe give @a[name=!alice] oak_planks",
        "recipe give @a oak_planks",
        "recipe take @a[distance=..1] oak_planks",
        "recipe take @e[type=player] oak_planks",
        "recipe give @a[name=nobody] oak_planks",
        "recipe give Nobody oak_planks",
        "recipe give @s minecraft:missing",
        "recipe take alice example:no_such_key",
        "recipe give alice minecraft:map_extending",
        "recipe give alice minecraft:armor_dye",
        "recipe give @s Bad:Key",
        "recipe",
        "recipe give",
        "recipe take @s",
        "recipe list",
        "recipe take @s oak_planks extra",
        "recipe give @a minecraft:cobblestone_slab_from_cobblestone_stonecutting",
        "recipe take @a cobblestone_slab_from_cobblestone_stonecutting",
        "recipe give alice *",
        "recipe give @s *",
        "recipe give @a *",
        "recipe take carol diamond_sword",
        "recipe take carol diamond_sword",
        "recipe take @a *",
        "recipe take @a *",
        "recipe give @a oak_planks",
    };
    constexpr std::string_view hashes[]{
        "e01d086d54a14dfe78860020540d464eabf660de9c69018e7bdbf5dab833054f",
        "6f27b757cea57775bbeeb6569bb5f3cca2a6aae4292aa94156072b21983d5e9b",
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        limits(version, data);
        RecipeHost test(version, data);
        protocol::Writer result;
        for (auto input : inputs) test.record(result, input);
        require(storage::sha256_hex(result.take()) == hashes[bundle.protocol == 772], "exact recipient sequences");
        test.commit();
    }
}

} // namespace
} // namespace circuit::test::avatar
