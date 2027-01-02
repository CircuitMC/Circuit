// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/net/listener.hpp"
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include "../support/net_fakes.hpp"
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <variant>

namespace {
using namespace circuit;
using test::require;

CIRCUIT_TEST("server listing consent defaults to private at admission and in play") {
    for (const auto protocol : {769, 772}) {
        test::MemoryNetwork network;
        network.ready_clients = false;
        const auto a = network.connect(protocol), b = network.connect(protocol);
        network.admit({a, {}, {}});
        network.admit({b, {}, "en_us", 8, 0, 1, true});
        const auto batch = network.take_batch();
        require(batch.events.size() == 2, "both joins received");
        require(!std::get<net::JoinRequest>(batch.events[0].payload).allow_server_listings, "no consent by default");
        require(std::get<net::JoinRequest>(batch.events[1].payload).allow_server_listings, "explicit consent preserved");
    }
    const server::intent::ClientInformation defaults{0, 1};
    require(!defaults.allow_server_listings, "settings without consent stay private");
    require(defaults.view_distance == 8 && defaults.view_distance == net::JoinRequest{}.view_distance, "initial view distance");
    static_assert(std::is_same_v<decltype(defaults.view_distance), std::int8_t>);
    for (const auto radius : {std::int8_t{-128}, std::int8_t{0}, std::int8_t{127}}) {
        const server::intent::ClientInformation settings{0, 1, true, radius};
        require(settings.allow_server_listings && settings.view_distance == radius, "consent and signed preference preserved");
    }
}

CIRCUIT_TEST("a server listing snapshot keeps its population and selected profiles together") {
    net::ListenerConfig config;
    require(!config.player_listing, "no listing source by default");
    config.online_players = std::make_shared<std::atomic_uint32_t>(4);
    const auto source = std::make_shared<net::PlayerListingSource>();
    config.player_listing = source;
    static_assert(std::is_const_v<decltype(config.player_listing)::element_type>);
    static_assert(std::is_same_v<decltype(config.player_listing->load()), std::shared_ptr<const net::PlayerListing>>);
    require(!config.player_listing->load(), "no snapshot before publication");

    const protocol::Uuid uuid{1, 2};
    const net::PlayerListing mixed{3, {std::nullopt, net::ListedPlayer{uuid, "Ada"}}};
    source->store(std::make_shared<const net::PlayerListing>(mixed));
    const auto first = config.player_listing->load();
    source->store(std::make_shared<const net::PlayerListing>(net::PlayerListing{1, {std::nullopt}}));
    const auto next = config.player_listing->load();
    require(first && first->online == 3 && first->sample.size() == 2 && !first->sample[0], "anonymous entry has no profile");
    const auto& profile = first->sample[1];
    require(profile && profile->uuid == uuid && profile->name == "Ada", "prior snapshot retains the public profile");
    require(next && next->online == 1 && next->sample.size() == 1 && !next->sample[0], "new snapshot is anonymous");
    require(config.online_players->load() == 4, "the admission count is independent of the listing");
}
} // namespace
