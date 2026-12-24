// SPDX-License-Identifier: AGPL-3.0-only
#include "query_server.hpp"
#include <system_error>

namespace circuit::net {

QueryServer::QueryServer(pace::io_context& io, const pace::tcp::endpoint& game, const ListenerConfig& config)
    : socket_(io, pace::udp::endpoint{game.address, config.query_port.value(), game.family, game.scope_id}),
      responder_({config.motd, config.version.starts_with("java-") ? config.version.substr(5) : config.version,
                  config.query_map, game.address, game.port, config.max_players}),
      listing_(config.player_listing), online_(config.online_players) {}

void QueryServer::start() {
    running_ = true;
    socket_.context().spawn(receive());
}

void QueryServer::stop() {
    running_ = false;
    socket_.close();
}

pace::task<void> QueryServer::receive() {
    using namespace std::chrono_literals;
    auto& io = socket_.context();
    std::array<std::byte, 15> bytes{};
    for (unsigned i = 0; i < 32 && running_; ++i) {
        bool retry{};
        try {
            const auto packet = co_await socket_.receive_from(bytes);
            if (!running_) co_return;
            if (packet.truncated) continue;
            auto current = listing_ ? listing_->load() : nullptr;
            PlayerListing fallback;
            if (!current && online_) fallback.online = online_->load();
            auto response = responder_.reply(std::chrono::steady_clock::now(),
                {packet.sender.address, packet.sender.port}, std::span(bytes).first(packet.size),
                current ? *current : fallback);
            if (!response.empty()) co_await socket_.send_to(response, packet.sender);
        } catch (const std::system_error&) {
            if (!running_ || io.stopped()) co_return;
            retry = true;
        }
        if (retry) co_await io.sleep_for(10ms);
    }
    if (running_ && !io.stopped()) io.spawn(receive());
}
} // namespace circuit::net
