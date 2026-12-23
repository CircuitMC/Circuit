// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/anvil_projectiles.hpp"
#include "../../src/view/command_help.hpp"
#include "../../src/view/data_command.hpp"
#include "../../src/view/storage_command.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <array>

namespace {
using namespace circuit;
using namespace circuit::test;
namespace shots = circuit::server::anvil::projectiles;

CIRCUIT_TEST("only authorized v15 entity reads add the terminal target to the existing data tree") {
    // The four previous menus keep their byte hashes. In this larger
    // command set only executable bits change, on one target and ten
    // source nodes for from and string across the five operations. The
    // trees include setworldspawn and match the official commands reports.
    constexpr std::string_view hashes[2][2] = {
        {"35521085ba160bf820aa5e76cd5691029e57af84df133a00f627c8e85ad719b1",
         "376c9c86c15ad5404c1606ba023253e79d3a2fe965835d601b14fbec042b758e"},
        {"49db93290ac91d926e4e40dc66feca60415044ee8ea44eb0b83676a5e85a0a50",
         "9fa9ff351069929950777e91d4926002caa1ccd300ef4a2f2e556069987b0b75"}
    };
    constexpr view::ExtraCommands current{.effects = true, .spawnpoint = true, .recipes = true, .spectate = true,
        .attributes = true, .items = true, .clear = true, .default_mode = true, .give = true,
        .block_source = true, .block_target = true, .data = true, .player_data = true, .storage = true, .entity_data = true};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& previous = **BundleRegistry::select_for_replay(version, player_rules);
        const auto visible = [](const view::OperatorMenu& menu) { return menu.help && view::entity_data_commands(*menu.help); };
        require(!visible(view::operator_menu(previous, 2, true, true, current)) &&
                !visible(view::operator_menu(bundle, 2, false, true, current)) &&
                !visible(view::operator_menu(bundle, 2, true, true, {.player_data = true, .entity_data = true})) &&
                !visible(view::operator_menu(bundle, 2, true, true, {.data = true, .entity_data = true})) &&
                !visible(view::operator_menu(bundle, 2, true, true, {.data = true, .player_data = true})),
                "all prerequisites are independent");
        for (std::optional<std::uint8_t> difficulty : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
            const auto menu = view::operator_menu(bundle, difficulty, true, true, current);
            require(visible(menu) && storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][difficulty.has_value()],
                    "only the supported menu exposes whole projectile snapshots");
            const auto usage = command_usage(*menu.help, "data get");
            require(usage && usage->front() == "/data get entity <target> [<path>]", "help follows the terminal bit");
        }
    }
}

CIRCUIT_TEST("read-only projectile queries reproduce both releases' whole arrow and eight field replies") {
    // Frozen at (.5, -60, .5), summon arrow ~ ~2 ~ {Tags:["p"],pickup:1b}.
    // Keep both captured UUIDs, including the hover contents and UUID path.
    constexpr entity::Uuid ids[]{entity::Uuid{0xf35919701f28452eULL, 0xb786fe13a98d67ceULL},
                                 entity::Uuid{0x6ee7aa5ce7cc415cULL, 0xb6a39d705dec8ebcULL}};
    constexpr std::string_view packets[2][9] = {
            {"0f5ac376cdbf9127855de07249ee3f91859beecd169ab6406606129418fa2a95",
             "3f5fc184a7620238a45a6d8fa5ba08930b7052e37611068710e71e6d48e4f7de",
             "598f97d498dca1be5eedd208f5edcd2d6c7c5f4eeedf04a44749cfa493ab90a8",
             "bd51737800a8f8c1ff242c5990b6b847e4d3e65af9b643d95f16b49188139920",
             "102a01422550c072a2ae8bac5fae111ba11af459ff404a6132d99c770e573d3d",
             "51efcc616b826d53d49cf1aa17510821ba2adff7cc99131b1d59b9611633e778",
             "ba093539ded08e7623820b4a05d37ae2c99b1e322ad733ac1d41db9426599f2a",
             "67ed4b59bc840b5108e003e08ce4d51c3bae0d06bd227a1bc09a9ef794f9046e",
             "a941c2a6fb9852fb84400d88e02cff7ef1a54f28a7ae5289d67f93572c0f6fad"},
            {"14756390a803b9d811323196c75cea2b0e7b99a71ce26f990b6c3732d7b2ec1a",
             "5742ba983ed5685fb9145a6a8c57792df71bd04f18a3c0621f757a6b49176b1f",
             "01e3e8e72f61309f2044bebf4a17e04e7b6f6b4c603fcff2cc6c78d455a4b5e2",
             "7314336d0f763ccbf64a131908164cc7e7abbada58d5673f21b6b6b2acdc0101",
             "cc8a74c5415ba4b502f7a425ee41bbabb78ef8f7f4a47090a53b6f24a153a4dc",
             "6727a67a87d70ac533b516e6c1906f508d0d296a551d4e5b070b763ab03462d1",
             "2b6605238a22cdccf14488766014c37337ea9a534969307fd5ab1b8ce771f813",
             "93f2672643856cbe803a12e25bd4e1334f5875d0b59e93e7e54202f3cbf86537",
             "a469cd4565e4a88743990bec6064ea946b969cf887645398894bf99d42b60af8"}
    };
    constexpr std::string_view keys[]{"UUID", "Pos", "item", "pickup", "pickup", "Tags", "LeftOwner", "Health", ""};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release)};
        const server::Wire wire(bundle.protocol);
        const bool modern = bundle.protocol == 772;
        Entity e{EntityKind::arrow};
        e.uuid = ids[modern];
        e.position = {.5, -58, .5};
        auto& shot = e.arrow().shot.emplace();
        shot.has_origin = true;
        shot.ownerless = true;
        shot.extinguished = !modern;
        require(e.set_projectile_tags(EntityTags::make({"p"}).value()), "arrow tags");
        const auto send = [&](std::span<const std::string_view> path) {
            return wire.system_chat(view::entity_data_query(path, e, bundle, tables, wire, palette));
        };
        const auto before = e;
        for (std::size_t i = 0; i < std::size(keys); ++i) {
            const std::array<std::string_view, 2> args{keys[i], "2.5"};
            const auto count = keys[i].empty() ? 0u : i == 4 ? 2u : 1u;
            const auto result = send(std::span(args).first(count));
            require(storage::sha256_hex(result) == packets[modern][i], std::string("official packet for ") + std::string(keys[i]));
        }
        require(before == e && !shots::supported(e, bundle, avatar::level), "inspection grants no persistence rights");
        const auto one = [&](std::string_view path) { return send(std::span{&path, 1}); };
        require(one("UUID[0]") != one("UUID[-1]") && one("Pos[0]") == one("Pos[-1]") &&
                one("Motion[0]") == one("Motion[-1]") && one("Tags[]") == one("Tags[0]"), "vector and tag indices");
        const auto unsupported = wire.system_chat(protocol::nbt::colored_text("Unsupported entity data query.", "red"));
        shot.has_origin = false;
        require(one("item") == unsupported, "legacy arrows do not invent launch history");
        e.set_kind(EntityKind::snowball);
        auto& player_throw = e.snowball().thrown.emplace();
        player_throw.owner = {1, 5};
        require(send({}) == unsupported && one("HasBeenShot") == unsupported && one("Fire") == unsupported &&
                one("Owner") != unsupported && one("Item.id") != unsupported, "partial records never invent missing fields");
    }
}

CIRCUIT_TEST("entity data requests resolve published UUIDs privately and reject pending commands") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        avatar::Host host(version, portal_rules);
        view::Sessions sessions(host.bundle, [&] {
            view::Sessions::Config config{2, 2, 1, 64, 1000, avatar::start};
            config.allow_local_commands = true;
            const auto menu = view::operator_menu(host.bundle, 2, true, false,
                                                  {.data = true, .player_data = true, .storage = true, .entity_data = true});
            config.local_command_tree = host.out.share(menu.packet);
            config.command_help = menu.help;
            return config;
        }(), host.queue);
        sessions.restore(host.engine->dump());
        host.join();
        auto other = host.network.connect(host.bundle.protocol);
        const auto bob = other->id();
        host.network.admit({other, {protocol::Uuid{1, 6}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        host.network.receive(bob, host.play("accept_teleportation").varint(1).take());
        const auto process = [&] {
            sessions.process(host.network, host.out, *host.engine);
            host.out.flush();
        };
        const auto tick = [&] {
            process();
            sessions.prepare_tick(*host.engine);
            host.engine->advance(host.queue.drain());
            sessions.publish(*host.engine, host.out);
            host.out.flush();
        };
        tick();
        SummonEntity egg{"minecraft:egg", {2.5, 22, 2.5}, {}};
        egg.projectile.emplace().item = {items::egg, 1};
        host.queue.admit(egg).value();
        tick();
        tick();
        const int chat = host.packet("system_chat");
        std::size_t observer{};
        host.selected({chat});
        host.selected(bob, observer, {chat});
        const auto state = host.engine->dump();
        const auto& actors = state.overworld().entities;
        require(actors.size() == 1 && actors.front().kind == EntityKind::egg, "a published projectile");
        const auto id = actors.front().uuid;
        const auto uuid = protocol::Uuid{id.high, id.low}.text();
        const auto query = [&](std::string_view target, std::string_view path = "Item.id") {
            host.command("data get entity " + std::string(target) + (path.empty() ? "" : " " + std::string(path)));
            process();
            auto replies = host.selected({chat});
            require(replies.size() == 1 && host.selected(bob, observer, {chat}).empty(), "only the issuer sees the reply");
            return replies.front();
        };
        const auto& tables = *protocol::ContentTables::for_protocol(host.bundle.protocol);
        const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(host.bundle.schema.content_release)};
        constexpr std::array<std::string_view, 1> key{"Item.id"};
        const auto expected = host.wire.system_chat(view::entity_data_query(key, actors.front(), host.bundle,
                                                                            tables, host.wire, palette));
        require(query("@n[type=egg]") == expected && query(uuid) == expected &&
                query("@e[type=egg,limit=1,sort=nearest]") == expected && query("@n[type=arrow]") != expected &&
                query("@s", "") == host.wire.system_chat(protocol::nbt::colored_text("Unsupported player data query.", "red")),
                "direct and selected reads agree without exposing whole players");
        require(host.engine->dump() == state && !host.queue.size(), "no command or world mutation");
        const std::string modify = "data modify storage audit:flight ";
        const std::string from = " from entity @n[type=egg]";
        host.command(modify + "shot set" + from);
        host.command(modify + "label set string entity " + uuid + " Item.id 10");
        host.command(modify + "list set value []");
        host.command(modify + "list append" + from + " Item");
        host.command(modify + "list prepend" + from + " Item");
        host.command(modify + "list insert 1" + from + " Item");
        host.command(modify + "object set value {extra:1b}");
        host.command(modify + "object merge" + from + " Item");
        process();
        require(host.queue.size() == 8 && host.engine->storage_snapshot().empty() &&
                query("@n[type=egg]") == expected, "only storage writes can precede another actor read");
        tick();
        view::StorageView saved;
        const auto raw = host.engine->storage_snapshot();
        require(saved.restore(raw.image()).has_value(), "reopen the committed image");
        const auto root = saved.read("audit:flight");
        require(root && root->find("shot") && root->find("label") && root->find("list") && root->find("object"),
                "all five operations survived publication");
        const auto& snapshot = *root->find("shot");
        const auto& elements = root->find("list")->items();
        const auto& object = *root->find("object");
        require(snapshot.find("UUID") && snapshot.find("Item") && snapshot.find("Pos") && !snapshot.find("id") &&
                root->find("label")->text() == "egg" && elements.size() == 3 &&
                std::ranges::all_of(elements, [&](const auto& element) { return element == *snapshot.find("Item"); }) &&
                object.find("id") && object.find("id")->text() == "minecraft:egg" && object.find("extra"),
                "copy the complete actor, its selected children and substring from one published snapshot");
        host.selected({chat});
        host.command(modify + "copy set from entity @s");
        host.command(modify + "copy set from entity @e[type=egg] Item");
        host.command(modify + "copy set from entity @n[type=arrow] Item");
        process();
        require(!host.queue.size(), "no whole player, oversized selector or missing target becomes a write");
        host.selected({chat});
        host.queue.admit(SetDayTime{23}).value();
        host.command(modify + "copy set" + from + " Item");
        process();
        require(host.queue.size() == 1 && host.engine->storage_snapshot() == raw,
                "an unpublished world change blocks an entity copy");
        host.selected({chat});
        require(query(uuid) == host.wire.system_chat(protocol::nbt::colored_text("Entity data is not yet available.", "red")),
                "an earlier write blocks access to a stale actor");
    }
}
} // namespace
