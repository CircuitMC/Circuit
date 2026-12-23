// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "listener.hpp"
#include "query.hpp"
#include <pace/net/udp.hpp>

namespace circuit::net {
class QueryServer {
public:
    QueryServer(pace::io_context& io, const pace::tcp::endpoint& game, const ListenerConfig& config);
    void start();
    void stop();

private:
    pace::task<void> receive();
    pace::udp::socket socket_;
    QueryResponder responder_;
    std::shared_ptr<const PlayerListingSource> listing_;
    std::shared_ptr<const std::atomic_uint32_t> online_;
    bool running_{};
};
} // namespace circuit::net
