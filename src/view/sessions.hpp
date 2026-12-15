// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "entities.hpp"
#include <circuit/contracts/commands.hpp>
#include <functional>

namespace circuit::view {

// Overworld play sessions owned by the simulation thread. The caller owns
// the command queue, chooses when to advance, and flushes the outbox.
class Sessions {
public:
    struct Config {
        std::int32_t max_players;
        std::uint8_t view_distance, simulation_distance;
        std::uint32_t tracking_distance;
        // Reserve ticket pairs from this ID upwards for the lifetime of this world.
        std::uint32_t first_ticket;
        std::function<contracts::Vec3(const net::Identity&)> spawn;
        std::uint8_t initial_game_mode{}; // 0 survival, 1 creative
        std::size_t soft_limit{std::numeric_limits<std::size_t>::max()};
    };

    struct Player {
        net::ConnId id;
        server::PlayerListEntry profile;
        bool verified;
        std::string locale;
        std::uint8_t view_distance, skin_parts, main_hand;
        contracts::Vec3 position;
        std::uint32_t ticket;
        bool awaiting_position{true};
        bool presence_dirty{true};
    };

    Sessions(const contracts::VersionBundle& bundle, Config config, contracts::CommandQueue& commands);

    // Take exactly one global prefix, including during a freeze. Dispatch
    // decoded gameplay intents synchronously at their place in that prefix.
    // References passed to the callback are valid only during the call.
    // An exception (including command exhaustion) is fatal to the loop:
    // the prefix is detached and earlier events may already be applied.
    using Dispatch = std::function<void(std::uint64_t arrival, const Player&, const server::Intent&)>;
    std::uint64_t take(net::Inbox& inbox, net::Outbox& out, const Dispatch& dispatch);
    [[nodiscard]] const Player* find(net::ConnId id) const;

    // Only pass positions accepted by the movement rules. Raw client
    // movement never moves a player's tickets or camera by itself.
    bool position(net::ConnId id, contracts::Vec3 accepted);
    void prepare_tick(); // immediately before draining commands for a real advance
    void publish(const runtime::Engine& engine, net::Outbox& out) { view_.publish(engine, out); }

private:
    void join(net::ConnId id, net::JoinRequest request, net::Outbox& out);
    void leave(net::ConnId id, net::Outbox& out);
    void packet(net::InboundEvent& event, net::Outbox& out, const Dispatch& dispatch);
    void tickets(const Player& player, contracts::ChunkPos center, bool moving);

    Config config_;
    contracts::CommandQueue& commands_;
    server::Wire wire_;
    EntityView view_;
    std::int32_t dimension_type_;
    std::uint64_t next_ticket_, cutoff_{};
    std::map<std::pair<std::uint16_t, std::uint32_t>, std::uint32_t> latest_;
    std::map<net::ConnId, Player> players_;
    std::map<protocol::Uuid, net::ConnId> online_;
};

} // namespace circuit::view
