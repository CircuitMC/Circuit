// SPDX-License-Identifier: AGPL-3.0-only
#include "fixtures.hpp"
#include "serve.hpp"
#include "server_properties.hpp"
#include "world.hpp"
#include "../src/server/entity_target.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/server/data_report.hpp>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace circuit::app {
namespace {
constexpr auto usage =
    "usage: circuit-server <command> [options]\n"
    "  --serve [--online|--offline] [--port N] [--world <dir>] [--console] [--bonus-chest|--bonusChest]\n"
    "  --import-anvil <source> --world <dir> [--substitute-unsupported] [--activate-passive-spawners] [--activate-mob-spawners]\n"
    "  --export-anvil <new-dir> --world <dir>\n"
    "  --local-player <uuid> maps level.dat Data.Player on Anvil import or export under v15.\n"
    "  --on-fault contain|stop: after a fault inside a tick, repair the world and restart (default), or stop\n"
    "  --data-report\n"
    "  --check-fixture <file> [--check-fixture <file> ...]\n"
    "  --record-fixture <skeleton> --output <file>\n"
    "    Use --experiment <id> with --vanilla-jar for an experimental fixture, once for each experiment.\n"
    "  --diff-fixtures <first> <second> [--tolerance <blocks>]\n"
    "  --compatibility\n"
    "  --list-versions | --version | --help\n"
    "Options: --game-version java-1.21.8|java-1.21.4, --vanilla-jar <file>, --biome-reports <dir>, --data-pack <dir-or-zip> ...\n"
    "Use --entity-namespace <uuid> for persistent identity worlds. Keep the same UUID on every open.\n"
    "Add --player-rules (v14) or --player-rules=v15 with --entity-namespace for persistent players.\n"
    "         --builtin-pack <id> (a built-in experiment for server, Anvil or data report; repeatable)\n"
    "         --properties <server.properties> (an official file, with --serve; --config and options replace its values)\n"
    "Use --config <file> for server, Anvil and data commands. Anvil requires the matching world version.\n";

constexpr auto console_variable = "CIRCUIT_CONSOLE_INPUT";
int run(int argc, char** argv) {
    std::string command, anvil, file, official;
    std::vector<std::pair<std::string, std::string>> settings;
    std::optional<contracts::PlayerKey> local_player;
    bool bonus_chest = false;
    bool substitute = false, activate_spawners = false, activate_mobs = false, network = false, console = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto value = [&]() -> std::string {
            if (i + 1 >= argc || !*argv[i + 1] || std::string_view(argv[i + 1]).starts_with("--")) throw std::invalid_argument(arg + " requires a value");
            return argv[++i];
        };
        if ((arg == "--help" || arg == "-h" || arg == "--version" || arg == "--list-versions") && argc != 2)
            throw std::invalid_argument(arg + " must be used alone");
        if (arg == "--help" || arg == "-h") {
            std::cout << usage;
            return 0;
        }
        if (arg == "--version") {
            std::cout << "Circuit 0.1.0 (AGPL-3.0-only)\n";
            return 0;
        }
        if (arg == "--list-versions") {
            std::cout << "java-1.21.8\njava-1.21.4\n";
            return 0;
        }
        if (arg == "--check-fixture" || arg == "--record-fixture" || arg == "--diff-fixtures" ||
            arg == "--compatibility" || arg == "--experiment")
            return fixtures(argc, argv, runtime::strict_engine_factory());
        if (arg == "--serve" || arg == "--data-report" || arg == "--import-anvil" || arg == "--export-anvil") {
            if (!command.empty()) throw std::invalid_argument("choose one command");
            command = arg;
            if (arg.ends_with("-anvil")) anvil = value();
        } else if (arg == "--substitute-unsupported") substitute = true;
        else if (arg == "--activate-passive-spawners") activate_spawners = true;
        else if (arg == "--activate-mob-spawners") activate_mobs = true;
        else if (arg == "--console") console = true;
        else if (arg == "--local-player") {
            if (local_player) throw std::invalid_argument("duplicate --local-player");
            const auto text = value();
            const auto uuid = server::command_uuid(text);
            if (!uuid || *uuid == entity::Uuid{} || text != uuid->text())
                throw std::invalid_argument("--local-player requires a nonzero lower-case UUID");
            local_player = contracts::PlayerKey{uuid->high, uuid->low};
        }
        else if (arg == "--bonus-chest" || arg == "--bonusChest") {
            if (bonus_chest) throw std::invalid_argument("duplicate bonus chest option");
            bonus_chest = true;
        }
        else if (arg == "--player-rules") settings.emplace_back("player-rules", "true");
        else if (arg == "--player-rules=v15") settings.emplace_back("player-rules", "v15");
        else if (arg == "--config") file = value();
        else if (arg == "--properties") official = value();
        else if (arg == "--offline" || arg == "--online" || arg == "--port") {
            network = true;
            if (arg == "--offline" || arg == "--online") settings.emplace_back("online-mode", arg == "--online" ? "true" : "false");
            else settings.emplace_back("port", value());
        } else if (arg == "--on-fault") settings.emplace_back("on-fault", value());
        else if (arg == "--world") settings.emplace_back("world-directory", value());
        else if (arg == "--builtin-pack") settings.emplace_back("builtin-pack", value());
        else if (arg == "--vanilla-jar") settings.emplace_back("vanilla-server-jar", value());
        else if (arg == "--data-pack" || arg == "--game-version" || arg == "--entity-namespace" || arg == "--biome-reports")
            settings.emplace_back(arg.substr(2), value());
        else throw std::invalid_argument("unknown option " + arg);
    }
    if (command.empty()) {
        std::cerr << usage;
        return 2;
    }
    if (local_player && command != "--import-anvil" && command != "--export-anvil")
        throw std::invalid_argument("--local-player requires an Anvil conversion");
    if (activate_spawners && command != "--import-anvil")
        throw std::invalid_argument("--activate-passive-spawners requires --import-anvil");
    if (activate_mobs && command != "--import-anvil")
        throw std::invalid_argument("--activate-mob-spawners requires --import-anvil");
    if (substitute && command != "--import-anvil") throw std::invalid_argument("substitution requires --import-anvil");
    if (network && command != "--serve") throw std::invalid_argument("network options require --serve");
    if (console) {
        if (command != "--serve") throw std::invalid_argument("--console requires --serve");
        const auto flags = ::fcntl(STDIN_FILENO, F_GETFL);
        struct stat info {};
        if (flags < 0 || (flags & O_ACCMODE) == O_WRONLY || ::fstat(STDIN_FILENO, &info) < 0 || S_ISDIR(info.st_mode)
#ifdef O_PATH
            || (flags & O_PATH)
#endif
        )
            throw std::invalid_argument("--console requires readable standard input");
    }
    std::optional<PropertiesFile> properties;
    if (!official.empty()) {
        if (command != "--serve") throw std::invalid_argument("--properties requires --serve");
        properties.emplace(official);
    }
    auto config = properties ? properties->config() : Config{};
    if (!file.empty()) config = load_config(file, std::move(config));
    for (const auto& [key, value] : settings) config.set(key, value);
    if (properties) properties->create_world(config);
    if (bonus_chest) {
        if (command != "--serve") throw std::invalid_argument("--bonus-chest requires --serve");
        config.bonus_chest = true;
    }
    if (!config.world.empty()) config.packs.folder = config.world / "datapacks";
    const auto& bundle = config.bundle();
    if (!anvil.empty() && !bundle.save_conversion) throw std::invalid_argument("Anvil conversion unavailable for the selected version");
    if (command == "--data-report") {
        const auto report = server::data_report(bundle, config.packs, config.builtin_pack);
        if (!report) throw std::runtime_error(report.error());
        std::cout << *report;
        return 0;
    }
    if (command == "--serve") {
        std::string unread;
        if (const auto* saved = std::getenv(console_variable)) unread = saved;
        ::unsetenv(console_variable);
        serve(config, console, properties ? &*properties : nullptr, std::move(unread));
    }
    else if (command == "--import-anvil") {
        const auto report = import_from(config, *load_world_data(config), anvil, substitute, activate_spawners, activate_mobs, local_player);
        if (report.experiment) std::cout << "Imported built-in pack " << report.experiment->name << '\n';
        std::cout << "Imported " << report.chunks << " chunks, " << report.entities << " entities, " << report.players << " players\n";
        for (const auto& [kind, count] : report.unsupported) std::cout << "Substituted " << count << " " << kind << '\n';
        for (const auto& note : report.notes) std::cout << note << '\n';
    } else {
        check_export_paths(config.world, anvil);
        const auto world = World::open(config, World::Open::existing);
        const auto report = world.export_to(anvil, local_player);
        if (report.experiment) std::cout << "Exported built-in pack " << report.experiment->name << '\n';
        std::cout << "Exported " << report.chunks << " chunks, " << report.entities << " entities, " << report.players << " players\n";
        for (const auto& note : report.notes) std::cout << note << '\n';
    }
    return 0;
}

// Replaces this program with a fresh one after a fault inside a tick. The
// start repairs the world. The times of earlier restarts travel in the
// environment, so that a fault that comes back at once ends the server. So
// does the console input that this program has read but not carried out.
int restart_after_fault(char** argv, const std::string& console) {
    constexpr auto variable = "CIRCUIT_FAULT_RESTARTS";
    constexpr std::size_t most = 3;
    constexpr std::int64_t window = 600;
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::vector<std::int64_t> times;
    if (const auto* saved = std::getenv(variable)) {
        std::istringstream in(saved);
        for (std::int64_t at{}; in >> at;)
            if (at <= now && now - at < window) times.push_back(at);
    }
    if (times.size() >= most) {
        std::cerr << "FAULT the server has restarted " << times.size() << " times within 10 minutes and stays down\n";
        return 1;
    }
    times.push_back(now);
    std::string text;
    for (const auto at : times) text += std::to_string(at) + ' ';
    std::cerr << "FAULT restart " << times.size() << " of " << most << std::endl;
    std::cout.flush();
    if (::setenv(variable, text.c_str(), 1) == 0 && ::setenv(console_variable, console.c_str(), 1) == 0) ::execv("/proc/self/exe", argv);
    std::cerr << "circuit-server: cannot restart: " << std::strerror(errno) << '\n';
    return 1;
}
} // namespace
} // namespace circuit::app

int main(int argc, char** argv) {
    try {
        return circuit::app::run(argc, argv);
    } catch (const circuit::app::SimulationFault& e) {
        // Everything of the failed run is closed here.
        std::cerr << "FAULT " << e.what() << '\n';
        return e.restart ? circuit::app::restart_after_fault(argv, e.console) : 1;
    } catch (const std::exception& e) {
        std::cerr << "circuit-server: " << e.what() << '\n';
        return 1;
    }
}
