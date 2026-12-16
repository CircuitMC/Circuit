// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "loot_compiler.hpp"
#include "recipe_book.hpp"
#include "recipe_compiler.hpp"
#include "registries.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/protocol/components.hpp>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

// What a server takes from the data packs its operator configures: the
// synchronized registries and tags clients receive, the data the rules use,
// and what item components may refer to. Without data packs it is the
// bundle's public tables alone.
namespace circuit::server {

struct ServerData {
    std::optional<data::DataPacks> packs;
    std::vector<RegistryEntries> registries;          // sent by name to clients with the vanilla pack
    std::vector<NumberedTags> tags;                   // sent with them
    std::shared_ptr<const gameplay::GameData> game;   // for the rules; null without data packs
    protocol::ComponentContext components;            // what item components may refer to
    // What the rules took from the loot tables and recipes (the tables and
    // recipes themselves are in `game`), and why they left the rest.
    LootCompilation loot;
    RecipeCompilation recipes;
    // The recipe book and the advancements that unlock its recipes; null
    // without data packs.
    std::shared_ptr<const RecipeBook> recipe_book;
    [[nodiscard]] const std::string& fingerprint() const;

    // Unframed registry packets from a verified, unmodified operator jar.
    // Empty for other configurations. The source and IDs must still match.
    [[nodiscard]] std::span<const protocol::Bytes> registry_packets() const;

private:
    friend std::expected<ServerData, std::string> load_server_data(const contracts::VersionBundle&, const data::PackOptions&);
    struct RegistryPackets {
        std::string jar_sha256;
        std::vector<RegistryEntries> ids;
        std::vector<protocol::Bytes> packets;
    };
    std::optional<RegistryPackets> complete_;
};

// Loads the data packs `vanilla_jar` and `packs` name (none: the public
// tables only) for `bundle`.
std::expected<ServerData, std::string> load_server_data(const contracts::VersionBundle& bundle, const data::PackOptions& options);

// One line per pack, the fingerprint, tag counts per registry, resource
// counts and notes: what `circuit-server --data-report` prints.
std::string describe(const ServerData& data);

} // namespace circuit::server
