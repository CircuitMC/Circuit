// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "inbox.hpp"
#include "listener.hpp"
#include <vector>

namespace circuit::net {

// One simulation-thread owner. Construction binds every endpoint before
// start() launches one PACE thread per listener. All use the same protocol
// and compression, so an immutable frame may cross reactor boundaries.
// The inbox must outlive the server. An explicit reactor is the first ID
// in a consecutive range. Quotas apply separately to each listener.
class Server {
public:
    Server(std::vector<pace::tcp::endpoint> endpoints, BoundedInbox& inbox, const ListenerConfig& config,
           bool handle_signals = false);
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    const std::vector<pace::tcp::endpoint>& endpoints() const { return endpoints_; }
    std::unique_ptr<Outbox> outbox() const;
    std::size_t accept_retries(std::size_t endpoint_index) const;
    void start();
    // Poll on each service turn, even during a freeze. Signal handling is
    // process-wide and opt-in. Only one server may own SIGINT/SIGTERM.
    bool stop_requested() const;
    // Final and idempotent. Joins all reactors before reporting a worker
    // failure. The caller can then take the final leaves from the inbox.
    void stop();

private:
    struct Worker;
    struct Signals;
    std::unique_ptr<Signals> signals_;
    std::vector<pace::tcp::endpoint> endpoints_;
    std::vector<std::unique_ptr<Worker>> workers_;
    bool started_{}, stopped_{};
    std::atomic<bool> failed_{};
};

} // namespace circuit::net
