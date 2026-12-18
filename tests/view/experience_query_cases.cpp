// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {
// Independent operator sessions with the same synthetic offline identity.
// Each digest includes the packet ID and the full non-overlay component.
constexpr PlayerKey bob{0x8e28915920343a16ULL, 0x96b99fa637848b3bULL};
constexpr PlayerKey carol{7, 15};

auto join_target(Host& h, PlayerKey key, std::string name) {
    auto peer = h.network.connect(h.bundle.protocol);
    h.network.admit({peer, {protocol::Uuid{key.hi, key.lo}.text(), std::move(name), false, {}}, "en_us", 2, 127, 1});
    h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
    return peer;
}

CIRCUIT_TEST("experience queries use one published target and the versioned operator replies") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true);
        h.join();
        auto peer = join_target(h, bob, "bob");
        h.tick();
        const int v = h.bundle.protocol == 772;
        const auto chat = h.packet("system_chat");
        h.selected({});
        std::size_t read{};
        h.selected(peer->id(), read, {});
        const auto first = h.queue.next_admission();
        for (auto command : {"experience query BOB points", "xp query nobody points", "xp query @a levels",
                             "experience query bob", "xp query bob point"})
            h.command(command);
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto replies = h.selected({chat, h.packet("set_experience")});
        constexpr std::string_view expected[][2] = {
            {"6a5bc0a89684176efabbf792fd1af406c802ce549990c30730bb104d239cfa1c",
             "b50b4883fa60217cce38dce0866e09ee5b6229c2bc74207f18a74428b0b4e9b2"},
            {"bc5fb1212facf732dd2869ef7843f2ec9505c1e3210b8c5b485091ddcce2ff4f",
             "b4798c99d2612a4b38f09adbc4cdd1c91362efb759ad5e37b3e172acea9eeba0"},
            {"31226e8538704db61fbe06c2ffd52ca52798d044518244fe3ffac03407848a01",
             "844a8135d0ad586b1378e8741e05eacda0cb66f884cf2fb313d3c64ee7b0763f"},
            {"af88a6a73b51253e10af4a7fa1f6af0f6163d740a8a2109c3d04f5d2759d609e",
             "a4b51145fe8a701fbeb2f1f26ccb7de28cf05eb719c06b45a31777f0e56ad72f"},
            {"c27f9b1b6338816d169e8296ebf4caa4a1c22cec14361ab99c934ece87375776",
             "e0e0ac72a932ae343006c0a095313c1451ecc6e73f5cc2865a69a80be8ecbd29"},
            {"2283483ff151d1af4f5ac92439e782ae4cad31f75eef1e2701ae62077022e2eb",
             "87821f50299126491f38051bcd3c2b3a6fe2774c3dfbf0f3c96464faf50eb548"},
            {"e2053aff65163f1d10bc06d825dda794f240024b62cf2ce027f538214705ef75",
             "ad402f0563cb623ba575ab09a36cefc4f39d5c7ac65486baf75fc547687fd59d"},
            {"06bd420c504e269864c1bf3bdd5e456d336b08e7e80d6adc44d0d8d2f69791bc",
             "8eb92f6ee3348d63812f97807c07e76683fb82ffe25dcb7eab4f3a1617ddfd0b"}
        };
        require(h.queue.next_admission() == first && replies.size() == std::size(expected) &&
                    h.selected(peer->id(), read, {chat}).empty(), "no admission or public query output");
        for (std::size_t i = 0; i < replies.size(); ++i)
            require(storage::sha256_hex(replies[i]) == expected[i][v], "both translations and cursor context");
        h.command("xp set bob 3");
        h.command("experience query bob points");
        h.tick();
        constexpr std::string_view committed[] = {"d3939ba89f59747cc3c19770a6c34881a6f809084670f23d6409ff88a7d537cd",
             "161c6b1b5905f3216eda1ccfe541794c8cd199d075ffe47fb62e3eac50c5c479"};
        const auto changes = h.selected({chat});
        require(changes.size() == 2 && changes.front() == h.wire.system_chat(
                    protocol::nbt::colored_text("Wait for the current experience update.", "red")) &&
                    storage::sha256_hex(changes.back()) == committed[v],
                "the unresolved read fails before the later assignment receipt");
        h.command("xp query @a[limit=1,name=bob] points");
        h.command("experience query @p[name=bob] levels");
        h.tick();
        const auto published = h.selected({chat});
        constexpr std::string_view result[][2] = {
            {"7ed6ed0c533a91e24b70908e03ac7a8338dc133f086075588de238c26b0eec27",
             "1aa528bcace3296478131a1cdd401b08bd0d9df1a6e55ddf67b7c0b43557afce"},
            {"2b83d662d56b8449bd6c1797fb4cd2375eaf7018e950887d3293eb9d2659e27b",
             "6d1474c44f5b8391cd9f141dd63c1b5e3b7b6a84f24a514a607766325b62a836"}
        };
        require(published.size() == 2 && storage::sha256_hex(published[0]) == result[0][v] &&
                storage::sha256_hex(published[1]) == result[1][v], "published points and level use integer arguments");
    }
}

CIRCUIT_TEST("experience groups report selected players only after at least one grant commits") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, true, {}, false, 3);
        h.join();
        auto b = join_target(h, bob, "bob");
        auto c = join_target(h, carol, "carol");
        h.tick();
        const int v = h.bundle.protocol == 772;
        const auto chat = h.packet("system_chat");
        std::size_t br{}, cr{};
        h.selected(b->id(), br, {});
        h.selected(c->id(), cr, {});
        h.selected({});
        const auto first = h.queue.next_admission();
        h.command("xp set bob 3");
        h.command("experience set @a[name=!Alice] 5 levels");
        h.command("experience set @a 8 points");
        h.command("xp add @a[name=!Alice] 1 levels");
        h.command("xp set @a 1000 points");
        h.sessions.process(h.network, h.out, *h.engine);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.selected({chat}).empty() && h.queue.next_admission() == first + 11,
                "no receipt without a simulation verdict");
        h.tick();
        constexpr std::string_view expected[][2] = {
            {"d3939ba89f59747cc3c19770a6c34881a6f809084670f23d6409ff88a7d537cd",
             "161c6b1b5905f3216eda1ccfe541794c8cd199d075ffe47fb62e3eac50c5c479"},
            {"a18ae577d3fbdbccb7f1ce532d9893e6c11dda41bc96de251fd0281dd03be5ba",
             "9a1554a7d2aa2cae42b95983bf4a5e199a3c3d242fb92b2c7700f32e23dc6f4f"},
            {"9a5008ab371fa06d8bb3ae14a251482272fa68ea43f557ffcb8596bbb7b632ad",
             "44dc8ac8e4fb23a48e3a4a97757b62851278ba05108a46d0bf10910627bcfa16"},
            {"10744cb07db346ba8d17e6c8549a4cbfc624877ac3104650e9b3c794b5a44f8d",
             "7239ccfbab782e3219d6dd71ad5c7a5c49cfb8412a0aaa633ef3c7bdfbc9b6cf"},
            {"8cbbd5c1d1c924a5d5bf358e70d5bd2a8f7ea141cef1bece85cf9236d39ab402",
             "ca2d95a79b2c66f0c178917c4a41b557005e73b56c690acdabe8c7de6090323b"},
            {"a63e1bcf80f03acff97aced26fc87f28ed1329ca3987dd8977e1bac398c2f41a",
             "1e72e9267f8c91723046771d7c2d1f9ffa7c120c4e1c741dbe7c7047760f148a"},
            {"bc5fb1212facf732dd2869ef7843f2ec9505c1e3210b8c5b485091ddcce2ff4f",
             "b4798c99d2612a4b38f09adbc4cdd1c91362efb759ad5e37b3e172acea9eeba0"}
        };
        const auto replies = h.selected({chat});
        require(replies.size() == 5 && h.selected(b->id(), br, {chat}).empty() && h.selected(c->id(), cr, {chat}).empty(),
                "only the sender gets one reply per command");
        for (std::size_t i = 0; i < replies.size(); ++i)
            require(storage::sha256_hex(replies[i]) == expected[i][v], "operator reply bytes and group order");
        require(h.engine->player(player)->xp_progress == 0 && h.engine->player(bob)->xp_level == 6 &&
                    h.engine->player(bob)->xp_progress == 8.0f / 17 && h.engine->player(carol)->xp_progress == 8.0f / 17,
                "the three-person receipt includes the member who could not receive eight points");
        h.command("xp add BOB -5 points");
        h.tick();
        const auto removal = h.selected({chat});
        require(removal.size() == 1 && storage::sha256_hex(removal.front()) == expected[5][v], "signed single argument");
        const auto after = h.queue.next_admission();
        h.command("xp add @a[name=nope] 1 levels");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto missing = h.selected({chat});
        require(h.queue.next_admission() == after && missing.size() == 1 &&
                    storage::sha256_hex(missing.front()) == expected[6][v], "empty selection never claims a grant");
        h.tick({ChangeExperience{bob, 7, true, true}});
        require(h.selected({chat}).empty(), "no replay or reply to a change outside the command session");
    }
}

CIRCUIT_TEST("experience and kill receipts follow admission order after death announcements") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true);
        h.join();
        const auto b = join_target(h, bob, "bob");
        h.tick();
        h.tick({ChangeExperience{bob, 3, true, true}});
        require(h.engine->player(bob)->xp_level == 3, "enough experience to drop orbs");
        h.selected({});
        auto mark = h.read;
        h.command("xp set bob 3 points");
        h.command("kill bob");
        h.command("xp set Alice 1000 points");
        h.tick();
        const auto chat = h.packet("system_chat");
        const auto messages = h.selected({chat});
        require(messages.size() == 4 && h.engine->player(bob)->avatar->living.dead,
                "one death announcement followed by three verdicts");
        const auto orb = h.packet(h.bundle.protocol == 772 ? "add_entity" : "add_experience_orb");
        const auto ordered = h.selected(h.id, mark, {chat, orb});
        require(ordered.size() > messages.size() && std::ranges::equal(messages, std::span{ordered}.first(messages.size())),
                "all confirmations precede the experience drops");
        constexpr std::string_view expected[][2] = {
            {"d3939ba89f59747cc3c19770a6c34881a6f809084670f23d6409ff88a7d537cd",
             "161c6b1b5905f3216eda1ccfe541794c8cd199d075ffe47fb62e3eac50c5c479"},
            {"a1498a1e61960b113f8f4439bfd77be7edd1c882b023c9d6f900fb44365a8b35",
             "659291ea34e2dff88ea76e853ef9f682dddbc54216852ab25d663ea62e079b08"},
            {"8cbbd5c1d1c924a5d5bf358e70d5bd2a8f7ea141cef1bece85cf9236d39ab402",
             "ca2d95a79b2c66f0c178917c4a41b557005e73b56c690acdabe8c7de6090323b"}
        };
        for (std::size_t i = 0; i < std::size(expected); ++i)
            require(storage::sha256_hex(messages[i + 1]) == expected[i][h.bundle.protocol == 772], "interleaved replies");
        h.tick();
        require(h.selected({chat}).empty(), "completed notices are gone");
    }
}

CIRCUIT_TEST("experience receipts distinguish the sender from the recipient through slot reuse") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true);
        h.join();
        const auto original = join_target(h, bob, "bob");
        h.tick();
        const auto chat = h.packet("system_chat");
        h.selected({});
        h.command("xp set bob 3");
        h.sessions.process(h.network, h.out, *h.engine);
        h.network.leave(original->id());
        const auto replacement = join_target(h, carol, "carol");
        h.tick();
        require(replacement->id().slot == original->id().slot && replacement->id().generation != original->id().generation,
                "the recipient slot was reused");
        const auto contains = [](const Bytes& packet, std::string_view phrase) {
            return std::string_view(reinterpret_cast<const char*>(packet.data()), packet.size()).contains(phrase);
        };
        const auto xp_count = [&](const auto& packets) {
            return std::ranges::count_if(packets, [&](const Bytes& body) { return contains(body, "commands.experience."); });
        };
        std::size_t seen{};
        require(xp_count(h.selected({chat})) == 1 && !xp_count(h.selected(replacement->id(), seen, {chat})),
                "the reply still belongs to the initiating connection");
        h.command("xp set carol 1");
        h.sessions.process(h.network, h.out, *h.engine);
        h.network.leave(h.id);
        const auto newer = join_target(h, player, "Alice");
        h.tick();
        std::size_t received{};
        require(h.id.generation != newer->id().generation && newer->id().slot == h.id.slot &&
                    h.engine->player(carol)->xp_progress == 1.0f / 7 &&
                    !xp_count(h.selected(newer->id(), received, {chat})), "no private reply after operator replacement");
    }
}

CIRCUIT_TEST("group kill publishes after both deaths and reports an already dead target once") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, true, {}, false, 3);
        h.join();
        const auto b = join_target(h, bob, "bob");
        const auto c = join_target(h, carol, "carol");
        h.tick();
        h.selected({});
        const int v = h.bundle.protocol == 772;
        const auto chat = h.packet("system_chat");
        constexpr std::string_view messages[][2] = {
            {"8bea23517ccc711c5751e92844163669bbe197c68c4eb7b6668c3b111aaa3c9a",
             "8a12203fcb46c668f5ce322f5b0650a3888e026d7d3fd589921362723f48d769"},
            {"a1498a1e61960b113f8f4439bfd77be7edd1c882b023c9d6f900fb44365a8b35",
             "659291ea34e2dff88ea76e853ef9f682dddbc54216852ab25d663ea62e079b08"}
        };
        h.command("kill @a[name=!Alice]");
        h.tick();
        const auto group = h.selected({chat});
        require(h.engine->player(bob)->avatar->living.dead && h.engine->player(carol)->avatar->living.dead &&
                !h.engine->player(player)->avatar->living.dead, "select the two other players");
        require(group.size() == 3 && storage::sha256_hex(group.back()) == messages[0][v],
                "the selected count follows both death messages");
        h.command("kill BOB");
        h.tick();
        const auto again = h.selected({chat});
        require(again.size() == 1 && storage::sha256_hex(again.front()) == messages[1][v],
                "the repeated command has a receipt but no second death");
        h.tick();
        require(h.selected({chat}).empty(), "one confirmation per group");
    }
}

CIRCUIT_TEST("kill refuses an oversized audience and never follows an operator into a reused connection slot") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true);
        h.join();
        const auto b = join_target(h, bob, "bob");
        h.tick();
        const auto first = h.queue.next_admission();
        h.queue = CommandQueue(1, first);
        for (auto command : {"kill @a", "kill nobody", "kill @a[limit=0]", "kill @e", "kill @s extra"})
            h.command(command);
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.next_admission() == first && h.queue.size() == 0, "whole audience or no change");
        h.queue = CommandQueue(64, first);
        h.command("kill bob");
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.next_admission() == first + 1, "the target was submitted before disconnect");
        h.network.leave(h.id);
        const auto next = join_target(h, carol, "carol");
        require(next->id().slot == h.id.slot && next->id().generation != h.id.generation, "actual slot reuse");
        h.tick();
        require(h.engine->player(bob)->avatar->living.dead, "the submitted action remains valid");
        std::size_t read{};
        for (const auto& packet : h.selected(next->id(), read, {h.packet("system_chat")}))
            require(std::string_view(reinterpret_cast<const char*>(packet.data()), packet.size()).find("commands.kill.")
                        == std::string_view::npos, "the new operator cannot receive a prior receipt");
    }
}

CIRCUIT_TEST("item cleanup refuses an incomplete command queue and preserves other entities") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true);
        h.join();
        h.tick(); // load the spawn column before spawning entities
        h.tick({SpawnItem{{4.5, 1, 4.5}, {}, {items::stone, 1}, 32767},
                SpawnItem{{8.5, 1, 4.5}, {}, {items::stone, 1}, 32767},
                SummonEntity{"minecraft:experience_orb", {6.5, 1, 4.5}, {}, 80, 0, 7, 1, 0}});
        require(h.engine->dump().overworld().entities.size() == 3, "two distinct items and one orb");
        const auto first = h.queue.next_admission();
        h.queue = CommandQueue(1, first);
        h.command("kill @e[type=item]");
        h.sessions.process(h.network, h.out, *h.engine);
        require(!h.queue.size() && h.queue.next_admission() == first, "do not remove only the first item");
        h.queue = CommandQueue(64, first);
        h.command("kill @e[type=item]");
        h.tick();
        const auto world = h.engine->dump();
        require(world.overworld().entities.size() == 1 &&
                    world.overworld().entities.front().kind == gameplay::EntityKind::experience_orb, "only the orb remains");
    }
}

CIRCUIT_TEST("experience reads and player kill selectors require permission and the live player projection") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (int path : {0, 1, 2}) {
            Host h(game, path == 1 ? identity_rules : player_rules, nullptr, 0, path != 0, {}, false, 2, false,
                   runtime::server_engine_factory(), std::numeric_limits<std::size_t>::max(),
                   path == 2 ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
            h.join();
            h.tick();
            h.selected({});
            const auto first = h.queue.next_admission();
            h.command("kill @a");
            h.command("xp query @s points");
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            require(h.queue.next_admission() == first && h.selected({h.packet("system_chat")}).empty(),
                    "no expanded actions or query feedback");
            h.command("kill @s");
            h.sessions.process(h.network, h.out, *h.engine);
            require(h.queue.next_admission() == first + (path == 2), "the legacy self command remains available");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
