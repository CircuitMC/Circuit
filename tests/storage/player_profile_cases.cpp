// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/storage/world_directory.hpp>
#include <limits>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
constexpr circuit::entity::Uuid space{71, 266};

storage::Checkpoint arrivals(const char* game) {
    storage::Checkpoint c{game, std::string(portal_rules), 127, {}, {}};
    c.state.entity_namespace = space;
    c.state.next_entity_id = 1;
    for (const auto dim : circuit::contracts::level_order) {
        auto& level = c.state.level(dim);
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded, 34, 34});
        auto& p = c.state.players.emplace_back();
        p.player = {12, 8 + static_cast<std::uint64_t>(dim)};
        auto& a = p.avatar.emplace();
        a.dimension = dim;
        a.position = {.5, 60., .5};
    }
    canonicalize(c.state);
    return c;
}

CIRCUIT_TEST("statistics marker 167 keeps sparse cold players in checkpoint and split recovery") {
    using enum circuit::contracts::StatisticKind;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = game == std::string_view("java-1.21.4") ? 769 : 772;
        auto c = arrivals(game);
        const auto legacy = storage::encode_checkpoint(c);
        const auto old_digest = digest(c.state);
        auto& p = c.state.players[1];
        auto& s = p.statistics;
        require(s.set(protocol, crafted, "minecraft:air", 0) &&
                s.set(protocol, used, "minecraft:trident", -1) &&
                s.set(protocol, killed, "minecraft:cow", INT32_MAX) &&
                s.set(protocol, custom, "minecraft:jump", 13), "four categories");
        require(old_digest != digest(c.state), "statistics participate in the world digest");
        p.profile.score = 7;
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{167} && bytes.at(15) == std::byte{164} &&
                storage::decode_checkpoint(bytes) == c, "profile and statistics have independent wrappers");
        MemoryFilesystem fs;
        const Path path = "/statistics";
        {
            storage::WorldDirectory writer(fs, path, game, c.rules_id, space);
            writer.checkpoint_columns(c).value();
        }
        storage::WorldDirectory reader(fs, path, game, c.rules_id, space);
        require(reader.recover().value().value().checkpoint == c, "nonresident players retain statistics");
        require(s.set(protocol, mined, "minecraft:trident", 1) && !storage::detail::saving_format(c),
                "the block category cannot use an item-only key");
        s = {};
        p.profile = {};
        require(legacy == storage::encode_checkpoint(c) && old_digest == digest(c.state), "old bytes without records");
    }
}

CIRCUIT_TEST("player profile marker 164 is sparse and independent of the knowledge and travel formats") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = arrivals(game);
        const auto legacy = storage::encode_checkpoint(c);
        const auto old_digest = digest(c.state);
        auto& first = c.state.players[0];
        auto& profile = c.state.players[1].profile;
        profile.score = -20;
        profile.flying = true;
        profile.warning_ticks = 145;
        profile.warning_cooldown = 39;
        profile.warning_level = 1;
        profile.entered_nether = Vec3{8.5, -60., 2.5};
        profile.set_arrival({{.01, -.0784000015258789, .25}, 93, 5, 0});
        profile.contact = {{13, 1}, {73, 9}, 6, 94};
        const auto only = storage::encode_checkpoint(c);
        require(only.at(11) == std::byte{164} && only.at(15) != std::byte{163} &&
                storage::decode_checkpoint(only) == c && digest(c.state) != old_digest,
                "a disconnected middle record has an independent profile");
        auto other = c;
        const auto saved = digest(other.state);
        auto& copy = other.state.players[1].profile;
        copy.set_arrival(*profile.arrival());
        require(other == c && digest(other.state) == saved, "immutable entry data compare by value");
        copy.enter();
        require(!copy.arrival() && profile.arrival() && digest(other.state) != saved, "first entry detaches one player");
        copy.score = std::numeric_limits<std::int32_t>::max();
        copy.add_score(1);
        require(copy.score == std::numeric_limits<std::int32_t>::min(), "score uses signed Java wraparound");
        KnowledgeData book;
        book.recipes["minecraft:oak_planks"] = true;
        first.knowledge = Knowledge::make(book).value();
        c.state.players.back().avatar->vertical_motion = -1.5;
        const auto combined = storage::encode_checkpoint(c);
        require(combined.at(11) == std::byte{164} && combined.at(15) == std::byte{163} &&
                storage::decode_checkpoint(combined) == c, "knowledge precedes profile in each player record");
        for (bool columns : {false, true}) {
            MemoryFilesystem fs;
            const Path path = "/profiles";
            {
                storage::WorldDirectory writer(fs, path, game, c.rules_id, space);
                if (columns) writer.checkpoint_columns(c).value();
                else writer.checkpoint(c).value();
            }
            storage::WorldDirectory reader(fs, path, game, c.rules_id, space);
            require(reader.recover().value().value().checkpoint == c, "recover cold profiles without creating presences");
        }
        profile = {};
        first.knowledge = {};
        c.state.players.back().avatar->vertical_motion = 0;
        require(storage::encode_checkpoint(c) == legacy && digest(c.state) == old_digest, "no empty wrapper");
    }
}

CIRCUIT_TEST("player profile refuses foreign owners and invalid flight, clock, dimension and memory state") {
    auto c = arrivals("java-1.21.8");
    auto& inv = c.state.players.front();
    auto& p = inv.profile;
    const auto refused = [&](std::string_view why) {
        require(!storage::detail::saving_format(c), why);
        p = {};
    };
    p.warning_level = 5;
    refused("warning level outside the profile");
    p.warning_cooldown = -1;
    refused("negative cooldown");
    p.entered_nether = Vec3{0, 0, 0};
    refused("overworld has no pending Nether origin");
    p.set_arrival({{0., std::numeric_limits<double>::infinity(), 0.}});
    refused("nonfinite entry velocity");
    p.set_arrival({{0., 0., 0.}, 0, 0, 1});
    refused("live profile with death time");
    inv.avatar->game_mode = 0;
    p.flying = true;
    refused("creative flight cannot apply to survival");
    p.contact.credit = 2;
    refused("player credit without a player");
    p.contact.elapsed = 2;
    refused("attacker clock without an attacker");
    p.contact = {{1, 5}, {1, 5}, 5, 101};
    refused("expired player credit");
    c.bundle_id = "java-1.21.4";
    p.contact = {{1, 5}, {1, 5}, 5, 95};
    require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
            "a 769 native restart retains the short-lived attacker even without an Anvil field");
    p.contact.elapsed = 101;
    refused("attacker reference past the final visible turn");
    c.rules_id = player_rules;
    p.score = 7;
    refused("older rules cannot write a profile");
    c.rules_id = portal_rules;
    inv.avatar.reset();
    p.score = 7;
    refused("profile without an avatar");
}
} // namespace
