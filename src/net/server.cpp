// SPDX-License-Identifier: AGPL-3.0-only
#include "server.hpp"
#include "query_server.hpp"
#include <cerrno>
#include <csignal>
#include <exception>
#include <limits>
#include <map>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace circuit::net {
namespace {
std::atomic_flag signal_owner{};
std::atomic<bool> interrupted{};
static_assert(std::atomic<bool>::is_always_lock_free);

void interrupt(int) noexcept {
    interrupted.store(true, std::memory_order_relaxed);
}

// Each producer still orders its own connection queues at flush. A packet
// can be framed by any one of the configured listeners.
class Routes final : public Outbox {
public:
    void add(const Listener& listener) { routes_.emplace(listener.reactor(), listener.outbox()); }

    Frame share(std::span<const std::byte> packet) override { return routes_.begin()->second->share(packet); }
    void send(ConnId to, std::span<const std::byte> packet) override {
        if (auto* out = lookup(to)) out->send(to, packet);
    }
    void send(ConnId to, const Frame& frames) override {
        if (auto* out = lookup(to)) out->send(to, frames);
    }
    void send(std::span<const ConnId> recipients, const Frame& frames) override {
        for (const auto to : recipients) send(to, frames);
    }
    void kick(ConnId to, std::string_view reason) override {
        if (auto* out = lookup(to)) out->kick(to, reason);
    }
    void flush() override {
        for (auto& [_, out] : routes_) out->flush();
    }

private:
    Outbox* lookup(ConnId id) const {
        const auto it = routes_.find(id.reactor);
        return it == routes_.end() ? nullptr : it->second.get();
    }
    std::map<std::uint16_t, std::unique_ptr<Outbox>> routes_;
};
} // namespace

struct Server::Signals {
    Signals() {
        if (signal_owner.test_and_set()) throw std::logic_error("stop signals already owned");
        interrupted.store(false);
        struct sigaction action{};
        sigemptyset(&action.sa_mask);
        action.sa_handler = interrupt;
        action.sa_flags = SA_RESTART;
        if (sigaction(SIGINT, &action, &old_int) < 0) {
            const int code = errno;
            signal_owner.clear();
            throw std::system_error(code, std::generic_category(), "install SIGINT");
        }
        if (sigaction(SIGTERM, &action, &old_term) < 0) {
            const int code = errno;
            sigaction(SIGINT, &old_int, nullptr);
            signal_owner.clear();
            throw std::system_error(code, std::generic_category(), "install SIGTERM");
        }
    }
    ~Signals() {
        sigaction(SIGTERM, &old_term, nullptr);
        sigaction(SIGINT, &old_int, nullptr);
        signal_owner.clear();
    }

    struct sigaction old_int{}, old_term{};
};

struct Server::Worker {
    Worker(pace::tcp::endpoint endpoint, BoundedInbox& inbox, const ListenerConfig& config)
        : listener(io, std::move(endpoint), inbox, config) {
        if (config.query_port) query = std::make_unique<QueryServer>(io, listener.local_endpoint(), config);
    }

    pace::task<void> shutdown() {
        if (query) query->stop();
        co_await listener.shutdown();
        io.stop();
    }

    pace::io_context io;
    Listener listener;
    std::unique_ptr<QueryServer> query;
    std::thread thread;
    std::exception_ptr failure;
};

Server::Server(std::vector<pace::tcp::endpoint> endpoints, BoundedInbox& inbox, const ListenerConfig& config,
               bool handle_signals) {
    if (endpoints.empty() || endpoints.size() - 1 + config.reactor.value_or(0) > std::numeric_limits<std::uint16_t>::max())
        throw std::invalid_argument("invalid listener range");
    if (handle_signals) signals_ = std::make_unique<Signals>();
    for (auto& endpoint : endpoints) {
        auto local = config;
        if (config.reactor) local.reactor = static_cast<std::uint16_t>(*config.reactor + workers_.size());
        auto worker = std::make_unique<Worker>(std::move(endpoint), inbox, local);
        endpoints_.push_back(worker->listener.local_endpoint());
        workers_.push_back(std::move(worker));
    }
}

Server::~Server() {
    // Explicit stop reports errors. A destructor still joins during unwinding.
    try { stop(); } catch (...) {}
}

std::unique_ptr<Outbox> Server::outbox() const {
    auto routes = std::make_unique<Routes>();
    for (const auto& worker : workers_) routes->add(worker->listener);
    return routes;
}

bool Server::stop_requested() const {
    return stopped_ || failed_.load() || (signals_ && interrupted.load());
}

void Server::start() {
    if (started_ || stop_requested()) return;
    started_ = true;
    try {
        for (auto& worker : workers_) {
            worker->thread = std::thread([this, w = worker.get()] {
                try {
                    w->listener.start();
                    if (w->query) w->query->start();
                    w->io.run();
                } catch (...) {
                    w->failure = std::current_exception();
                    failed_.store(true);
                }
            });
        }
    } catch (...) {
        stop();
        throw;
    }
}

void Server::stop() {
    if (stopped_) return;
    stopped_ = true;
    std::exception_ptr failure;
    // Start every drain before waiting for any one of them.
    for (auto& worker : workers_) {
        if (!worker->thread.joinable() || worker->io.stopped()) continue;
        try {
            worker->io.spawn(worker->shutdown());
        } catch (...) {
            failure = std::current_exception();
            worker->io.stop();
        }
    }
    for (auto& worker : workers_) {
        if (worker->thread.joinable()) worker->thread.join();
        worker->listener.stop();
        if (worker->failure && !failure) failure = worker->failure;
    }
    signals_.reset();
    if (failure) std::rethrow_exception(failure);
}

} // namespace circuit::net
