// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// Advancements of one criterion as probes: which fired is read from the
// player's own record. Named after what they ask.
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include <filesystem>
#include <fstream>
#include <map>

namespace circuit::test::avatar {

struct Probes {
    std::filesystem::path root;
    explicit Probes(const std::map<std::string, std::pair<std::string, std::string>>& probes) {
        auto path = (std::filesystem::temp_directory_path() / "circuit-triggers-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "temporary pack");
        root = path;
        std::ofstream(root / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"x"}})";
        const auto folder = root / "data" / "probe" / "advancement";
        std::filesystem::create_directories(folder);
        for (const auto& [name, probe] : probes)
            std::ofstream(folder / (name + ".json")) << R"({"criteria":{"c":{"trigger":"minecraft:)" << probe.first
                                                     << R"(","conditions":)" << probe.second << "}}}";
    }
    ~Probes() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};

// A host whose player may use every command. Without the menu it takes none
// of the commands that arrived after the first ones.
inline std::unique_ptr<Host> full_host(const char* version, std::shared_ptr<const server::ServerData> data, const WorldDump* state = nullptr) {
    view::ExtraCommands all;
    all.effects = all.spawnpoint = all.recipes = all.spectate = all.attributes = all.items = all.clear = true;
    all.default_mode = all.give = all.block_source = all.block_target = all.data = all.player_data = true;
    all.storage = all.entity_data = all.advancements = all.loot = all.locate = all.teams = all.criteria = true;
    all.operations = true;
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    return std::make_unique<Host>(version, portal_rules, state, 0, true, std::move(data), false, 2, true,
                                  runtime::server_engine_factory(), std::numeric_limits<std::size_t>::max(),
                                  view::ChunkProjection::current, view::operator_menu(bundle, 2, true, true, all).help);
}

struct Trial {
    std::unique_ptr<Host> h;
    int teleports{1}, clicks{};

    // With a state, its player goes on where the earlier trial left them.
    static std::optional<Trial> open(const char* version, const Probes& probes, const WorldDump* state = nullptr) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) return {};
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {probes.root}}).value());
        Trial t{full_host(version, data, state)};
        t.h->join();
        t.ticks(3);
        return t;
    }
    // The text of what the server said since this was last asked.
    std::string said() {
        std::string out;
        for (const auto& frame : h->selected({h->packet("system_chat")}))
            for (const auto byte : frame)
                if (const auto c = static_cast<char>(byte); c >= ' ' && c < 127) out += c;
        return out;
    }
    void ticks(int n) { while (n-- > 0) h->tick(); }
    void run(std::string_view command) {
        h->command(command);
        h->tick();
    }
    void teleport(std::string_view command) {
        run(command);
        h->confirm(++teleports);
        h->tick();
    }
    // Confirms every place that the server has set since this was last called,
    void arrive() {
        for (const auto& frame : h->selected(h->id, places, {h->packet("player_position")})) {
            protocol::Reader in(frame);
            (void)in.varint();
            h->confirm(in.varint().value());
        }
        h->calm(0); // and that the player is still there
        h->tick();
    }
    std::size_t places{};
    void move(double x, double y, double z, bool ground) {
        h->input(h->play("move_player_pos_rot").f64(x).f64(y).f64(z).f32(0).f32(0).u8(ground).take());
        h->tick();
    }
    // Forgets what fired, so that the next step stands alone.
    void clear() { run("advancement revoke @s everything"); }
    void use(int x, int y, int z, int face = 1, float height = 1.f) {
        h->input(h->play("use_item_on").varint(0).position({x, y, z}).varint(face).f32(.5f).f32(height).f32(.5f)
                     .boolean(false).boolean(false).varint(++clicks).take());
        ticks(2);
    }
    void sneak(bool held) {
        if (h->bundle.protocol < 770) h->input(h->play("player_command").varint(1).varint(held ? 0 : 1).varint(0).take());
        else h->input(h->play("player_input").u8(held ? 0x20 : 0).take());
        h->tick();
    }
    bool has(const std::string& name) const {
        return h->engine->player(player)->knowledge.data().advancements.contains("probe:" + name);
    }
};

} // namespace circuit::test::avatar
