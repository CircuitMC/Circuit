// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../../src/view/sessions.hpp"
#include "../../src/server/entity_data.hpp"
#include "../../src/server/server_data.hpp"
#include "../support/check.hpp"
#include "../support/net_fakes.hpp"
#include "../support/scenario.hpp"
#include <circuit/entity/identity.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/runtime/strict.hpp>
#include <chrono>
#include <limits>
#include <optional>

namespace circuit::test::avatar {
using net::Bytes;
inline constexpr auto level = DimensionId::overworld;
inline constexpr entity::Uuid ns{89, 17};
inline constexpr PlayerKey player{1, 5};
inline constexpr Vec3 spawn{0.5, 0., 0.5};
inline constexpr auto start = [](const auto&) { return spawn; };

// A reference light update can take longer than a keepalive timeout on
// instrumented builds. Drive the synthetic client from the world clock,
// including the tests that split process() and publish() across a prefix.
struct TickSessions : view::Sessions {
    using Sessions::Sessions;

    std::uint64_t process(net::Inbox& inbox, net::Outbox& out, const runtime::Engine& world,
                          const Dispatch& fallback = {}, std::optional<Clock::time_point> now = {}) {
        const auto tick = Clock::time_point{} + std::chrono::milliseconds(50 * world.time());
        return Sessions::process(inbox, out, world, fallback, now.value_or(tick));
    }
};

// Official servers end the connection of a client that hits one of these
// (join/inputs, "attack item").
inline bool a_target(const VersionBundle& bundle, std::int32_t type) {
    const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
    for (auto kind : {"minecraft:item", "minecraft:experience_orb", "minecraft:arrow", "minecraft:spectral_arrow", "minecraft:trident"})
        if (tables.entity_type(kind) == type) return false;
    return true;
}

struct Host {
    const VersionBundle& bundle;
    CommandQueue queue;
    std::unique_ptr<runtime::Engine> engine;
    TickSessions sessions;
    server::Wire wire;
    MemoryNetwork network;
    MemoryOutbox out{network};
    net::ConnId id{};
    std::size_t read{};

    Host(const char* version, std::string_view rules, const WorldDump* state = nullptr, std::uint8_t mode = 0,
         bool commands = false, std::shared_ptr<const server::ServerData> data = {}, bool spread = false,
         std::int32_t max_players = 2, bool allow_flight = false,
         runtime::EngineFactory factory = runtime::server_engine_factory(),
         std::size_t soft_limit = std::numeric_limits<std::size_t>::max(),
         view::ChunkProjection camera = view::ChunkProjection::current,
         std::shared_ptr<const view::CommandHelp> help = {},
         std::shared_ptr<const auth::ChatTrust> trust = {},
         std::shared_ptr<server::access::Book> access = {}, std::function<void(std::string_view)> fault = {},
         const std::function<void(view::Sessions::Config&)>& adjust = {})
        : bundle(**BundleRegistry::select_for_replay(version, rules)),
          sessions(bundle, [&] {
              view::Sessions::Config config{max_players, 2, 1, 64, 1000, start, mode};
              config.soft_limit = soft_limit;
              config.chunk_projection = camera;
              config.allow_local_commands = commands;
              config.allow_flight = allow_flight;
              config.use_spawn_radius = spread;
              config.data = data;
              config.command_help = std::move(help);
              config.verified_only = bool(trust);
              config.secure_chat = bool(trust);
              config.chat_trust = std::move(trust);
              config.presentation_fault = std::move(fault);
              if (access) {
                  config.access = std::move(access);
                  config.local_operators = true;
                  config.enforce_whitelist = true;
                  config.console_reply = [](std::string_view) {};
              }
              if (adjust) adjust(config);
              return config;
          }(), queue), wire(bundle.protocol) {
        WorldDump initial{};
        initial.next_entity_id = 1;
        initial.entity_namespace = ns;
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        if (data) {
            options.data = data->game;
            // The loader keeps a reference to the data.
            const auto load = server::entity_loader(*data);
            options.load_entity.summon = [data, f = load.summon](const auto&... with) { return f(with...); };
            options.load_entity.edit = [data, f = load.edit](const auto&... with) { return f(with...); };
        }
        engine = factory(bundle, 7, options, state ? state : &initial);
        sessions.restore(engine->dump());
    }

    protocol::Writer play(std::string_view name) const {
        protocol::Writer writer;
        writer.varint(wire.serverbound(protocol::State::play, name));
        return writer;
    }
    void input(Bytes packet) { network.receive(id, std::move(packet)); }
    void command(std::string_view text) { input(play("chat_command").string(text, 32767).take()); }
    int item(std::uint16_t kind) const {
        return protocol::ContentTables::for_protocol(bundle.protocol)->item_id(items::info(kind)->name).value();
    }
    void give(int slot, std::uint16_t kind, int count = 1) {
        input(play("set_creative_mode_slot").i16(slot).varint(count).varint(item(kind)).varint(0).varint(0).take());
    }
    void confirm(int number) { input(play("accept_teleportation").varint(number).take()); }
    void join() {
        auto peer = network.connect(bundle.protocol);
        id = peer->id();
        network.admit({peer, {protocol::Uuid{player.hi, player.lo}.text(), "Alice", false, {}}, "en_us", 2, 127, 1});
        confirm(1);
    }
    void move(double x) {
        input(play("move_player_pos_rot").f64(x).f64(0).f64(0.5).f32(90).f32(0).u8(1).take());
    }
    void tick(std::vector<CommandBody> extra = {}) {
        sessions.process(network, out, *engine);
        for (auto& body : extra) queue.admit(std::move(body)).value();
        sessions.prepare_tick(*engine);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
    }
    int packet(std::string_view name) const {
        return wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name);
    }
    std::vector<Bytes> selected(std::vector<int> types) { return selected(id, read, types); }
    std::vector<Bytes> selected(net::ConnId recipient, std::size_t& offset, const std::vector<int>& types) {
        std::vector<Bytes> result;
        const auto& frames = network.delivered(recipient).frames;
        while (offset < frames.size()) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(network.threshold());
            decoder.feed(frames.at(offset++)).value();
            auto body = decoder.next().value().value();
            if (std::ranges::find(types, protocol::open_packet(body)->id) != types.end()) result.push_back(std::move(body));
        }
        return result;
    }
    // Waits until the server has forgotten as many chat lines or commands of
    // a player without permissions, who would else be sent away for spam.
    void calm(int lines = 1) {
        for (int i = 0; i < 20 * lines; ++i) tick();
        answer();
    }
    // Answers the questions of the server whether the client is still there.
    void answer() {
        for (const auto& ping : selected(id, pings, {packet("keep_alive")})) {
            protocol::Reader in(ping);
            (void)in.varint();
            input(play("keep_alive").i64(in.i64().value()).take());
        }
    }
    std::size_t pings{};
};

} // namespace circuit::test::avatar
