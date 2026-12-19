// SPDX-License-Identifier: AGPL-3.0-only
#include "serve.hpp"
#include "console.hpp"
#include "tick_clock.hpp"
#include "world.hpp"
#include "../src/net/server.hpp"
#include "../src/view/sessions.hpp"
#include "../src/view/command_help.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <thread>
#include <unistd.h>
#include <utility>

namespace circuit::app {

void serve(const Config& config, bool read_console) {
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
    listener.resource_pack = config.client_pack.resolve();
    listener.max_queued_bytes = config.queued_bytes;
    // Resolve any saved pack while holding the world lock. Bind before
    // publishing the startup checkpoint, including for a new world.
    World world(config, World::Open::prepare);
    listener.data = world.loaded_data();
    const auto online = std::make_shared<std::atomic_uint32_t>(0);
    listener.online_players = online;
    const auto listing = std::make_shared<net::PlayerListingSource>();
    listener.player_listing = listing;
    std::mt19937 listing_random(std::random_device{}());
    net::BoundedInbox inbox({.sessions = config.connections});
    net::Server server({{config.address, config.port}}, inbox, listener, true);
    auto out = server.outbox();
    world.start();
    auto& engine = world.engine();
    const auto menu = config.allow_local_commands
        ? view::operator_menu(bundle, config.difficulty, config.player_rules, true,
            {.effects = true, .spawnpoint = true,
             .recipes = listener.data && listener.data->game && listener.data->recipe_book, .spectate = true, .attributes = true, .items = true,
             .clear = true, .default_mode = true, .give = true, .block_source = true, .block_target = true, .data = true,
             .player_data = true, .storage = true})
        : view::OperatorMenu{};
    Sessions::Config options{
        .max_players = config.players,
        .view_distance = config.view,
        .simulation_distance = config.simulation,
        .tracking_distance = 128,
        .first_ticket = world.next_ticket(),
        .spawn = [&](const auto&) { return world.spawn(); },
        .initial_game_mode = config.game_mode,
        .soft_limit = config.queued_bytes / 2,
        .keep_alive_interval = 10s,
        .keep_alive_timeout = seconds(config.keep_alive_timeout),
        .data = listener.data,
        .entity_occupied = [&](protocol::Uuid uuid) { return world.entity_occupied(uuid); },
        .allow_local_commands = config.allow_local_commands,
        .use_spawn_radius = config.player_rules,
        .local_command_tree = config.allow_local_commands ? out->share(menu.packet) : net::Frame{},
        .difficulty = config.difficulty,
        .hide_online_players = config.hide_online_players,
        .flat_biome = world.flat_biome(),
        .void_preset = world.void_preset(),
        .biomes = world.biomes(),
        .stored_biomes = world.stored_biomes(),
        .hashed_seed = world.hashed_seed(),
        .allow_flight = config.allow_flight,
        .local_seed = config.allow_local_commands ? std::optional{world.seed()} : std::nullopt,
        .motd = config.motd,
        .spawn_angle = world.spawn_angle(),
        .command_help = menu.help,
        .force_game_mode = config.force_game_mode,
    };
    if (read_console) options.console_reply = [](std::string_view text) { std::cout << text << std::endl; };
    Sessions sessions(bundle, std::move(options), world.commands());
    sessions.restore(world.session_state());
    const auto publish_listing = [&] {
        if (auto snapshot = sessions.refresh_listing(listing_random)) {
            online->store(snapshot->online, std::memory_order_relaxed);
            listing->store(std::move(snapshot), std::memory_order_release);
        }
    };
    const auto take = [&] {
        sessions.process(inbox, *out, world.read_engine(), [&](auto, const Sessions::Player& p, const server::Intent& intent) {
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
        sessions.prepare_tick(world.read_engine());
        world.advance();
    };

    std::cerr << "Offline mode accepts unverified player identities.\n";
    if (config.allow_local_commands) std::cerr << "Local commands are enabled for every connected player.\n";
    if (!listener.data->experiment().empty())
        std::cerr << "Built-in pack " << listener.data->experiment() << " selected for data and client configuration. "
                  << "Experimental simulation is incomplete.\n";
    if (config.world.empty()) std::cerr << "No world directory configured. This world will not be saved.\n";
    publish_listing();
    server.start();
    const auto& bound = server.endpoints().front();
    std::cout << "Serving " << bundle.id << " strict offline at " << bound.address << ":" << bound.port
              << " tick " << engine.time() << std::endl;
    bool delayed_save = false;
    const auto checkpoint = [&] {
        world.save(sessions.next_ticket(), World::SavePoint::checkpoint, sessions.forced_chunk_saves());
    };
    Console console(read_console ? STDIN_FILENO : -1);
    TickControl control;
    using Notice = Sessions::TickNotice;
    const auto notify = [&](Notice notice) {
        const auto steps = control.sprinting() ? 0u : control.remaining();
        sessions.ticking({control.rate(), control.frozen(), steps}, notice, *out);
    };
    TickTimes times;
    bool report_clock = false;
    std::chrono::steady_clock::duration sprint_work{};
    std::uint32_t sprint_ticks{};
    const auto handle = [&](ConsoleCommand command) {
        if (command.clock() && command.kind != ConsoleCommand::query && command.kind != ConsoleCommand::game_time)
            report_clock = true;
        switch (command.kind) {
        case ConsoleCommand::stop: return false;
        case ConsoleCommand::query:
            std::cout << "Tick " << engine.time() << ", players " << sessions.size();
            if (report_clock) {
                const auto state = control.sprinting() ? "sprinting" : control.frozen() ? "frozen" : "running";
                const auto stats = times.report();
                std::cout << ", " << state << ", pending " << control.remaining() << ", target " << control.rate()
                          << ", samples " << stats.count << ", average ms " << stats.mean_ms
                          << ", p50 " << stats.p50_ms << ", p95 " << stats.p95_ms << ", p99 " << stats.p99_ms;
            }
            std::cout << std::endl;
            break;
        case ConsoleCommand::seed:
            std::cout << "Seed: [" << world.seed() << "]" << std::endl;
            break;
        case ConsoleCommand::game_time:
            std::cout << "The time is " << engine.time() % INT32_MAX << std::endl;
            break;
        case ConsoleCommand::freeze:
        case ConsoleCommand::unfreeze:
            control.freeze(command.kind == ConsoleCommand::freeze);
            notify(Notice::state);
            std::cout << (control.frozen() ? "Ticking frozen" : "Ticking resumed") << std::endl;
            break;
        case ConsoleCommand::step:
            if (control.step(command.ticks)) {
                notify(Notice::steps);
                std::cout << "Stepping " << command.ticks << " ticks" << std::endl;
            } else std::cout << "Freeze the world before stepping" << std::endl;
            break;
        case ConsoleCommand::cancel_step: {
            const bool stopped = control.cancel_step();
            if (stopped) notify(Notice::steps);
            std::cout << (stopped ? "Stepping stopped" : "No step in progress") << std::endl;
            break;
        }
        case ConsoleCommand::sprint:
            if (control.sprint(command.ticks)) {
                notify(Notice::state);
                sprint_work = {};
                sprint_ticks = 0;
                std::cout << "Sprinting from tick " << engine.time() << std::endl;
            } else {
                std::cout << "Invalid sprint duration" << std::endl;
            }
            break;
        case ConsoleCommand::cancel_sprint:
            if (control.cancel_sprint()) {
                notify(Notice::state);
                std::cout << "Sprint stopped at tick " << engine.time() << std::endl;
            } else std::cout << "No sprint in progress" << std::endl;
            break;
        case ConsoleCommand::rate:
            control.rate(command.target_rate);
            notify(Notice::state);
            std::cout << "Target tick rate " << control.rate() << std::endl;
            break;

        case ConsoleCommand::save:
            if (config.world.empty()) {
                std::cout << "No world directory configured" << std::endl;
            } else if (world.has_open_tick()) {
                delayed_save = true;
                std::cout << "Save deferred until the next completed tick" << std::endl;
            } else {
                checkpoint();
                std::cout << "Saved at tick " << engine.time() << std::endl;
            }
            break;
        case ConsoleCommand::scoreboard:
            sessions.console_score(command.text, *out);
            break;
        case ConsoleCommand::invalid: std::cout << "Unknown console command" << std::endl; break;
        case ConsoleCommand::too_long: std::cout << "Console line too long" << std::endl; break;
        case ConsoleCommand::input_error: std::cerr << "Console input unavailable\n"; break;
        }
        return true;
    };

    std::optional<ConsoleCommand> deferred;
    const auto poll_console = [&] {
        // A short batch of controls can replace or cancel a request before
        // the first step. Keep a single nonblocking read and cap work even
        // with a regular file as input. Save and stop retain their own turns.
        for (int i = 0; i < 16; ++i) {
            const auto command = deferred ? std::exchange(deferred, std::nullopt) : console.next(i == 0);
            if (!command) break;
            if (i && !command->clock()) {
                deferred = command;
                break;
            }
            if (!handle(*command)) return false;
            if (!command->clock()) break;
        }
        return true;
    };

    auto next = Sessions::Clock::now();
    auto active = next;
    bool backlogged = false;
    while (!server.stop_requested()) {
        using Clock = Sessions::Clock;
        // Wake the simulation owner, never a second game loop. An ordinary
        // sleep is enough when the clock or the pending batch rules out a
        // synchronous relocation.
        const auto available = [&] {
            return config.allow_local_commands && config.player_rules && sessions.size() &&
                   !backlogged && !world.pending_commands() && !control.frozen() &&
                   !control.sprinting() && control.rate() == 20;
        };
        if (Clock::now() < next) {
            if (available()) (void)inbox.wait_until(next);
            else std::this_thread::sleep_until(next);
        }
        if (server.stop_requested()) break;
        const auto prior_rate = control.rate();
        // Inspect the previous tick before admitting new player input.
        if (read_console && !poll_console()) break;
        if (prior_rate != control.rate()) next = Clock::now();
        const bool sprint = control.sprinting();
        Clock::duration early_work{};
        bool prepared = false;
        // Acknowledgements may arrive just ahead of a command. Bound the
        // number of inbox cuts and leave room for the regular tick. Give
        // concurrent arrivals one millisecond to share the same commit.
        for (unsigned cut = 0; cut < 4 && Clock::now() < next && available(); ++cut) {
            if (cut && !inbox.wait_until(next)) break;
            if (sessions.size() > 1) std::this_thread::sleep_until(std::min(next, Clock::now() + 1ms));
            const auto early = Clock::now();
            if (early >= next || server.stop_requested()) break;
            take();
            if (sessions.can_commit_teleports()) {
                // Preparing every player can add unrelated work. Recheck
                // the complete batch before consuming any of its commands.
                sessions.prepare_tick(world.read_engine());
                prepared = true;
                if (sessions.can_commit_teleports()) {
                    if (auto group = world.apply_teleports(sessions.next_ticket())) {
                        sessions.commit_teleports(group->admitted, group->receipt, *out);
                        out->flush();
                    }
                }
            }
            early_work += Clock::now() - early;
            if (prepared || world.pending_commands()) break;
        }
        // After prepare_tick, no further input or console reads can
        // intervene before advance. A stop must close this tick as well.
        if (!sprint && Clock::now() < next) std::this_thread::sleep_until(next);
        const auto work_start = Clock::now();
        next = next_tick(next, work_start, control.period());
        // An extended freeze can accumulate many prefixes. Leave room for
        // a final batch and let the bounded inbox apply backpressure until
        // the next real advance. Never advance merely to free queue space.
        if (!prepared && !backlogged && world.pending_commands() < World::command_capacity / 2) take();
        const auto now = Sessions::Clock::now();
        if (sessions.size()) active = now;
        const bool run = control.should_run(world.pending_commands() || config.pause_seconds <= 0 ||
                                            now - active < seconds(config.pause_seconds));
        if (run) {
            if (prepared) world.advance();
            else advance();
            if (delayed_save) {
                checkpoint();
                delayed_save = false;
                std::cout << "Saved at tick " << engine.time() << std::endl;
            } else world.save_if_due(sessions.next_ticket(), sessions.forced_chunk_saves());
        } else if (control.frozen()) {
            if (auto group = world.apply_frozen(sessions.next_ticket()))
                sessions.commit_prefix(group->admitted, group->receipt);
        }
        backlogged = !run && world.pending_commands() >= World::command_capacity / 2;
        sessions.publish(world.read_engine(), *out);
        // Publishing can retire a player. Sample after both phases, even while paused.
        publish_listing();
        out->flush();
        if (run && read_console) {
            const auto elapsed = early_work + (Clock::now() - work_start);
            times.record(elapsed);
            if (sprint) {
                sprint_work += elapsed;
                ++sprint_ticks;
            }
            const bool stepping = control.frozen() && control.remaining();
            const auto done = control.completed();
            if (stepping) notify(Notice::none);
            if (done == TickControl::Done::step) std::cout << "Stepped to tick " << engine.time() << std::endl;
            if (done == TickControl::Done::sprint) {
                notify(Notice::state);
                out->flush();
                const auto average = duration<double, std::milli>(sprint_work).count() / sprint_ticks;
                std::cout << "Sprint complete at tick " << engine.time() << ", ticks " << sprint_ticks
                          << ", average ms " << average << std::endl;
            }
        }
        if (sprint) next = Sessions::Clock::now();
    }

    // stop() joins every producer. Only then does one last prefix contain
    // every outstanding disconnect, including those of a paused world.
    server.stop();
    if (backlogged) advance();
    take();
    if (sessions.size() || inbox.pending()) throw std::logic_error("undrained play sessions after shutdown");
    publish_listing();
    if (world.pending_commands()) advance();
    world.save(sessions.next_ticket(), World::SavePoint::shutdown, sessions.forced_chunk_saves());
    std::cout << "Stopped at tick " << engine.time() << std::endl;
}

} // namespace circuit::app
