// SPDX-License-Identifier: AGPL-3.0-only
#include "serve.hpp"
#include "console.hpp"
#include "tick_clock.hpp"
#include "world.hpp"
#include "../src/net/server.hpp"
#include "../src/view/sessions.hpp"
#include <atomic>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace circuit::app {

void serve(const Config& config, std::shared_ptr<const server::ServerData> data, bool read_console) {
    using namespace std::chrono;
    using view::Sessions;
    if (!config.offline) throw std::invalid_argument("offline login requires --offline or online-mode=false");
    const auto& bundle = config.bundle();
    net::ListenerConfig listener;
    listener.version = config.version;
    listener.motd = config.motd;
    listener.max_players = static_cast<std::uint32_t>(config.players);
    listener.max_connections = config.connections;
    listener.timeout = seconds(config.login_timeout);
    listener.offline_login = true;
    listener.compression_threshold = config.compression;
    listener.play_input = true;
    listener.max_queued_bytes = config.queued_bytes;
    listener.data = data;
    const auto online = std::make_shared<std::atomic_uint32_t>(0);
    listener.online_players = online;
    const auto listing = std::make_shared<net::PlayerListingSource>();
    listener.player_listing = listing;
    std::mt19937 listing_random(std::random_device{}());
    net::BoundedInbox inbox({.sessions = config.connections});
    net::Server server({{config.address, config.port}}, inbox, listener, true);
    auto out = server.outbox();
    World world(config, *data, World::Open::play);
    auto& engine = world.engine();
    Sessions sessions(bundle, {config.players, config.view, config.simulation, 128, world.next_ticket(),
                               [&](const auto&) { return world.spawn(); }, config.game_mode,
                               config.queued_bytes / 2, 10s, seconds(config.keep_alive_timeout), data,
                               [&](protocol::Uuid uuid) { return world.entity_occupied(uuid); }, config.allow_local_commands,
                               config.player_rules,
                               config.allow_local_commands ? out->share(view::local_command_tree(bundle, config.difficulty))
                                                           : net::Frame{},
                               config.difficulty, config.hide_online_players},
                      world.commands());
    sessions.restore(world.session_state());
    const auto publish_listing = [&] {
        if (auto snapshot = sessions.refresh_listing(listing_random)) {
            online->store(snapshot->online, std::memory_order_relaxed);
            listing->store(std::move(snapshot), std::memory_order_release);
        }
    };
    const auto take = [&] {
        sessions.process(inbox, *out, engine, [&](auto, const Sessions::Player& p, const server::Intent& intent) {
            const auto* move = std::get_if<server::intent::Move>(&intent);
            if (!move || !move->position) return;
            // Basic displacement and world bounds only. Collision and
            // survival movement validation belong to the player rules.
            const auto pos = *move->position;
            if (std::hypot(pos.x - p.position.x, pos.y - p.position.y, pos.z - p.position.z) <= 10)
                sessions.position(p.id, pos);
        });
    };
    const auto advance = [&] {
        sessions.prepare_tick(engine);
        world.advance();
    };

    std::cerr << "Offline mode accepts unverified player identities.\n";
    if (config.allow_local_commands) std::cerr << "Local commands are enabled for every connected player.\n";
    if (config.world.empty()) std::cerr << "No world directory configured. This world will not be saved.\n";
    publish_listing();
    server.start();
    const auto& bound = server.endpoints().front();
    std::cout << "Serving " << bundle.id << " strict offline at " << bound.address << ":" << bound.port
              << " tick " << engine.time() << std::endl;
    const auto checkpoint = [&] {
        world.save(sessions.next_ticket(), World::SavePoint::checkpoint, sessions.save_forced_chunks());
    };
    Console console(read_console ? STDIN_FILENO : -1);
    const auto poll_console = [&] {
        const auto command = console.next();
        if (!command) return true;
        switch (*command) {
        case ConsoleCommand::stop: return false;
        case ConsoleCommand::query:
            std::cout << "Tick " << engine.time() << ", players " << sessions.size() << std::endl;
            break;
        case ConsoleCommand::save:
            if (config.world.empty()) {
                std::cout << "No world directory configured" << std::endl;
            } else {
                checkpoint();
                std::cout << "Saved at tick " << engine.time() << std::endl;
            }
            break;
        case ConsoleCommand::invalid: std::cout << "Unknown console command" << std::endl; break;
        case ConsoleCommand::too_long: std::cout << "Console line too long" << std::endl; break;
        case ConsoleCommand::input_error: std::cerr << "Console input unavailable\n"; break;
        }
        return true;
    };

    auto next = Sessions::Clock::now();
    auto active = next;
    while (!server.stop_requested()) {
        next = next_tick(next, Sessions::Clock::now());
        // Inspect the previous tick before admitting new player input.
        if (read_console && !poll_console()) break;
        take();
        const auto now = Sessions::Clock::now();
        if (sessions.size()) active = now;
        if (world.commands().size() || config.pause_seconds <= 0 || now - active < seconds(config.pause_seconds)) {
            advance();
            world.save_if_due(sessions.next_ticket(), sessions.save_forced_chunks());
        }
        sessions.publish(engine, *out);
        // Publishing can retire a player. Sample after both phases, even while paused.
        publish_listing();
        out->flush();
        std::this_thread::sleep_until(next);
    }
    // stop() joins every producer. Only then does one last prefix contain
    // every outstanding disconnect, including those of a paused world.
    server.stop();
    take();
    if (sessions.size() || inbox.pending()) throw std::logic_error("undrained play sessions after shutdown");
    publish_listing();
    if (world.commands().size()) advance();
    world.save(sessions.next_ticket(), World::SavePoint::shutdown, sessions.save_forced_chunks());
    std::cout << "Stopped at tick " << engine.time() << std::endl;
}

} // namespace circuit::app
