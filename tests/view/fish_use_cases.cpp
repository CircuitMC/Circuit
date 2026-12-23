// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/item_argument.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr BlockPos basin{0, 1, 2};
constexpr PlayerKey bob{4, 7};

std::shared_ptr<server::ServerData> fish_data(const char* version) {
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return {};
    return std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
}

struct School : Host {
    net::ConnId peer;
    std::size_t offset{};
    int sequence{};
    explicit School(const char* version, const std::shared_ptr<server::ServerData>& data, bool creative = false)
        : Host(version, portal_rules, nullptr, creative, false, data, false, 2, false, engine_under_test()) {
        join();
        const auto other = network.connect(bundle.protocol);
        peer = other->id();
        network.admit({other, {protocol::Uuid{bob.hi, bob.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(peer, play("accept_teleportation").varint(1).take());
        tick();
        drain();
    }
    void drain() {
        selected({});
        selected(peer, offset, {});
    }
    void equip() {
        tick({place({0, 0, 2}, blocks::stone()),
              SetPlayerSlot{player, hotbar_first, {items::cod_bucket, 1}},
              SetPlayerSlot{player, offhand_slot, {items::water_bucket, 1}},
              SetPlayerSlot{bob, hotbar_first, {items::water_bucket, 1}}});
        drain();
    }
    void pour(int hand = 0) {
        input(play("use_item").varint(hand).varint(++sequence).f32(0).f32(21).take());
    }
    void catch_fish(int number, bool other = false) {
        network.receive(other ? peer : id, play("interact").varint(number).varint(0)
                            .varint(other ? 0 : 1).boolean(false).take());
    }
    std::vector<Bytes> seen(bool other, const std::vector<int>& kinds) {
        return selected(other ? peer : id, other ? offset : read, kinds);
    }
    void quiet() {
        for (bool other : {false, true})
            require(seen(other, {packet("add_entity"), packet("remove_entities"), packet("sound"),
                                 packet("container_set_slot"), packet("container_set_content"),
                                 packet("block_update")}).empty(), "a frozen publication never repeats a fish bucket outcome");
    }
    int release(bool other, bool survival = true, bool placed = true) {
        const auto add = packet("add_entity"), sound = packet("sound"), meta = packet("set_entity_data");
        const auto menu = packet("container_set_content"), water = packet("block_update");
        const auto frames = seen(other, {add, sound, meta, menu, water});
        int number{}, born{}, voice{}, debit{}, fluid{}, empty{};
        std::vector<std::size_t> copies;
        for (std::size_t i = 0; i < frames.size(); ++i) {
            const auto& frame = frames[i];
            auto opened = protocol::open_packet(frame).value();
            const auto order = static_cast<int>(i + 1);
            if (opened.id == add) {
                require(!born, "exactly one release per subscriber");
                born = order;
                number = opened.fields.varint().value();
                (void)opened.fields.uuid().value();
                require(opened.fields.varint().value() == 26, "cod spawn type");
            } else if (opened.id == sound) {
                const int holder = opened.fields.varint().value();
                require(opened.fields.varint().value() == 6, "neutral category for both cues");
                if (holder == 214) {
                    require(!empty, "one bucket cue");
                    empty = order;
                } else {
                    require(!voice && holder == (bundle.protocol == 769 ? 328 : 330), "a single cod call");
                    voice = order;
                }
            } else if (opened.id == meta && number && opened.fields.varint().value() == number) {
                const auto expected = protocol::Writer{}.varint(meta).varint(number).u8(9).varint(3).f32(3)
                    .u8(16).varint(8).boolean(true).u8(255).take();
                require(frame == expected, "current health and FromBucket on both metadata packets");
                copies.push_back(i + 1);
            } else if (opened.id == menu) {
                require(!debit, "one changed hand");
                debit = order;
            } else if (opened.id == water && frame == wire.block_update({0, 1, 2}, 86)) {
                require(!fluid, "one water update");
                fluid = order;
            }
        }
        require(number && (empty != 0) == other && empty < born &&
                copies.size() == 2 && born < static_cast<int>(copies[0]) &&
                static_cast<int>(copies[0]) < voice && voice < static_cast<int>(copies[1]),
                "observer-only pour, cod bundle, ambient cue and repeated metadata");
        require((debit != 0) == (!other && survival) && (!debit || debit > voice), "owner hand follows the fish");
        require((fluid != 0) == placed && (!fluid || (fluid > std::max(debit, voice) &&
                fluid < static_cast<int>(copies[1]))), "water follows the hand and precedes the second metadata");
        return number;
    }
    void caught(int number, bool other, bool beneficiary) {
        const auto sound = packet("sound"), gone = packet("remove_entities"), slot = packet("container_set_slot");
        const auto frames = seen(other, {sound, gone, slot});
        require(frames.size() == (beneficiary ? 3u : 2u), "fish capture has one beneficiary");
        auto cue = protocol::open_packet(frames.at(0)).value();
        require(cue.id == sound && cue.fields.varint().value() == 220 && cue.fields.varint().value() == 6 &&
                frames.at(1) == wire.remove_entities({number}), "fill cue precedes retirement on both clients");
        if (beneficiary) require(protocol::open_packet(frames.back())->id == slot, "capture sends only the changed slot");
    }
};

CIRCUIT_TEST("a frozen fish capture clears the UUID score once for each viewer") {
    using M = ScoreMutation;
    for (auto version : versions) {
        const auto data = fish_data(version);
        if (!data) continue;
        School h(version, data);
        h.equip();
        h.pour();
        h.tick();
        const auto self = h.release(false);
        h.release(true);
        const auto id = h.engine->appearance(level, {1})->uuid;
        h.tick({M{M::Create{"S", ""}}, M{M::Set{{id.text(), "S"}, 8}}});
        h.drain();
        const auto baseline = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        auto closed = engine_under_test()(h.bundle, 7, options, &baseline);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto publish = [&](const auto& engine, bool expect) {
            h.sessions.publish(engine, h.out);
            h.out.flush();
            std::vector<Bytes> expected;
            if (expect) expected.push_back(server::ScoreWire(h.bundle.protocol).reset(id.text(), {}));
            for (bool other : {false, true})
                require(h.seen(other, {h.packet("reset_score")}) == expected, "one reset even for a hidden objective");
        };
        h.catch_fish(self);
        h.sessions.process(h.network, h.out, *closed);
        const auto commands = h.queue.drain();
        require(commands.size() == 1, "only a capture command");
        const auto receipt = h.engine->apply_command_prefix(commands);
        require(receipt.score_releases == std::vector<runtime::ScoreRelease>{{0, id}}, "no synthetic admission");
        for (bool foreign : {false, true}) {
            auto bad = receipt;
            if (foreign) bad.score_releases[0].holder = {};
            else ++bad.score_releases[0].preceding;
            bool refused{};
            try { h.sessions.commit_prefix(commands, bad); }
            catch (const std::logic_error&) { refused = true; }
            require(refused, "reject a malformed cleanup before committing the capture");
        }
        h.sessions.commit_prefix(commands, receipt);
        publish(*closed, true);
        publish(*closed, false);
        h.engine->advance({});
        publish(*h.engine, false);
        require(h.engine->score_snapshot().image().holders.empty(), "the completed board matches both viewers");
    }
}

CIRCUIT_TEST("fish bucket release reaches both subscribers before water and only the actor pays") {
    for (auto version : versions) {
        const auto data = fish_data(version);
        if (!data) continue;
        for (bool creative : {false, true}) {
            School h(version, data, creative);
            h.equip();
            h.pour();
            h.tick();
            const auto self = h.release(false, !creative);
            const auto peer = h.release(true, !creative);
            require(h.engine->block(level, basin) == blocks::water_source() &&
                    h.engine->player(player)->slots[hotbar_first].item == (creative ? items::cod_bucket : items::bucket),
                    "survival receives an empty bucket, creative keeps the original");
            const auto fish = h.engine->appearance(level, {1});
            require(fish && fish->kind == EntityKind::cod && fish->fish().from_bucket &&
                    fish->position == Vec3{.5, 1., 2.5}, "feet at the bottom of the water cell");
            if (creative) continue;
            h.catch_fish(self);
            h.catch_fish(peer, true);
            h.tick();
            const auto winner = h.engine->player(player)->slots[offhand_slot].item == items::cod_bucket;
            require(winner != (h.engine->player(bob)->slots[hotbar_first].item == items::cod_bucket) &&
                    !h.engine->entity(level, {1}), "two competing interactions cannot duplicate the same fish");
            h.caught(self, false, winner);
            h.caught(peer, true, !winner);
        }
    }
}

CIRCUIT_TEST("fish bucket pours before equipment and starts its cooldown after the neutral call") {
    for (auto version : versions) {
        const auto data = fish_data(version);
        if (!data) continue;
        for (bool frozen : {false, true}) {
            School h(version, data);
            const auto context = server::component_context(h.bundle, data->registries);
            const auto arg = server::item_argument("cod_bucket[equippable={slot:head},use_cooldown={seconds:1f}]",
                *protocol::ContentTables::for_protocol(h.bundle.protocol), h.wire.components(), context).value();
            h.tick({place({0, 0, 2}, blocks::stone()), SetPlayerSlot{player, hotbar_first, arg.stack}});
            h.tick();
            h.drain();
            h.pour();
            if (!frozen) h.tick();
            else {
                auto state = h.engine->dump();
                runtime::EngineOptions options;
                options.overworld_floor_y = -1;
                options.data = data->game;
                auto closed = engine_under_test()(h.bundle, 7, options, &state);
                h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
                h.sessions.process(h.network, h.out, *closed);
                const auto commands = h.queue.drain();
                require(commands.size() == 1 && contracts::get<PlayerUseItem>(commands.front().body).fish_bucket,
                        "the equip component does not turn the pour into an ordinary use");
                h.sessions.commit_prefix(commands, h.engine->apply_command_prefix(commands));
                h.sessions.publish(*closed, h.out);
                h.out.flush();
            }
            const auto add = h.packet("add_entity"), sound = h.packet("sound"), menu = h.packet("container_set_content");
            const auto frames = h.selected({add, sound, menu, h.packet("cooldown")});
            require(frames.size() == 4 && protocol::open_packet(frames[0])->id == add &&
                    protocol::open_packet(frames[1])->id == sound && frames[2] == h.wire.cooldown("minecraft:cod_bucket", 20) &&
                    protocol::open_packet(frames[3])->id == menu, "birth, voice, cooldown and inventory");
            require(h.seen(true, {h.packet("cooldown"), menu}).empty(), "cooldown and hand belong to the player");
        }
    }
}

CIRCUIT_TEST("fish bucket frozen release, recapture, second release and reconnect keep one visible body") {
    for (auto version : versions) {
        const auto data = fish_data(version);
        if (!data) continue;
        School h(version, data);
        h.equip();
        h.tick(); // Apply both players' recipe unlocks before closing the world.
        h.drain();
        const auto initial = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        auto closed = engine_under_test()(h.bundle, 7, options, &initial);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto publish = [&] {
            h.sessions.publish(*closed, h.out);
            h.out.flush();
        };
        const auto commit = [&](bool take) {
            h.sessions.process(h.network, h.out, *closed);
            const auto commands = h.queue.drain();
            require(commands.size() == 1, "one command per frozen use");
            const auto& action = commands.front().body;
            require(take ? contracts::get<PlayerUseAnimal>(action).inspect_hand :
                           contracts::get<PlayerUseItem>(action).fish_bucket, "record the requested interaction");
            auto result = h.engine->apply_command_prefix(commands);
            require(result.slots.size() == 1 && result.slots.front().value.item == (take ? items::cod_bucket : items::bucket),
                    "one successful hand exchange");
            const auto reject = [&](auto change) {
                auto invalid = result;
                change(invalid);
                bool refused{};
                try { h.sessions.commit_prefix(commands, invalid); }
                catch (const std::logic_error&) { refused = true; }
                require(refused, "reject inconsistent fish facts before altering the frozen view");
            };
            reject([](auto& receipt) { receipt.slots.clear(); });
            if (take) {
                require(result.fish_bucket_spawns.empty(), "collect an existing fish");
                reject([](auto& receipt) { ++receipt.events.back().a; });
                reject([](auto& receipt) { ++receipt.events.at(1).c; });
                reject([](auto& receipt) { receipt.events.pop_back(); });
            } else {
                require(result.fish_bucket_spawns.size() == 1, "the receipt includes the reserved fish");
                reject([](auto& receipt) { receipt.fish_bucket_spawns.clear(); });
                reject([](auto& receipt) { receipt.fish_bucket_spawns.front().fish().from_bucket = false; });
                reject([](auto& receipt) {
                    for (auto& e : receipt.events) if (e.kind == TraceKind::fish_released) ++e.c;
                });
                reject([](auto& receipt) {
                    for (auto& e : receipt.events) if (e.kind == TraceKind::entity_spawn_velocity) ++e.b;
                });
                reject([](auto& receipt) {
                    // Preserve the total order but violate the atomic birth group.
                    bool gap = false;
                    for (auto& e : receipt.events) {
                        if (e.kind == TraceKind::entity_spawn_position) gap = true;
                        if (gap) ++e.key.seq;
                    }
                });
                auto stale = commands;
                contracts::get<PlayerUseItem>(stale.front().body).fish_bucket = false;
                bool refused = false;
                try { h.sessions.commit_prefix(stale, result); }
                catch (const std::logic_error&) { refused = true; }
                require(refused, "ordinary item uses cannot impersonate a frozen fish release");
            }
            h.sessions.commit_prefix(commands, result);
            publish();
            return result;
        };
        h.pour();
        const auto first = commit(false);
        const auto self = h.release(false);
        const auto peer = h.release(true);
        publish();
        h.quiet();
        h.catch_fish(self);
        commit(true);
        h.caught(self, false, true);
        h.caught(peer, true, false);
        publish();
        h.quiet();
        h.pour(1);
        const auto second = commit(false);
        h.release(false, true, false);
        h.release(true, true, false);
        const auto& original = first.fish_bucket_spawns.front();
        const auto& living = second.fish_bucket_spawns.front();
        require(original.id != living.id && original.uuid != living.uuid, "a second release gets a fresh identity");
        h.network.leave(h.id);
        h.join();
        h.read = 0;
        h.sessions.process(h.network, h.out, *closed);
        publish();
        int appearances{}, water{};
        const auto sound = h.packet("sound"), add = h.packet("add_entity"), update = h.packet("block_update");
        for (const auto& bytes : h.selected({sound, add, update})) {
            auto frame = protocol::open_packet(bytes).value();
            require(frame.id != sound, "reconnect does not repeat bucket sounds");
            if (frame.id == update && bytes == h.wire.block_update({0, 1, 2}, 86)) ++water;
            if (frame.id != add) continue;
            (void)frame.fields.varint().value();
            const auto uuid = frame.fields.uuid().value();
            if (frame.fields.varint().value() == 26) {
                require(uuid == protocol::Uuid{living.uuid.high, living.uuid.low}, "captured fish stays retired");
                ++appearances;
            }
        }
        require(appearances == 1 && water == 1, "late subscriber receives the current fish and poured water");
        h.drain();
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        h.sessions.prepare_tick(*closed);
        h.engine->advance(h.queue.drain());
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(!h.engine->entity(level, original.id) && h.engine->entity(level, living.id) &&
                h.engine->block(level, basin) == blocks::water_source(), "the committed turn agrees with the frozen image");
        for (const auto& bytes : h.seen(true, {sound, add, update, h.packet("remove_entities")})) {
            auto frame = protocol::open_packet(bytes).value();
            require(frame.id != sound && bytes != h.wire.block_update({0, 1, 2}, 86), "thaw does not pour again");
            if (frame.id == add) {
                (void)frame.fields.varint().value();
                (void)frame.fields.uuid().value();
                require(frame.fields.varint().value() != 26, "thaw does not introduce the same cod twice");
            }
        }
    }
}

CIRCUIT_TEST("frozen recipe grants can precede a fish release and independent player turns without another unlock") {
    for (auto version : versions) {
        const auto data = fish_data(version);
        if (!data) continue;
        School h(version, data);
        h.equip();
        // The inventory change admitted the two crafting grants on publication.
        // Freeze at this exact boundary, without advancing the rule engine.
        const auto initial = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        auto closed = engine_under_test()(h.bundle, 7, options, &initial);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.pour();
        h.sessions.process(h.network, h.out, *closed);
        h.sessions.prepare_frozen();
        h.sessions.prepare_frozen_players(*closed);
        const auto batch = h.queue.drain();
        const auto grants = std::ranges::count_if(batch, [](const Command& input) {
            return contracts::holds_alternative<KnowRecipes>(input.body);
        });
        require(grants >= 2 && contracts::holds_alternative<KnowRecipes>(batch.front().body),
                "both players have inventory unlocks ahead of the hand use");
        auto receipt = h.engine->apply_command_prefix(batch);
        require(receipt.recipe_grants.size() == 2 && receipt.frozen_players.size() == 2 &&
                receipt.fish_bucket_spawns.size() == 1, "one prefix includes the awards, fish and players");
        for (auto who : {player, bob}) {
            const auto& indices = receipt.recipe_grants.at(who);
            require(!indices.empty() && std::ranges::includes(receipt.frozen_players.at(who).known_crafting, indices),
                    "the active book knows the granted recipes");
        }
        const auto reject = [&](auto change) {
            auto bad = receipt;
            change(bad);
            bool failed = false;
            try { h.sessions.commit_prefix(batch, bad); }
            catch (const std::logic_error&) { failed = true; }
            require(failed, "inconsistent awards are rejected before the prefix becomes visible");
        };
        reject([](auto& r) { r.recipe_grants.erase(bob); });
        reject([](auto& r) { ++r.recipe_grants.at(player).front(); });
        reject([](auto& r) { r.recipe_grants[{71, 43}] = {0}; });
        reject([](auto& r) { r.frozen_players.at(player).known_crafting.clear(); });
        reject([](auto& r) { r.events.front().kind = TraceKind::command_rejected; });
        h.sessions.commit_prefix(batch, receipt);
        const auto publish = [&] {
            h.sessions.publish(*closed, h.out);
            h.out.flush();
        };
        publish();
        const auto award = h.packet("recipe_book_add");
        const auto packets = h.packet("add_entity");
        for (bool peer : {false, true}) {
            const auto frames = h.seen(peer, {packets, award});
            require(frames.size() == 1 && protocol::open_packet(frames.front())->id == packets,
                    "only the new fish needs announcing");
        }
        publish();
        for (bool peer : {false, true})
            require(h.seen(peer, {packets, award}).empty(), "the closed world cannot repeat an unlock or a release");
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        h.sessions.prepare_tick(*closed);
        h.engine->advance(h.queue.drain());
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        for (auto who : {player, bob})
            require(h.engine->player(who)->known_crafting == receipt.frozen_players.at(who).known_crafting,
                    "the world step persists the crafting knowledge without applying it twice");
    }
}
} // namespace
} // namespace circuit::test::avatar
