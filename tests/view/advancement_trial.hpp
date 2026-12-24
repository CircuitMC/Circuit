// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// Advancements of one criterion as probes: which fired is read from the
// player's own record. Named after what they ask.
#include "avatar_fixture.hpp"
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

struct Trial {
    std::unique_ptr<Host> h;
    int teleports{1}, clicks{};

    // With a state, its player goes on where the earlier trial left them.
    static std::optional<Trial> open(const char* version, const Probes& probes, const WorldDump* state = nullptr) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) return {};
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {probes.root}}).value());
        Trial t{std::make_unique<Host>(version, portal_rules, state, 0, true, data, false, 2, true)};
        t.h->join();
        t.ticks(3);
        return t;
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
