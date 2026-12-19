// SPDX-License-Identifier: AGPL-3.0-only
#include "fixtures.hpp"
#include "serve.hpp"
#include "world.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/server/data_report.hpp>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace circuit::app {
namespace {
constexpr auto usage =
    "usage: circuit-server <command> [options]\n"
    "  --serve --offline [--port N] [--world <dir>] [--console]\n"
    "  --import-anvil <source> --world <dir> [--substitute-unsupported] [--activate-passive-spawners]\n"
    "  --export-anvil <new-dir> --world <dir>\n"
    "  --data-report\n"
    "  --check-fixture <file> [--check-fixture <file> ...]\n"
    "  --record-fixture <skeleton> --output <file>\n"
    "  --diff-fixtures <first> <second> [--tolerance <blocks>]\n"
    "  --compatibility\n"
    "  --list-versions | --version | --help\n"
    "Options: --game-version java-1.21.8|java-1.21.4, --vanilla-jar <file>, --data-pack <dir-or-zip> ...\n"
    "Use --entity-namespace <uuid> for persistent identity worlds. Keep the same UUID on every open.\n"
    "Add --player-rules (v14) or --player-rules=v15 with --entity-namespace for persistent players.\n"
    "         --builtin-pack <id> (one built-in experiment for server, Anvil or data report)\n"
    "Use --config <file> for server, Anvil and data commands. Anvil requires the matching world version.\n";

int run(int argc, char** argv) {
    std::string command, anvil, file;
    std::vector<std::pair<std::string, std::string>> settings;
    bool substitute = false, activate_spawners = false, network = false, console = false;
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
            arg == "--compatibility")
            return fixtures(argc, argv, runtime::strict_engine_factory());
        if (arg == "--serve" || arg == "--data-report" || arg == "--import-anvil" || arg == "--export-anvil") {
            if (!command.empty()) throw std::invalid_argument("choose one command");
            command = arg;
            if (arg.ends_with("-anvil")) anvil = value();
        } else if (arg == "--substitute-unsupported") substitute = true;
        else if (arg == "--activate-passive-spawners") activate_spawners = true;
        else if (arg == "--console") console = true;
        else if (arg == "--player-rules") settings.emplace_back("player-rules", "true");
        else if (arg == "--player-rules=v15") settings.emplace_back("player-rules", "v15");
        else if (arg == "--config") file = value();
        else if (arg == "--offline" || arg == "--port") {
            network = true;
            if (arg == "--offline") settings.emplace_back("online-mode", "false");
            else settings.emplace_back("port", value());
        } else if (arg == "--world") settings.emplace_back("world-directory", value());
        else if (arg == "--builtin-pack") settings.emplace_back("builtin-pack", value());
        else if (arg == "--vanilla-jar") settings.emplace_back("vanilla-server-jar", value());
        else if (arg == "--data-pack" || arg == "--game-version" || arg == "--entity-namespace") settings.emplace_back(arg.substr(2), value());
        else throw std::invalid_argument("unknown option " + arg);
    }
    if (command.empty()) {
        std::cerr << usage;
        return 2;
    }
    if (activate_spawners && command != "--import-anvil")
        throw std::invalid_argument("--activate-passive-spawners requires --import-anvil");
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
    auto config = file.empty() ? Config{} : load_config(file);
    for (const auto& [key, value] : settings) config.set(key, value);
    const auto& bundle = config.bundle();
    if (!anvil.empty() && !bundle.save_conversion) throw std::invalid_argument("Anvil conversion unavailable for the selected version");
    if (command == "--data-report") {
        const auto report = server::data_report(bundle, config.packs, config.builtin_pack);
        if (!report) throw std::runtime_error(report.error());
        std::cout << *report;
        return 0;
    }
    if (command == "--serve") serve(config, console);
    else if (command == "--import-anvil") {
        const auto report = import_from(config, *load_world_data(config), anvil, substitute, activate_spawners);
        if (report.experiment) std::cout << "Imported built-in pack " << report.experiment->name << '\n';
        std::cout << "Imported " << report.chunks << " chunks, " << report.entities << " entities\n";
        for (const auto& [kind, count] : report.unsupported) std::cout << "Substituted " << count << " " << kind << '\n';
        for (const auto& note : report.notes) std::cout << note << '\n';
    } else {
        check_export_paths(config.world, anvil);
        World world(config, World::Open::existing);
        const auto report = world.export_to(anvil);
        if (report.experiment) std::cout << "Exported built-in pack " << report.experiment->name << '\n';
        std::cout << "Exported " << report.chunks << " chunks, " << report.entities << " entities\n";
        for (const auto& note : report.notes) std::cout << note << '\n';
    }
    return 0;
}
} // namespace
} // namespace circuit::app

int main(int argc, char** argv) {
    try {
        return circuit::app::run(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "circuit-server: " << e.what() << '\n';
        return 1;
    }
}
