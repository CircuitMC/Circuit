// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../src/net/resource_pack.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/entity/uuid.hpp>
#include <filesystem>
#include <optional>
#include <map>
#include <string>

namespace circuit::app {

struct Config {
    std::string address{"127.0.0.1"}, version{"java-1.21.8"}, motd{"A Circuit server"};
    std::uint16_t port{25565};
    bool offline{}, player_rules{}, allow_local_commands{}, hide_online_players{};
    std::uint8_t view{6}, simulation{4}, game_mode{}, difficulty{1};
    std::int32_t players{20}, compression{256}, pause_seconds{60};
    std::size_t connections{256}, queued_bytes{16 << 20};
    std::uint32_t login_timeout{30}, keep_alive_timeout{30}, autosave{6000}, sync{20};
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

    // Keep the raw properties independent so the order in the file is immaterial.
    struct ClientPack {
        std::optional<std::string> url, id, sha1, prompt;
        std::optional<bool> required;
        [[nodiscard]] std::optional<net::ResourcePackOffer> resolve() const;
    };
    ClientPack client_pack{};
    bool omit_pristine_columns{};
    bool use_v15{};
    bool force_game_mode{};

    std::string density_preset{};
    // Absent adopts the saved mode. Explicit values must match it.
    std::optional<bool> passive_spawning{};

    void set(std::string_view key, const std::string& value);
    [[nodiscard]] const contracts::VersionBundle& bundle() const;
};

[[nodiscard]] bool known_flat_biome(const contracts::VersionBundle& bundle, std::string_view name);
Config parse_config(std::string_view text);
Config load_config(const std::filesystem::path& path);

} // namespace circuit::app
