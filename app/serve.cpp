// SPDX-License-Identifier: AGPL-3.0-only
#include "serve.hpp"
#include "../src/view/command_feedback.hpp"
#include <deque>
#include <format>
#include <set>
#include "../src/server/access.hpp"
#include "../src/server/pack_reload.hpp"
#include "../src/server/server_icon.hpp"
#include "console.hpp"
#include "server_properties.hpp"
#include "tick_clock.hpp"
#include "world.hpp"
#include "../src/net/server.hpp"
#include "../src/net/session.hpp"
#include "../src/view/sessions.hpp"
#include "../src/view/command_help.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <thread>
#include <unistd.h>
#include <utility>

namespace circuit::app {

void serve(const Config& config, bool read_console, PropertiesFile* properties, std::string console_input) {
    using namespace std::chrono;
    using view::Sessions;
    const auto& bundle = config.bundle();
    // The listener also owns the name cache. Its disk must outlive its
    // last save, even when the stack unwinds after a simulation failure.
    std::jthread deadline;
    storage::PosixFilesystem access_disk;
    net::ListenerConfig listener;
    listener.version = config.version;
    listener.motd = config.motd;
    if (config.enable_query) {
        listener.query_port = config.query_port;
        listener.query_map = config.query_map();
    }
    listener.status = config.status;
    listener.rate_limit = static_cast<std::uint32_t>(config.rate_limit);
    listener.max_players = static_cast<std::uint32_t>(config.players);
    listener.max_connections = config.connections;
    listener.max_waiting_per_address = config.waiting_per_address;
    listener.timeout = seconds(config.login_timeout);
    listener.offline_login = config.offline;
    listener.local_operators = config.offline && (config.address == "127.0.0.1" || config.address == "::1");
    std::shared_ptr<auth::ChatTrust> chat_trust;
    if (!config.offline) {
        chat_trust = std::make_shared<auth::ChatTrust>();
        listener.verify_session = net::session_verifier({}, chat_trust);
    }
    listener.compression_threshold = config.compression;
    listener.play_input = true;
    listener.resource_pack = config.client_pack.resolve(config.protocol());
    listener.bug_report_link = config.bug_report_link;
    listener.accepts_transfers = config.accepts_transfers;
    listener.secure_chat = !config.offline && config.enforce_secure_profile;
    listener.max_queued_bytes = config.queued_bytes;
    // Resolve any saved pack while holding the world lock. Bind before
    // publishing the startup checkpoint, including for a new world.
    auto world = World::open(config, World::Open::prepare);
    const auto& access_root = config.server_directory.empty() ? config.world : config.server_directory;
    std::vector<std::byte> icon;
    if (!access_root.empty()) {
        std::ifstream file(access_root / "server-icon.png", std::ios::binary);
        if (const std::string raw{std::istreambuf_iterator<char>(file), {}}; file.is_open()) {
            auto picture = server::read_icon(std::as_bytes(std::span(raw)));
            // The status is one string, with room for the other fields.
            if (picture && picture->size() * 4 / 3 + 6 * config.motd.size() > 32'000) picture = std::unexpected("is too large");
            if (picture) {
                icon = std::move(*picture);
                listener.favicon = server::icon_uri(icon);
            } else std::cerr << "Ignoring server-icon.png: " << picture.error() << '\n';
        }
    }
    auto access = access_root.empty() ? std::make_shared<server::access::Book>() :
                  std::make_shared<server::access::Book>(access_disk, access_root, server::access::Settings{
                      .external = properties ? [properties](bool whitelist, std::int32_t minutes) {
                          return properties->save(whitelist, minutes);
                      } : server::access::Settings::Sink{}});
    if (properties) for (const auto& note : properties->notes()) std::cerr << note << '\n';
    auto warn = [&access, shown = std::size_t{}] mutable {
        for (; shown < access->warnings().size(); ++shown) std::cerr << access->warnings()[shown] << '\n';
    };
    warn();
    if (properties && !config.world.empty() && config.world.lexically_normal() != access_root.lexically_normal())
        for (const auto& name : server::access::occupied(access_disk, config.world))
            std::cerr << "Ignoring " << (config.world / name).string() << ": the access lists of this server are in " << access_root.string()
                      << ". Move the entries there if they still apply.\n";
    access->configure(config.whitelist, config.idle_minutes);
    listener.access = access;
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
    // Only a started world may share its directory with these files.
    access->settle();
    warn();
    if (properties) if (const auto status = properties->save(); !status) std::cerr << status.error() << '\n';
    bool saving = true;
    const bool reloadable = config.use_v15 && listener.data && listener.data->packs;
    const auto menu_for = [&](std::uint8_t level) {
        return view::operator_menu(bundle, world.difficulty(), config.player_rules, true,
            {.effects = true, .spawnpoint = true,
             .recipes = listener.data && listener.data->game && listener.data->recipe_book, .spectate = true, .attributes = true, .items = true,
             .clear = true, .default_mode = true, .give = true, .block_source = true, .block_target = true, .data = true,
             .player_data = true, .storage = true, .entity_data = true, .advancements = true,
             .loot = listener.data && listener.data->game && !listener.data->game->reward_tables.empty(), .locate = true, .teams = true,
             .criteria = true, .minecart_improvements = listener.data && data::selects_experiment(listener.data->experiment(), "minecart_improvements"), .dialogs = true, .waypoints = true,
             .transfer = true, .administration = true, .operations = true, .packs = reloadable, .permission = level});
    };
    const auto menu = menu_for(4);
    Sessions::Config options{
        .max_players = config.players,
        .view_distance = config.view,
        .simulation_distance = config.simulation,
        .tracking_distance = 128,
        .first_ticket = world.next_ticket(),
        .spawn = [&](const auto&) { return world.spawn(); },
        .initial_game_mode = config.game_mode,
        .soft_limit = config.queued_bytes / 2,
        .keep_alive_interval = 15s,
        .keep_alive_timeout = seconds(config.keep_alive_timeout),
        .data = listener.data,
        .entity_occupied = [&](protocol::Uuid uuid) { return world.entity_occupied(uuid); },
        .allow_local_commands = config.allow_local_commands,
        .use_spawn_radius = config.player_rules,
        .local_command_tree = out->share(menu.packet),
        .difficulty = world.difficulty(),
        .difficulty_locked = world.read_engine().globals().difficulty_locked,
        .hide_online_players = config.hide_online_players,
        .query_enabled = config.enable_query,
        .chunk_feedback = true,
        .flat_biome = world.flat_biome(),
        .void_preset = world.void_preset(),
        .biomes = world.biomes(),
        .stored_biomes = world.stored_biomes(),
        .hashed_seed = world.hashed_seed(),
        .allow_flight = config.allow_flight,
        .command_blocks = config.command_blocks,
        .local_seed = world.seed(),
        .motd = config.motd,
        .icon = std::move(icon),
        .spawn_angle = world.spawn_angle(),
        .command_help = menu.help,
        .force_game_mode = config.force_game_mode,
        .host_rules = world.host_rules(),
        .verified_only = !config.offline,
        .chat_trust = chat_trust,
        .secure_chat = listener.secure_chat,
        .access = access,
        .enforce_whitelist = config.enforce_whitelist,
        .op_level = config.op_level,
        .broadcast_console = !properties || properties->values().flag("broadcast-console-to-ops"),
        .broadcast_range = config.broadcast_range,
        .spawn_protection = config.spawn_protection,
        .local_operators = listener.local_operators,
    };
    options.presentation_fault = [](std::string_view report) { std::cerr << report << std::endl; };
    // Each permission level shares immutable wire bytes and the same
    // filtered command graph for help. No rebuild is needed on promotion.
    for (std::uint8_t level : {0, 2, 3}) {
        const auto scoped = menu_for(level);
        options.permission_trees[level] = out->share(scoped.packet);
        options.permission_help[level] = scoped.help;
    }
    options.permission_trees[1] = options.permission_trees[0];
    options.permission_help[1] = options.permission_help[0];
    options.permission_trees[4] = options.local_command_tree;
    options.permission_help[4] = menu.help;
    if (read_console) options.console_reply = [](std::string_view text) { std::cout << text << std::endl; };
    struct ControlRequest {
        net::ConnId sender;
        std::string root;
        ConsoleCommand command;
    };
    std::deque<ControlRequest> requests;
    options.control_request = [&](net::ConnId sender, std::string_view line) {
        if (requests.size() >= 128) return false;
        const auto root = line.substr(0, line.find(' '));
        auto command = Console::parse(line);
        if (!command || command->kind == ConsoleCommand::invalid) return false;
        requests.push_back({sender, std::string(root), std::move(*command)});
        return true;
    };
    options.template_file = [&world](std::string_view name) { return world.template_file(name); };
    if (reloadable) {
        options.find_packs = [folder = std::make_shared<server::PackFolder>(bundle, config.packs)] { return folder->list(); };
        options.disabled_packs = world.disabled_packs();
        if (!config.packs.folder.empty())
            options.create_pack = [packs = config.packs](const std::string& name, const std::string& meta) { return server::create_pack(packs, name, meta); };
        options.reload = [&world](const auto& names) { return world.prepare_reload(names); };
    }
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
    // A fault while the server stops ends the program: nobody asked it to run on.
    bool stopping = false;
    Console console(read_console ? STDIN_FILENO : -1, std::move(console_input));
    // A blocked kernel write cannot safely be cancelled or detached. Leave
    // both histories in place and fail the process if its end takes too long.
    const auto limit_shutdown = [&] {
        if (config.world.empty() || deadline.joinable()) return;
        deadline = std::jthread([](std::stop_token stop) {
            std::condition_variable_any wake;
            std::mutex mutex;
            std::unique_lock lock(mutex);
            wake.wait_for(lock, stop, seconds(60), [] { return false; });
            if (stop.stop_requested()) return;
            constexpr char message[] = "World shutdown timed out after 60 seconds. Save unconfirmed.\n";
            const auto written = ::write(STDERR_FILENO, message, sizeof(message) - 1);
            (void)written;
            std::_Exit(1);
        });
    };
    const auto simulate = [&](auto&& run) {
        try {
            return run();
        } catch (const std::exception& e) {
            // Closing the world waits for a save that is still writing. Say
            // why the server stops before that, and never wait for ever.
            std::cerr << "Stopping: " << e.what() << std::endl;
            limit_shutdown();
            if (!world.fault()) throw;
            throw SimulationFault(*world.fault(), config.contain_faults && !config.world.empty() && !stopping && !server.stop_requested(),
                                  console.unread());
        }
    };
    const auto advance = [&] {
        sessions.prepare_tick(world.read_engine());
        simulate([&] { world.advance(); });
    };

    if (config.offline) std::cerr << "Offline mode accepts unverified player identities.\n";
    if (config.allow_local_commands) std::cerr << "Local commands are enabled for every connected player.\n";
    if (!listener.data->experiment().empty())
        std::cerr << "Built-in pack " << listener.data->experiment() << " selected for data and client configuration. "
                  << "Experimental simulation is incomplete.\n";
    if (config.world.empty()) std::cerr << "No world directory configured. This world will not be saved.\n";
    publish_listing();
    server.start();
    const auto& bound = server.endpoints().front();
    std::cout << "Serving " << bundle.id << (config.offline ? " strict offline at " : " strict online at ") << bound.address << ":" << bound.port
              << " tick " << world.engine().time() << std::endl;
    bool delayed_save = false;
    bool select_forced = false;
    // Who asked for a save. The console has no connection.
    std::set<std::optional<net::ConnId>> delayed_replies;
    std::set<std::optional<net::ConnId>> saving_replies;
    std::optional<std::uint64_t> requested;
    const auto save_names = [&](bool background = true) {
        if (const auto status = access->save_names(background); !status) std::cerr << status.error() << '\n';
    };
    const auto feedback = [&](const std::optional<net::ConnId>& sender, const view::command_feedback::Tag& line) {
        if (sender) sessions.control_feedback(*sender, line, *out);
        else sessions.server_feedback(line, *out);
    };
    // Poll even when paused. Never acknowledge a request with the result of
    // an earlier cut. Requests waiting for the same cut can share it.
    const auto checkpoint = [&](bool automatic) {
        if (select_forced && !world.has_open_tick()) {
            world.remember_forced(sessions.forced_chunk_saves());
            select_forced = false;
        }
        if (!world.poll_save()) return false;
        if (requested) {
            for (const auto id : saving_replies)
                feedback(id, view::command_feedback::translated("commands.save.success"));
            saving_replies.clear();
            std::cout << "Saved at tick " << *requested << std::endl;
            requested.reset();
        }
        if (!delayed_save || world.has_open_tick()) return false;
        world.request_save(sessions.next_ticket(), automatic ? sessions.forced_chunk_saves() : World::ForcedSaves{});
        requested = world.engine().time();
        saving_replies.swap(delayed_replies);
        delayed_save = false;
        save_names();
        return true;
    };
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
    // The end of a sprint is the server's own news, whoever began it.
    const auto report_sprint = [&] {
        using namespace view::command_feedback;
        if (!sprint_ticks) return;
        const auto average = duration<double, std::milli>(sprint_work).count() / sprint_ticks;
        auto args = Tag::list(TagType::compound);
        for (auto value : {Tag::int_(static_cast<std::int32_t>(std::min(1000 / average, 1e9))), Tag::string(std::format("{:.2f}", average))}) {
            auto field = Tag::compound();
            field.set("", std::move(value));
            args.push(std::move(field));
        }
        feedback({}, translated("commands.tick.sprint.report", std::move(args)));
    };
    const auto handle = [&](ConsoleCommand command) {
        if (command.clock() && command.kind != ConsoleCommand::query && command.kind != ConsoleCommand::game_time)
            report_clock = true;
        switch (command.kind) {
        case ConsoleCommand::stop: return false;
        case ConsoleCommand::query:
            std::cout << "Tick " << world.engine().time() << ", players " << sessions.size();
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
            std::cout << "The time is " << world.engine().time() % INT32_MAX << std::endl;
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
                std::cout << "Sprinting from tick " << world.engine().time() << std::endl;
            } else {
                std::cout << "Invalid sprint duration" << std::endl;
            }
            break;
        case ConsoleCommand::cancel_sprint:
            if (control.cancel_sprint()) {
                report_sprint();
                notify(Notice::state);
                std::cout << "Sprint stopped at tick " << world.engine().time() << std::endl;
            } else std::cout << "No sprint in progress" << std::endl;
            break;
        case ConsoleCommand::rate:
            control.rate(command.target_rate);
            notify(Notice::state);
            std::cout << "Target tick rate " << control.rate() << std::endl;
            break;

        case ConsoleCommand::save_on:
        case ConsoleCommand::save_off:
            saving = command.kind == ConsoleCommand::save_on;
            std::cout << (saving ? "Automatic saving enabled" : "Automatic saving disabled") << std::endl;
            break;
        case ConsoleCommand::save:
            if (config.world.empty()) {
                std::cout << "No world directory configured" << std::endl;
            } else {
                delayed_save = select_forced = true;
                if (world.has_open_tick()) std::cout << "Save deferred until the next completed tick" << std::endl;
                else if (!world.poll_save()) std::cout << "Save deferred until the current save finishes" << std::endl;
            }
            break;
        case ConsoleCommand::admin:
            sessions.console_admin(command.text, *out);
            break;
        case ConsoleCommand::transfer:
            sessions.console_transfer(command.text, *out);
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

    // Run one command and tell the players what came of it. The console, which
    // is no player, has its own text already: operators hear what it changed.
    const auto answer = [&](const std::optional<net::ConnId>& sender, const ConsoleCommand& command) {
        using namespace view::command_feedback;
        const auto kind = command.kind;
        const auto line = [&](std::string key, Tag args = {}, bool error = false) {
            auto reply = translated(std::move(key), std::move(args));
            if (error) reply = red_line(std::move(reply));
            // A query can name the same clock state as a change.
            if (!error && kind != ConsoleCommand::query) feedback(sender, reply);
            else if (sender) sessions.control_reply(*sender, reply, *out);
        };
        const bool before = saving;
        const bool frozen = control.frozen(), sprinting = control.sprinting();
        const bool stepping = frozen && control.remaining();
        if (kind == ConsoleCommand::save && sender) sessions.control_reply(*sender, translated("commands.save.saving"), *out);
        if (kind == ConsoleCommand::stop && sender) line("commands.stop.stopping");
        const auto keep_running = handle(command);
        switch (kind) {
        case ConsoleCommand::save:
            if (config.world.empty()) line("commands.save.failed", {}, true);
            else delayed_replies.insert(sender);
            break;
        case ConsoleCommand::save_on:
        case ConsoleCommand::save_off:
            if (saving == before) line(saving ? "commands.save.alreadyOn" : "commands.save.alreadyOff", {}, true);
            else line(saving ? "commands.save.enabled" : "commands.save.disabled");
            break;
        case ConsoleCommand::freeze: line("commands.tick.status.frozen"); break;
        case ConsoleCommand::unfreeze: line("commands.tick.status.running"); break;
        case ConsoleCommand::rate:
            line("commands.tick.rate.success", strings({std::format("{:.1f}", control.rate())}));
            break;
        case ConsoleCommand::query: {
            const auto sample = times.report();
            line(control.frozen() ? "commands.tick.status.frozen" :
                 control.sprinting() ? "commands.tick.status.sprinting" : "commands.tick.status.running");
            line("commands.tick.query.rate.running", strings({std::format("{:.1f}", control.rate()),
                 std::format("{:.1f}", sample.mean_ms), std::format("{:.1f}", 1000.0 / control.rate())}));
            auto args = Tag::list(TagType::compound);
            const auto argument = [&](Tag value) {
                auto field = Tag::compound();
                field.set("", std::move(value));
                args.push(std::move(field));
            };
            for (const auto timing : {sample.p50_ms, sample.p95_ms, sample.p99_ms})
                argument(Tag::string(std::format("{:.1f}", timing)));
            argument(Tag::int_(static_cast<int>(sample.count)));
            line("commands.tick.query.percentiles", std::move(args));
            break;
        }
        case ConsoleCommand::step:
            if (frozen) feedback(sender, numeric_arguments("commands.tick.step.success", {static_cast<int>(command.ticks)}, bundle.protocol == 772));
            else line("commands.tick.step.fail", {}, true);
            break;
        case ConsoleCommand::cancel_step:
            line(stepping ? "commands.tick.step.stop.success" : "commands.tick.step.stop.fail", {}, !stepping);
            break;
        case ConsoleCommand::sprint:
            if (control.sprinting()) line("commands.tick.status.sprinting");
            break;
        case ConsoleCommand::cancel_sprint:
            line(sprinting ? "commands.tick.sprint.stop.success" : "commands.tick.sprint.stop.fail", {}, !sprinting);
            break;
        default: break;
        }
        return keep_running;
    };
    const auto poll_operators = [&] {
        for (int i = 0; i < 16 && !requests.empty(); ++i) {
            const auto request = std::move(requests.front());
            requests.pop_front();
            if (!sessions.can_control(request.sender, request.root)) continue;
            if (!answer(request.sender, request.command)) {
                out->flush();
                return false;
            }
            if (!request.command.clock()) break;
        }
        return true;
    };
    const auto poll_console = [&] {
        // A short batch of controls can replace or cancel a request before
        // the first step. Keep a single nonblocking read and cap work even
        // with a regular file as input. Save and stop retain their own turns.
        for (int i = 0; i < 16; ++i) {
            const auto command = console.next(i == 0);
            if (!command) break;
            if (i && !command->clock()) {
                console.defer(*command);
                break;
            }
            if (!answer({}, *command)) return false;
            if (!command->clock()) break;
        }
        return true;
    };

    auto next = Sessions::Clock::now();
    auto active = next;
    bool backlogged = false;
    // The last tick, until the next one shows how long it waited.
    std::optional<Sessions::Clock::time_point> tick_began;
    Sessions::Clock::duration tick_work{};
    while (!server.stop_requested()) {
        using Clock = Sessions::Clock;
        // Wake the simulation owner, never a second game loop. An ordinary
        // sleep is enough when the clock or the pending batch rules out a
        // synchronous relocation.
        const auto available = [&] {
            return (config.allow_local_commands || !access->entries().operators.empty()) &&
                   config.player_rules && sessions.size() &&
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
        if (!requests.empty() && !poll_operators()) break;
        simulate([&] { return checkpoint(false); });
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
                    if (auto group = simulate([&] { return world.apply_teleports(sessions.next_ticket(), !access->entries().operators.empty()); })) {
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
        // a final batch and refuse what players do until the next real
        // advance. Never advance merely to free queue space. Operators must
        // still reach the clock, or nothing ever frees it. A clock that runs
        // makes room in this very turn, so its input can wait for the next.
        const bool full = world.pending_commands() >= World::command_capacity / 2;
        sessions.strain(full && control.frozen());
        if (!prepared && (!full || control.frozen())) take();
        const auto now = Sessions::Clock::now();
        if (sessions.size()) active = now;
        const bool run = control.should_run(world.pending_commands() || config.pause_seconds <= 0 ||
                                            now - active < seconds(config.pause_seconds));
        if (run) {
            if (prepared) simulate([&] { world.advance(); });
            else advance();
            simulate([&] {
                if (!checkpoint(saving && world.engine().time() % config.autosave == 0) && saving)
                    world.save_if_due(sessions.next_ticket(), sessions.forced_chunk_saves());
            });
            // Commands find offline players by this file, also after a crash.
            if (world.engine().time() % config.autosave == 0) save_names();
        } else if (control.frozen()) {
            sessions.prepare_frozen();
            if (world.can_tick_frozen_players()) sessions.prepare_frozen_players(world.read_engine());
            if (auto group = simulate([&] { return world.apply_frozen(sessions.next_ticket()); }))
                sessions.commit_prefix(group->admitted, group->receipt);
        }
        backlogged = !run && world.pending_commands() >= World::command_capacity / 2;
        if (tick_began) {
            const auto count = [](Clock::duration time) { return std::int64_t{duration_cast<std::chrono::nanoseconds>(time).count()}; };
            const auto whole = work_start - *tick_began;
            sessions.sample_tick({count(whole), count(tick_work), count(early_work), count(std::max(Clock::duration{}, whole - tick_work - early_work))}, *out);
            tick_began.reset();
        }
        sessions.publish(world.read_engine(), *out);
        sessions.apply_pack_request(*out, saving);
        // Publishing can retire a player. Sample after both phases, even while paused.
        publish_listing();
        out->flush();
        if (run) {
            const auto elapsed = early_work + (Clock::now() - work_start);
            times.record(elapsed);
            tick_began = work_start;
            tick_work = elapsed - early_work;
            if (sprint) {
                sprint_work += elapsed;
                ++sprint_ticks;
            }
            const bool stepping = control.frozen() && control.remaining();
            const auto done = control.completed();
            if (stepping) notify(Notice::none);
            if (done == TickControl::Done::step) std::cout << "Stepped to tick " << world.engine().time() << std::endl;
            if (done == TickControl::Done::sprint) {
                report_sprint();
                notify(Notice::state);
                out->flush();
                const auto average = duration<double, std::milli>(sprint_work).count() / sprint_ticks;
                std::cout << "Sprint complete at tick " << world.engine().time() << ", ticks " << sprint_ticks
                          << ", average ms " << average << std::endl;
            }
        }
        if (sprint) next = Sessions::Clock::now();
    }

    // stop() joins every producer. Only then does one last prefix contain
    // every outstanding disconnect, including those of a paused world.
    stopping = true;
    limit_shutdown();
    server.stop();
    if (backlogged) advance();
    sessions.strain(false);
    take();
    if (sessions.size() || inbox.pending()) throw std::logic_error("undrained play sessions after shutdown");
    publish_listing();
    // One more tick records what still waits, also the time that the border
    // moved during a pause or a freeze without players.
    if (world.pending_commands() || sessions.border_waits()) advance();
    // Those that found no room follow in ticks of their own.
    while (sessions.departures_wait()) advance();
    world.save(sessions.next_ticket(), World::SavePoint::shutdown, sessions.forced_chunk_saves());
    save_names(false);
    if (requested) std::cout << "Saved at tick " << *requested << std::endl;
    std::cout << "Stopped at tick " << world.engine().time() << std::endl;
}

} // namespace circuit::app
