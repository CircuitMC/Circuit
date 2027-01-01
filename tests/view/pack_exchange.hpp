// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_exchange.hpp"
#include "../../src/server/pack_reload.hpp"
#include "../../src/server/world_generator.hpp"
#include <circuit/auth/json.hpp>
#include <filesystem>

namespace circuit::test::exchange {
namespace fs = std::filesystem;

// A copy of the probe's pack directory. Only commands of the server may
// choose the active packs. File edits alone do not change the loaded data.
struct PackExchange {
    fs::path root;
    data::PackOptions options;
    std::shared_ptr<const server::ServerData> active;
    Server* host{};

    PackExchange() {
        auto name = (fs::temp_directory_path() / "circuit-exchange-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "temporary packs");
        root = name;
    }
    ~PackExchange() {
        std::error_code error;
        fs::remove_all(root, error);
    }

    void edit(std::string_view line) const {
        const auto space = line.find(' ');
        const auto target = line.substr(0, space);
        const auto slash = target.find('/');
        require(space != line.npos && slash && slash != target.npos && !target.contains("..") &&
                !target.contains("//"), "invalid pack target");
        const std::string pack(target.substr(0, slash));
        const auto path = target.substr(slash + 1);
        auto file = root / pack;
        if (const auto colon = path.find(':'); colon != path.npos) {
            const auto kind = path.substr(0, colon);
            const auto folder = kind == "function_tag" ? "tags/function" : kind == "block_tag" ? "tags/block" : kind;
            const auto rest = path.substr(colon + 1);
            const auto sep = rest.find('/');
            require(sep && sep != rest.npos, "missing pack namespace");
            file /= "data";
            file /= rest.substr(0, sep);
            file /= folder;
            file /= rest.substr(sep + 1);
        } else if (!path.empty()) file /= path;
        std::string content(line.substr(space + 1));
        const auto value = auth::Json::parse(content).value();
        if (value.kind() == auth::Json::Kind::null) {
            require(fs::remove_all(file) > 0, "missing file to remove");
            return;
        }
        if (value.kind() == auth::Json::Kind::string) content = value.as_string();
        else if (path == "pack.mcmeta") {
            const auto* format = value.find("pack_format");
            content = std::format(R"({{"pack":{{"pack_format":{},"description":"{}"}}}})",
                                  format ? int(format->as_number()) : host->bundle.schema.data_pack_format, pack);
        }
        fs::create_directories(file.parent_path());
        require(bool(std::ofstream(file) << content), "write changed pack");
    }

    // Read synchronously in this test. Publish at the server's normal
    // between-ticks boundary, including re-binding the players and #load.
    void configure(view::Sessions::Config& config) {
        options.folder = root;
        config.find_packs = [this] { return server::PackFolder(host->bundle, options).list(); };
        config.create_pack = [this](const auto& name, const auto& meta) { return server::create_pack(options, name, meta); };
        config.reload = [this](const server::PackList& names) {
            std::promise<view::Sessions::ApplyPacks> ready;
            ready.set_value([this, names](auto, const auto& prepare) -> storage::Status {
                const auto selected = server::select_readable(host->bundle, options, names);
                require(selected.has_value(), "pack selection");
                const auto& bundle = host->bundle;
                auto next = server::reload_data(bundle, *selected, *active);
                if (!next) return std::unexpected(next.error());
                auto rules = host->options;
                rules.data = (*next)->game;
                rules.templates = server::template_host(bundle, &*(*next)->packs, (*next)->components, rules.data);
                rules.block_interpreter = server::command_interpreter(**next);
                rules.load_entity = server::entity_loader(**next);
                if (rules.generator) rules.generator = server::world_generator(bundle, *(*next)->packs, {}, 0);
                auto state = host->engine->dump();
                if (auto ok = server::rebind_packs(state, *active, **next); !ok) return ok;
                auto engine = runtime::server_engine_factory()(bundle, 0, rules, &state);
                if (auto ok = prepare(*next); !ok) return ok;
                host->engine = std::move(engine);
                host->options = std::move(rules);
                active = std::move(*next);
                return {};
            });
            return ready.get_future();
        };
    }
};
} // namespace circuit::test::exchange
