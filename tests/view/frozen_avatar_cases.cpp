// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/gameplay/food.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {
struct PausedPlayers : Host {
    static constexpr PlayerKey observer{11, 12};
    std::shared_ptr<server::ServerData> definitions;
    std::unique_ptr<runtime::Engine> closed;
    net::ConnId peer;
    std::size_t offset{};

    static std::shared_ptr<server::ServerData> make_data(const char* version) {
        const auto& profile = **BundleRegistry::select_for_replay(version, portal_rules);
        auto data = std::make_shared<server::ServerData>();
        data->registries = *server::synced_registries(profile.protocol);
        auto game = std::make_shared<GameData>();
        game->death_protection_of = [](const ItemStack& stack) -> std::optional<GameData::DeathProtection> {
            if (stack.item == items::totem_of_undying) return food::totem();
            return {};
        };
        data->game = std::move(game);
        return data;
    }

    explicit PausedPlayers(const char* version) : PausedPlayers(version, make_data(version)) {}
    PausedPlayers(const char* version, std::shared_ptr<server::ServerData> data,
                  std::shared_ptr<const view::CommandHelp> help = {})
        : Host(version, portal_rules, nullptr, 0, true, data, false, 2, false, engine_under_test(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, std::move(help)),
          definitions(std::move(data)) {
        join();
        const auto connection = network.connect(bundle.protocol);
        peer = connection->id();
        network.admit({connection, {protocol::Uuid{observer.hi, observer.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(peer, play("accept_teleportation").varint(1).take());
        tick({SetDifficulty{2}, SetGameRule{"naturalRegeneration", 0}, SetGameRule{"keepInventory", 0}});
    }

    void pause() {
        const auto state = engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = definitions->game;
        closed = engine_under_test()(bundle, 7, options, &state);
        sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, out);
        selected({});
        selected(peer, offset, {});
    }
    auto requests() {
        sessions.process(network, out, *closed);
        sessions.prepare_frozen();
        sessions.prepare_frozen_players(*closed);
        return queue.drain();
    }
    void publish() {
        sessions.publish(*closed, out);
        out.flush();
        require(engine->time() == closed->time(), "personal turns leave the world clock unchanged");
    }
    void resume() {
        sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, out);
        sessions.prepare_tick(*closed);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
        require(engine->time() == closed->time() + 1, "one world step closes the prefix");
    }
    std::vector<int> feedback() const {
        return {packet("damage_event"), packet("update_mob_effect"), packet("remove_mob_effect"),
                packet("player_combat_kill"), packet("entity_event"), packet("container_set_slot"),
                packet("set_health")};
    }
    int number() const { return sessions.find(id)->number; }
    bool slot(const Bytes& frame, int index) const {
        auto event = protocol::open_packet(frame).value();
        if (event.id != packet("container_set_slot") || event.fields.varint().value() != 0) return false;
        (void)event.fields.varint().value();
        return event.fields.i16().value() == index;
    }
    void wound() {
        tick({PlayerHurt{player, 19, static_cast<std::uint8_t>(Harm::magic)}});
        for (int n = 0; n < 20; ++n) tick();
    }
};

CIRCUIT_TEST("frozen statistics requests report a private baseline and one delta per player turn") {
    using enum circuit::contracts::StatisticKind;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        PausedPlayers h(version);
        const bool modern = h.bundle.protocol == 772;
        const int message = h.packet("award_stats");
        require(message == (modern ? 3 : 4), "statistics response packet id");
        circuit::contracts::Statistics zero;
        require(zero.set(h.bundle.protocol, custom, "minecraft:jump", 0) &&
                h.wire.statistics(zero) == protocol::Writer().varint(message).varint(1).varint(8)
                                                 .varint(modern ? 22 : 21).varint(0).take(),
                "zero is an entry and the jump registry index changes");
        h.pause();
        const auto request = [&] {
            h.input(h.play("client_command").varint(1).take());
            h.sessions.process(h.network, h.out, *h.closed);
            h.out.flush();
            require(h.selected(h.peer, h.offset, {message}).empty(), "never broadcast another player's statistics");
            return h.selected({message});
        };
        const auto first = h.closed->player(player)->statistics;
        const std::vector<Bytes> empty{h.wire.statistics({})};
        require(!first.empty() && request() == std::vector<Bytes>{h.wire.statistics(first)} && request() == empty,
                "second request in the same turn has an empty response");
        const auto batch = h.requests();
        const auto receipt = h.engine->apply_command_prefix(batch);
        h.sessions.commit_prefix(batch, receipt);
        h.publish();
        const auto& next = receipt.frozen_players.at(player).statistics;
        require(next.get(custom, "minecraft:play_time") == first.get(custom, "minecraft:play_time") + 1 &&
                request() == std::vector<Bytes>{h.wire.statistics(next, first)} && request() == empty,
                "a frozen clock update is visible exactly once before the next world step");
    }
}

CIRCUIT_TEST("questions about a player are answered in every turn of a frozen world") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto menu = view::operator_menu(bundle, 2, true, true, {.attributes = true, .items = true, .data = true, .player_data = true});
        PausedPlayers h(version, PausedPlayers::make_data(version), menu.help);
        const auto ask = [&](std::string_view text) {
            h.command(text);
            h.sessions.process(h.network, h.out, *h.closed);
            h.out.flush();
            const auto lines = h.selected({h.packet("system_chat")});
            require(lines.size() == 1, "one answer to one question");
            return std::string(reinterpret_cast<const char*>(lines.front().data()), lines.front().size());
        };
        const auto answered = [&](std::string_view when) {
            require(ask("attribute @s max_health get").contains("commands.attribute.value.get.success"), when);
            require(ask("data get entity @s foodLevel").contains("commands.data.entity.query"), when);
            require(ask("data get entity @s Pos").contains("commands.data.entity.query"), when);
            require(ask("data get entity @s SelectedItem").contains("commands.data.entity.query"), when);
        };
        h.tick({SetPlayerSlot{player, hotbar_first, {items::totem_of_undying, 1}}});
        h.pause();
        answered("before the first turn");
        for (int turn = 0; turn < 3; ++turn) {
            const auto batch = h.requests();
            h.sessions.commit_prefix(batch, h.engine->apply_command_prefix(batch));
            h.publish();
            answered("between two turns");
        }
        // Another player's step does not hide the one that was asked about.
        h.queue.admit(PlayerMove{PausedPlayers::observer, {1, 0, 1}}).value();
        answered("while somebody else moves");
        (void)h.queue.drain();
        h.queue.admit(PlayerMove{player, {1, 0, 1}}).value();
        require(!ask("data get entity @s Pos").contains("commands.data.entity.query"), "a waiting step withholds the place");
    }
}

CIRCUIT_TEST("frozen player feedback validates the complete receipt and consumes a totem before resuming") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        PausedPlayers h(version);
        h.tick({SetPlayerSlot{player, offhand_slot, {items::totem_of_undying, 1}}});
        h.wound();
        h.tick({PlayerEffect{player, 19, 0, 41}});
        h.pause();
        const auto batch = h.requests();
        require(batch.size() == 2 && std::ranges::all_of(batch, [](const auto& request) {
            return contracts::holds_alternative<PlayerFrozenTick>(request.body);
        }), "one player turn for each connected client");
        auto receipt = h.engine->apply_command_prefix(batch);
        const auto& saved = receipt.frozen_players.at(player);
        require(receipt.frozen_players.size() == 2 && receipt.frozen_protections.size() == 1 &&
                saved.slots[offhand_slot].empty() && saved.avatar && !saved.avatar->living.dead &&
                saved.avatar->living.absorption == 8 && h.closed->player(player)->slots[offhand_slot].count == 1,
                "the active turn spends the offhand and the closed snapshot retains it");
        const auto reject = [&](auto change) {
            auto bad = receipt;
            change(bad);
            bool failed = false;
            try { h.sessions.commit_prefix(batch, bad); }
            catch (const std::logic_error&) { failed = true; }
            require(failed, "a malformed snapshot must not change either peer's view");
        };
        reject([](auto& r) { r.frozen_players.erase(player); });
        reject([](auto& r) { r.frozen_players.at(player).player = PausedPlayers::observer; });
        reject([](auto& r) { r.frozen_players.at(player).avatar.reset(); });
        reject([](auto& r) { r.frozen_players.at(player).avatar->dimension = DimensionId::the_nether; });
        reject([](auto& r) { r.frozen_players.at(player).avatar->living.health = std::numeric_limits<float>::quiet_NaN(); });
        reject([](auto& r) { r.frozen_players.at(player).avatar->food = 21; });
        reject([](auto& r) { r.frozen_protections.clear(); });
        reject([](auto& r) { r.slots.clear(); });
        h.sessions.commit_prefix(batch, receipt);
        h.publish();
        const auto self = h.selected(h.feedback());
        const auto observer = h.selected(h.peer, h.offset, h.feedback());
        const auto status = h.wire.entity_event(h.number(), 35);
        const auto index = [&](const Bytes& packet) {
            require(std::ranges::count(self, packet) == 1, "one notification for the rescued player");
            return std::ranges::find(self, packet) - self.begin();
        };
        const auto activation = index(status);
        require(!self.empty() && protocol::open_packet(self.front())->id == h.packet("damage_event") &&
                index(h.wire.remove_mob_effect(h.number(), 19)) < activation &&
                index(h.wire.update_mob_effect(h.number(), 9, 1, 900, 14)) == activation - 3 &&
                index(h.wire.update_mob_effect(h.number(), 21, 1, 100, 14)) == activation - 2 &&
                index(h.wire.update_mob_effect(h.number(), 11, 0, 800, 14)) == activation - 1 &&
                h.slot(self.at(activation + 1), offhand_slot), "wound, cleared wither, three effects, activation, empty hand");
        require(observer == std::vector{self.front(), status}, "only damage and activation reach the other player");
        h.publish();
        require(h.selected(h.feedback()).empty() && h.selected(h.peer, h.offset, h.feedback()).empty(),
                "publishing the same closed tick cannot replay the protection");
        const auto next = h.requests();
        const auto second = h.engine->apply_command_prefix(next);
        require(second.frozen_players.at(player).avatar->living.health == 2 && second.frozen_protections.empty(),
                "the next independent player turn applies the regeneration pulse");
        h.sessions.commit_prefix(next, second);
        h.publish();
        require(h.selected(h.feedback()) == std::vector<Bytes>{h.wire.set_health(2, 20, 5)}, "single regenerated health update");
        h.resume();
        require(h.selected(h.feedback()).empty() && h.selected(h.peer, h.offset, h.feedback()).empty() &&
                h.engine->player(player)->slots[offhand_slot].empty(), "world advance does not repeat the turn's packets");
    }
}

CIRCUIT_TEST("frozen player feedback keeps a wither pulse in its dimension across thaw") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const auto other : {DimensionId::the_nether, DimensionId::the_end}) {
        PausedPlayers h(version);
        h.command(other == DimensionId::the_end ? "execute in the_end run tp @s 0.5 1 0.5 0 0" :
                                                 "execute in the_nether run tp @s 0.5 1 0.5 0 0");
        h.tick();
        h.confirm(2);
        h.tick();
        require(h.sessions.find(h.id)->dimension == other && !h.sessions.find(h.id)->awaiting_position,
                "the client completed its transfer");
        h.queue.admit(PlayerEffect{player, 19, 0, 41}, other).value();
        h.tick();
        h.pause();
        const auto batch = h.requests();
        require(batch.size() == 2 && std::ranges::count_if(batch, [&](const Command& request) {
            const auto* tick = contracts::get_if<PlayerFrozenTick>(&request.body);
            return tick && tick->player == player && request.dimension == other;
        }) == 1, "one request uses the destination dimension");
        const auto receipt = h.engine->apply_command_prefix(batch);
        require(receipt.frozen_players.at(player).avatar->living.health == 19 &&
                receipt.frozen_players.at(PausedPlayers::observer).avatar->living.health == 20,
                "the other dimension did not take damage");
        h.sessions.commit_prefix(batch, receipt);
        h.publish();
        const auto frames = h.selected(h.feedback());
        require(frames.size() == 2 && protocol::open_packet(frames.front())->id == h.packet("damage_event") &&
                frames.back() == h.wire.set_health(19, 20, 5), "one damage event and one private health update");
        require(h.selected(h.peer, h.offset, h.feedback()).empty(), "no cross-dimensional hit");
        h.resume();
        require(h.selected(h.feedback()).empty() && h.selected(h.peer, h.offset, h.feedback()).empty(),
                "neither client receives a repeated hit");
    }
}

CIRCUIT_TEST("frozen player contact publishes one shrieker event before the world clock resumes") {
    constexpr BlockPos at{0, 0, 2};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        PausedPlayers h(version);
        const auto type = registry::find_block(h.bundle.schema.content_release, "sculk_shrieker").value();
        h.tick({place(at, BlockState::registered(registry::block(type).default_state))});
        h.pause();
        h.queue.admit(PlayerMove{player, {.5, .5, 2.5}, 0, 0, true}).value();
        const auto batch = h.requests();
        const auto receipt = h.engine->apply_command_prefix(batch);
        auto malformed = receipt;
        const auto cue = std::ranges::find_if(malformed.events, [](const auto& event) {
            return event.kind == TraceKind::level_event && event.a == 3007;
        });
        require(cue != malformed.events.end() && cue->pos == at, "paired contact and world event");
        cue->c = 1;
        bool refused{};
        try { h.sessions.commit_prefix(batch, malformed); }
        catch (const std::logic_error&) { refused = true; }
        require(refused, "dirty reserved bit");
        h.sessions.commit_prefix(batch, receipt);
        h.publish();
        const auto frame = h.wire.level_event(3007, {at.x, at.y, at.z}, 0);
        const std::vector<int> ids{protocol::open_packet(frame)->id};
        require(std::ranges::count(h.selected(ids), frame) == 1 &&
                std::ranges::count(h.selected(h.peer, h.offset, ids), frame) == 1, "wearer and observer hear once");
        h.publish();
        h.resume();
        require(!std::ranges::count(h.selected(ids), frame) &&
                !std::ranges::count(h.selected(h.peer, h.offset, ids), frame), "no replay at thaw");
    }
}

CIRCUIT_TEST("frozen player feedback publishes one pufferfish sting and private poison in the open prefix") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        PausedPlayers h(version);
        SpawnFish fish{};
        fish.species = FishSpecies::pufferfish;
        fish.position = {.5, 0., 2.5};
        fish.no_ai = fish.no_gravity = true;
        fish.puff = 2;
        h.tick({fish});
        h.pause();
        h.queue.admit(PlayerMove{player, {.5, 0., 1.25}, 0, 0, true}).value();
        const auto batch = h.requests();
        const auto receipt = h.engine->apply_command_prefix(batch);
        require(receipt.frozen_players.at(player).avatar->living.health == 17 &&
                std::ranges::count(receipt.events, TraceKind::pufferfish_sting, &TraceRecord::kind) == 1 &&
                std::ranges::count(receipt.events, TraceKind::pufferfish_poison, &TraceRecord::kind) == 1,
                "the movement and player tick share the frozen prefix");
        h.sessions.commit_prefix(batch, receipt);
        h.publish();
        const auto warning = h.wire.game_event(9, 0);
        const auto effect = h.wire.update_mob_effect(h.number(), 18, 0, 120, 14);
        auto types = h.feedback();
        types.push_back(protocol::open_packet(warning)->id);
        const auto frames = h.selected(types);
        const auto observer = h.selected(h.peer, h.offset, types);
        require(std::ranges::count(frames, warning) == 1 && std::ranges::count(frames, effect) == 1 &&
                std::ranges::find(frames, warning) < std::ranges::find(frames, effect) &&
                std::ranges::count(frames, h.wire.set_health(17, 20, 5)) == 1,
                "one sting updates health and warns before applying poison");
        require(observer.size() == 1 && protocol::open_packet(observer.front())->id == h.packet("damage_event"),
                "only the wound is public");
        h.publish();
        require(h.selected(types).empty() && h.selected(h.peer, h.offset, types).empty(), "the closed tick is quiet");
        h.resume();
        require(h.selected(types).empty() && h.selected(h.peer, h.offset, types).empty(),
                "neither the command nor its receipt is replayed on thaw");
    }
}

} // namespace
} // namespace circuit::test::avatar
