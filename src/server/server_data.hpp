// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "functions.hpp"
#include "loot_compiler.hpp"
#include "recipe_book.hpp"
#include "recipe_compiler.hpp"
#include "registries.hpp"
#include "registry_projection.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/protocol/components.hpp>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What a server takes from the data packs its operator configures: the
// synchronized registries and tags clients receive, the data the rules use,
// and what item components may refer to. Without data packs it is the
// bundle's public tables alone.
namespace circuit::server {

namespace dialog { struct Pack; }

struct ServerData {
    std::shared_ptr<const dialog::Pack> dialogs;
    std::optional<data::DataPacks> packs;
    std::vector<RegistryEntries> registries;          // sent by name to clients with the vanilla pack
    std::vector<NumberedTags> tags;                   // sent with them
    // With external packs on the verified jar: what both kinds of clients
    // are sent of those registries. Otherwise null.
    std::shared_ptr<const PackRegistries> pack_registries;
    std::shared_ptr<const gameplay::GameData> game;   // for the rules; null without data packs
    protocol::ComponentContext components;            // what item components may refer to
    // What the rules took from the loot tables and recipes (the tables and
    // recipes themselves are in `game`), and why they left the rest.
    LootCompilation loot;
    RecipeCompilation recipes;
    // The recipe book and the advancements that unlock its recipes; null
    // without data packs.
    std::shared_ptr<const RecipeBook> recipe_book;
    Functions functions; // validated external pack functions, invoked only through local commands
    [[nodiscard]] const std::string& fingerprint() const;

    // Empty on the default path. The pack fingerprint identifies the whole
    // selected stack, including an experiment with no JSON resources.
    [[nodiscard]] std::string_view experiment() const noexcept;
    [[nodiscard]] std::optional<std::int32_t> experiment_protocol() const noexcept;

    // Unframed registry packets from a verified, unmodified operator jar.
    // Empty for other configurations. The source and IDs must still match.
    [[nodiscard]] std::span<const protocol::Bytes> registry_packets() const;

private:
    friend std::expected<ServerData, std::string> load_server_data(const contracts::VersionBundle&, const data::PackOptions&);
    friend std::expected<ServerData, std::string> load_experimental_server_data(
        const contracts::VersionBundle&, const data::PackOptions&, std::string_view);
    struct Experiment {
        std::int32_t protocol;
        std::string name;
        std::vector<std::string> sha256; // of each selected pack in order
        std::vector<NumberedTags> tags;
    };
    struct RegistryPackets {
        std::string jar_sha256;
        std::vector<RegistryEntries> ids;
        std::vector<protocol::Bytes> packets;
        std::optional<Experiment> experiment;
    };
    std::optional<RegistryPackets> complete_;
};

// The point of interest types of a protocol in registry order.
[[nodiscard]] std::span<const std::string_view> point_of_interest_names(std::int32_t protocol) noexcept;

// Loads the data packs `vanilla_jar` and `packs` name (none: the public
// tables only) for `bundle`.
std::expected<ServerData, std::string> load_server_data(const contracts::VersionBundle& bundle, const data::PackOptions& options);

// Prepare matching gameplay data and client configuration from the
// operator jar, its selected experiments (`data::split_experiments`) and
// any external packs on top.
std::expected<ServerData, std::string> load_experimental_server_data(
    const contracts::VersionBundle& bundle, const data::PackOptions& options, std::string_view experiment);

// One line per pack, the fingerprint, tag counts per registry, resource
// counts and notes: what `circuit-server --data-report` prints.
std::string describe(const ServerData& data);

} // namespace circuit::server
