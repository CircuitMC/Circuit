// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_predicate.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/jukebox.hpp>
#include <circuit/server/components.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {
constexpr BlockPos deck{0, 0, 2};
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

std::shared_ptr<server::ServerData> music_data(const char* version) {
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return {};
    return std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
}

CIRCUIT_TEST("registered jukebox holders preserve tooltip bytes and use the active release order") {
    for (auto version : versions) {
        const auto data = music_data(version);
        if (!data) continue;
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto ctx = server::component_context(bundle, data->registries);
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const auto& codec = *protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto& song = data->game->jukebox_song;
        const bool old = bundle.protocol == 769;
        const auto item = [&](std::string_view text) {
            const auto parsed = server::item_argument(text, tables, codec, ctx);
            require(parsed && parsed->consumed == text.size(), text);
            return parsed->stack;
        };
        require(song && song(item("music_disc_11")) == GameData::JukeboxSong{0, 1420, 11}, "album 11");
        require(song(item("music_disc_otherside")).value().index == (old ? 11 : 12), "dynamic song id");
        require(!song(item("music_disc_11[!jukebox_playable]")), "an explicit removal disables use");
        const auto stack = item(old ? R"(stone[jukebox_playable={song:"minecraft:cat",show_in_tooltip:0b}])"
                                    : R"(stone[jukebox_playable="minecraft:cat"])");
        const auto& part = stack.components.added().front();
        const auto type = codec.type_id("jukebox_playable").value();
        auto raw = protocol::Writer{}.boolean(true).varint(5).take();
        if (old) raw.push_back(std::byte{});
        require(type == (old ? 52 : 55) && part.type == type && std::ranges::equal(part.value, raw) &&
                song(stack) == song(item("music_disc_cat")), "same song on a different item");
        const auto saved = codec.to_save(type, part.value, ctx);
        require(saved && codec.from_save(type, *saved, ctx).value() == raw, "holder save form");
        const auto accepts = [&](std::string_view text) {
            std::size_t used{};
            const auto test = server::parse_item_filter(text, tables, &ctx, used);
            require(test && test->filter && used == text.size(), text);
            return test->filter->accept(item("music_disc_cat"), {});
        };
        require(accepts("*[jukebox_playable]") &&
                !accepts(old ? R"(music_disc_cat[jukebox_playable={song:"minecraft:cat"}])"
                             : R"(music_disc_cat[jukebox_playable="minecraft:cat"])"),
                "the prototype and an explicit holder differ");
    }
}

struct Deck : Host {
    net::ConnId bob;
    std::size_t read_bob{};
    int sequence{};
    Deck(const char* version, const std::shared_ptr<server::ServerData>& data)
        : Host(version, portal_rules, nullptr, 0, false, data, false, 2, false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        bob = peer->id();
        network.admit({peer, {protocol::Uuid{8, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(bob, play("accept_teleportation").varint(1).take());
        tick();
        const auto type = registry::find_block(bundle.schema.content_release, "jukebox").value();
        tick({place(deck, BlockState::registered(registry::block(type).default_state)),
              SetPlayerSlot{player, hotbar_first, {items::music_disc_11, 1}}});
        tick();
        selected({});
        selected(bob, read_bob, {});
    }
    void click() {
        input(play("use_item_on").varint(0).position({deck.x, deck.y, deck.z}).varint(1)
              .f32(.5f).f32(1.f).f32(.5f).boolean(false).boolean(false).varint(++sequence).take());
    }
    void expect(int cue, bool note) {
        std::vector<Bytes> replies;
        if (cue) replies.push_back(wire.level_event(cue, {deck.x, deck.y, deck.z}, 0));
        if (note) {
            const auto events = of_kind(engine->events(), TraceKind::jukebox_note);
            require(events.size() == 1 && events[0].a < 4, "one note color");
            replies.push_back(wire.particles(server::Wire::Particle::note, {.5, double(1.2f), 2.5},
                                {float(events.front().a) / 24.f, 0, 0}, 1.f, 0));
        }
        const std::vector ids{packet("level_event"), packet("level_particles")};
        require(selected(ids) == replies && selected(bob, read_bob, ids) == replies, "actor and witness hear the same playback");
    }
};

CIRCUIT_TEST("jukebox playback starts before its first note and stops without an extra note on ejection") {
    for (auto version : versions) {
        const auto data = music_data(version);
        if (!data) continue;
        Deck h(version, data);
        h.click();
        h.tick();
        h.expect(1010, true);
        h.click();
        h.tick();
        h.expect(1011, false);
    }
}

CIRCUIT_TEST("frozen jukebox publishes a single eject, validates its birth and does not replay on thaw") {
    for (auto version : versions) {
        const auto data = music_data(version);
        if (!data) continue;
        Deck h(version, data);
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        for (const int cue : {1010, 1011}) {
            const auto state = h.engine->dump();
            auto closed = engine_under_test()(h.bundle, 7, options, &state);
            h.click();
            h.sessions.process(h.network, h.out, *closed);
            const auto commands = h.queue.drain();
            require(commands.size() == 1 && contracts::get<PlayerUse>(commands.front().body).jukebox_only, "one restricted intent");
            const auto receipt = h.engine->apply_command_prefix(commands);
            auto bad = receipt;
            if (cue == 1011) bad.block_use_drops.clear();
            else for (auto& e : bad.events) if (e.kind == TraceKind::jukebox_playback) e.c = 1;
            bool refused = false;
            try { h.sessions.commit_prefix(commands, bad); }
            catch (const std::logic_error&) { refused = true; }
            require(refused, "no partial acceptance of a malformed root");
            h.sessions.commit_prefix(commands, receipt);
            for (int pass : {0, 1}) {
                h.sessions.publish(*closed, h.out);
                h.out.flush();
                h.expect(pass ? 0 : cue, false);
            }
            h.engine->advance({});
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            h.expect(0, cue == 1010);
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
