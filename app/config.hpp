// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../src/net/resource_pack.hpp"
#include "../src/server/generator_revision.hpp"
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/structure_settings.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/entity/uuid.hpp>
#include <filesystem>
#include <optional>
#include <map>
#include <set>
#include <string>

namespace circuit::app {

struct Config {
    std::string address{"127.0.0.1"}, version{"java-1.21.8"}, motd{"A Circuit server"};
    std::uint16_t port{25565};
    bool enable_query{};
    std::uint16_t query_port{25565};
    bool offline{}, player_rules{}, allow_local_commands{}, hide_online_players{};
    std::uint8_t view{6}, simulation{4}, game_mode{}, difficulty{1};
    std::int32_t players{20}, compression{256}, pause_seconds{60};
    std::size_t connections{256}, waiting_per_address{32}, queued_bytes{16 << 20};
    std::uint32_t login_timeout{30}, keep_alive_timeout{15}, autosave{6000}, sync{20};
    std::uint64_t seed{1};
    enum class SeedSource { implicit, numeric, level };
    SeedSource seed_source{SeedSource::implicit};
    std::int32_t floor_y{-61};
    gameplay::FlatLayers flat_layers{};
    bool flat_type{}, explicit_floor{}, flat_features{};
    std::filesystem::path world{};
    data::PackOptions packs{};
    std::optional<entity::Uuid> entity_namespace{};
    std::map<std::string, std::int32_t> rules{};

    std::string builtin_pack{};
    std::string flat_biome{"minecraft:plains"};
    std::optional<gameplay::VoidPreset> void_preset{};
    bool allow_flight{};
    bool command_blocks{};
    // Hardcore is for new worlds. A saved or imported world keeps its own.
    contracts::HostRules host_rules{};

    // Keep the raw properties independent so the order in the file is immaterial.
    struct ClientPack {
        std::optional<std::string> url, id, sha1, prompt;
        std::optional<bool> required;
        // The releases write some parts of the prompt in other ways.
        [[nodiscard]] std::optional<net::ResourcePackOffer> resolve(std::int32_t protocol = 769) const;
    };
    ClientPack client_pack{};
    [[nodiscard]] std::int32_t protocol() const { return version.ends_with("1.21.4") ? 769 : 772; }
    bool accepts_transfers{};
    bool enforce_secure_profile{true};
    std::optional<bool> whitelist{};
    std::optional<std::int32_t> idle_minutes{};
    bool enforce_whitelist{};
    std::uint8_t op_level{4};
    std::string bug_report_link{};
    bool omit_pristine_columns{};
    bool use_v15{};
    // A creation preset, never a constraint on a saved world's settings.
    bool survival_defaults{};
    bool force_game_mode{};
    // After a fault inside a tick: repair the world and restart, or stop and
    // leave everything as it is.
    bool contain_faults{true};
    // False closes a status request without a reply.
    bool status{true};
    // Packets per second, averaged. Zero sets no limit.
    std::int32_t rate_limit{};
    // Blocks around the world spawn that only operators change.
    std::int32_t spawn_protection{};
    std::int32_t broadcast_range{100};
    // Holds the access lists. Empty keeps them in the world directory.
    std::filesystem::path server_directory{};

    std::string density_preset{};
    // Absent adopts the saved mode. Explicit values must match it.
    std::optional<bool> passive_spawning{};
    std::optional<bool> spawn_monsters{};
    std::optional<bool> spawn_water_ambient{};
    std::optional<bool> bonus_chest{};
    std::optional<bool> generate_structures{};
    std::vector<std::string> structure_sets{};
    bool scalar_structure_set{};
    // The newest generator revision that this program knows, for new worlds
    // and as the limit for saved ones. No property sets it.
    server::GeneratorRevision newest_generator{server::GeneratorRevision::latest};

    void set(std::string_view key, const std::string& value);
    void apply_survival_defaults();
    [[nodiscard]] std::string query_map() const;
    // Settings that a base supplied. A Circuit setting replaces them once.
    std::set<std::string, std::less<>> inherited{};
    [[nodiscard]] bool preset_source(std::string_view name) const;
    [[nodiscard]] const contracts::VersionBundle& bundle() const;
};

[[nodiscard]] bool known_flat_biome(const contracts::VersionBundle& bundle, std::string_view name);
// Values of the text replace those of the base.
Config parse_config(std::string_view text, Config base = {});
Config load_config(const std::filesystem::path& path, Config base = {});

} // namespace circuit::app
