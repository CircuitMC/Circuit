// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// Two engines with a data pack and command functions, compared in every tick.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/block_interpreter.hpp"
#include "../../src/server/entity_data.hpp"
#include "../../src/server/command_data.hpp"
#include "../../src/server/editor_data.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/storage_edit.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/gameplay/function_schedule.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <ranges>


namespace circuit::test::machine {
namespace fs = std::filesystem;
namespace rt = circuit::runtime;
namespace host = circuit::server;
inline constexpr auto versions = std::array{"java-1.21.4", "java-1.21.8"};
inline constexpr PlayerKey alice{62, 11};

struct Pack {
    fs::path root;
    Pack() {
        auto path = (fs::temp_directory_path() / "circuit-budget-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "a directory for the pack");
        root = path;
        write("pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})");
    }
    ~Pack() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    void write(const fs::path& file, std::string_view text) const {
        fs::create_directories((root / file).parent_path());
        std::ofstream(root / file, std::ios::binary) << text;
    }
    void add(std::string_view name, std::string_view body) const {
        write(std::format("data/p/function/{}.mcfunction", name), body);
    }
};

inline std::string repeat(std::size_t n, std::string_view line) {
    std::string out;
    while (n--) (out += line) += '\n';
    return out;
}

struct Machine {
    const VersionBundle& bundle;
    host::ServerData data;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    double spent{}; // milliseconds of the last tick

    Machine(std::string_view id, const Pack& pack)
        : bundle(**BundleRegistry::select_for_replay(id, portal_rules)),
          data(host::load_server_data(bundle, {{}, {pack.root}}).value()) {
        options.block_interpreter = host::command_interpreter(data);
        options.data = data.game;
        options.load_entity = host::entity_loader(data);
        options.store_number = host::storage_edit::assign;
        if (data.packs) options.templates = host::template_host(bundle, &*data.packs, data.components, data.game);
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{27, 51};
        initial.next_entity_id = 1;
        restore(initial);
        step({ticket(12, {}, 1), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}, SetCommandBlocks{true},
              PlayerPresence{alice, {8.5, 64., 8.5}}});
        step();
    }
    static CommandBody order(WorldOperation op) {
        StoredPlacement body;
        body.return_only = true;
        body.operation = std::move(op);
        return body;
    }
    void restore(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 0, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 0, options, &state);
    }
    WorldDump step(std::vector<CommandBody> input = {}, DimensionId level = DimensionId::overworld) {
        auto commands = admit(std::move(input));
        for (auto& command : commands) command.dimension = level;
        const auto from = std::chrono::steady_clock::now();
        strict->advance(commands);
        spent = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
        oracle->advance(commands);
        auto state = strict->dump();
        require(state == oracle->dump() && strict->trace() == oracle->trace() && strict->block_effects() == oracle->block_effects() &&
                strict->events() == oracle->events(), "both engines agree");
        const auto* raids = strict->raids();
        const auto* expected = oracle->raids();
        require(raids && expected && *raids == *expected && *raids == state.raids &&
                strict->scheduled_functions() == oracle->scheduled_functions() &&
                strict->sequence_names() == oracle->sequence_names(), "both engines tell clients the same");
        return state;
    }
    static std::vector<std::byte> image(const WorldDump& state, std::string_view id) {
        return circuit::storage::encode_checkpoint({std::string(id), std::string(portal_rules), 0, state, {}});
    }
    // Saves the world, opens the file and compares both worlds as they run on.
    void kept(std::string_view label, int ticks = 3) {
        try {
            const auto state = strict->dump();
            const auto bytes = image(state, bundle.id);
            const auto back = circuit::storage::decode_checkpoint(bytes);
            require(back.has_value(), back ? "" : back.error());
            require(back->state == state && image(back->state, bundle.id) == bytes, "the file holds the same world");
            const auto opened = rt::strict_engine_factory()(bundle, 0, options, &back->state);
            for (int i = 0; i < ticks; ++i) {
                const auto next = step();
                opened->advance({});
                require(circuit::storage::sha256_hex(image(opened->dump(), bundle.id)) == circuit::storage::sha256_hex(image(next, bundle.id)),
                        std::format("equal hashes after {} ticks", i + 1));
            }
        } catch (const std::exception& error) {
            require(false, std::format("{}: {}: {}", bundle.id, label, error.what()));
        }
    }
    CommandBody run(std::string_view text) const { return order(RunCommand{std::string(text), alice}); }
};
} // namespace circuit::test::machine
