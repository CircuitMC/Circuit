// SPDX-License-Identifier: AGPL-3.0-only
#include "session.hpp"
#include "session_response.hpp"
#include <pace/runtime/operation.hpp>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <format>
#include <mutex>
#include <netdb.h>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace circuit::net {
namespace {
using Addresses = std::vector<std::string>;
using session::Result;
constexpr auto unavailable = std::unexpected(auth::error::unavailable);

struct Service {
    explicit Service(SessionOptions config)
        : options(std::move(config)) {
        if (options.trust_pem.empty()) tls.trust = pace::crypto::trust_store::system_default();
        else pace::tls::load_verify_pem(tls, options.trust_pem);
    }

    const SessionOptions options;
    pace::tls::config tls;
    std::atomic_size_t pending{};
};

struct Permit {
    explicit Permit(Service& service) : pending(service.pending), previous(pending.fetch_add(1)) {}
    ~Permit() { --pending; }
    Permit(const Permit&) = delete;

    std::atomic_size_t& pending;
    const std::size_t previous;
};

constexpr std::size_t max_addresses = 16;

Addresses lookup(const std::string& host) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* raw{};
    if (getaddrinfo(host.c_str(), nullptr, &hints, &raw)) return {};
    std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> result(raw, freeaddrinfo);
    Addresses addresses;
    for (auto* entry = result.get(); entry && addresses.size() < max_addresses; entry = entry->ai_next) {
        std::array<char, NI_MAXHOST> text{};
        if (!getnameinfo(entry->ai_addr, entry->ai_addrlen, text.data(), text.size(), nullptr, 0, NI_NUMERICHOST))
            addresses.emplace_back(text.data());
    }
    return addresses;
}

pace::task<void> wait_for_lookup() {
    co_await pace::this_context().sleep_for(std::chrono::steady_clock::duration::max());
}

// The pinned PACE package has TLS but no DNS module. The process owns
// one resolver thread so releasing the last verifier on a reactor never
// waits for libc. Only process shutdown joins a running system lookup.
class Resolver {
    struct Query {
        explicit Query(std::string name) : host(std::move(name)) {}
        const std::string host;
        Addresses addresses;
        pace::cancellation_source ready;
    };

public:
    pace::task<Addresses> resolve(const std::string& host) {
        auto query = submit(host);
        if (!query) co_return Addresses{};
        // Each waiter links its own deadline. Cancelling one waiter cannot
        // interrupt another or start another copy of the same system query.
        const auto ready = query->ready.token();
        try {
            co_await pace::with_cancellation(ready, wait_for_lookup());
        } catch (const std::system_error& error) {
            if (error.code() != std::errc::operation_canceled || !ready.cancelled()) throw;
        }
        (co_await pace::this_task::cancellation()).throw_if_cancelled();
        std::lock_guard lock(mutex_);
        co_return query->addresses;
    }

private:
    std::shared_ptr<Query> submit(const std::string& host) {
        std::lock_guard lock(mutex_);
        for (const auto& job : jobs_) if (job->host == host) return job;
        if (jobs_.size() >= 16) return {};
        auto job = std::make_shared<Query>(host);
        jobs_.push_back(job);
        work_.notify_one();
        return job;
    }

    void run(std::stop_token stop) {
        std::unique_lock lock(mutex_);
        while (!stop.stop_requested() && work_.wait(lock, stop, [this] { return !jobs_.empty(); })) {
            if (jobs_.front().use_count() == 1) {
                // No login is waiting for this queued job anymore.
                jobs_.pop_front();
                continue;
            }
            auto job = jobs_.front();
            lock.unlock();
            auto addresses = lookup(job->host);
            lock.lock();
            job->addresses = std::move(addresses);
            jobs_.pop_front();
            lock.unlock();
            job->ready.request_cancellation();
            lock.lock();
        }
    }

    std::mutex mutex_;
    std::condition_variable_any work_;
    std::deque<std::shared_ptr<Query>> jobs_;
    std::jthread worker_{[this](std::stop_token stop) { run(stop); }};
};

pace::task<session::Body> get_json(const Service& service, std::string_view path) {
    const auto& config = service.options;
    Addresses addresses;
    if (config.resolve) addresses = co_await config.resolve(config.host);
    else {
        static Resolver resolver;
        addresses = co_await resolver.resolve(config.host);
    }

    const auto token = co_await pace::this_task::cancellation();
    auto& io = pace::this_context();
    const auto authority = config.port == 443 ? config.host : std::format("{}:{}", config.host, config.port);
    const auto get = std::format("GET {} HTTP/1.1\r\n"
                                 "Host: {}\r\nUser-Agent: Circuit\r\nAccept: application/json\r\nConnection: close\r\n\r\n",
                                 path, authority);
    for (std::size_t i = 0; i < addresses.size() && i < max_addresses; ++i) {
        token.throw_if_cancelled();
        if (i) co_await io.yield();
        pace::tcp::endpoint endpoint{addresses[i], config.port};
        std::optional<pace::tcp::stream> socket;
        try {
            socket.emplace(co_await pace::tcp::connect(endpoint));
        } catch (const std::system_error&) {
            continue;
        } catch (const std::invalid_argument&) {
            // Skip a resolver entry the numeric endpoint parser cannot use.
            continue;
        }
        pace::tls::stream stream(std::move(*socket), service.tls, pace::tls::role::client);
        co_await stream.handshake(config.host);
        co_await stream.write_all(pace::as_bytes(get));
        auto result = co_await session::read_body(stream);
        try {
            co_await stream.close_gracefully();
        } catch (const std::system_error&) {
            // An oversized or malformed reply can leave unread TLS data.
            // Preserve that failure if the peer also fails to close cleanly.
            token.throw_if_cancelled();
            if (result) throw;
        }
        co_return result;
    }
    co_return unavailable;
}

struct KeyService {
    explicit KeyService(SessionOptions options, std::shared_ptr<auth::ChatTrust> trust)
        : endpoint(std::move(options)), directory(std::move(trust)) {}
    const Service endpoint;
    const std::shared_ptr<auth::ChatTrust> directory;
    std::atomic_bool loading{};
};

pace::task<bool> refresh(KeyService& source) {
    using Clock = auth::ChatTrust::Clock;
    if (source.directory->fresh(Clock::now())) co_return true;
    if (source.loading.exchange(true)) {
        // The outer login deadline also bounds a waiter on another reactor.
        while (source.loading.load()) co_await pace::this_context().sleep_for(std::chrono::milliseconds(10));
        co_return source.directory->fresh(Clock::now());
    }
    struct Release {
        std::atomic_bool& active;
        ~Release() { active.store(false); }
    } release{source.loading};
    if (source.directory->fresh(Clock::now())) co_return true;
    const auto body = co_await get_json(source.endpoint, "/publickeys");
    co_return body && source.directory->update(*body, Clock::now());
}

pace::task<Result> exchange(const Service& service, KeyService* keys, const auth::login_request& request) {
    const auto endpoint = std::format("/session/minecraft/hasJoined?username={}&serverId={}",
                                      request.claimed_name, request.server_digest);
    auto response = co_await get_json(service, endpoint);
    if (!response) co_return std::unexpected(response.error());
    auto result = session::session_profile(*response, request.claimed_name);
    if (result && keys && !(co_await refresh(*keys))) co_return unavailable;
    co_return result;
}

pace::task<Result> verify(std::shared_ptr<Service> service, std::shared_ptr<KeyService> keys,
                          const auth::login_request& request) {
    const auto deadline = pace::deadline::after(service->options.timeout);
    auto digest = std::string_view(request.server_digest);
    if (digest.starts_with('-')) digest.remove_prefix(1);
    // The only query parameters are an ASCII login name and a signed SHA-1
    // hex digest. Neither can contain separators or require URL escaping.
    if (!auth::valid_player_name(request.claimed_name) || digest.empty() || digest.size() > 40 ||
        digest.find_first_not_of("0123456789abcdef") != std::string_view::npos)
        co_return std::unexpected(auth::error::invalid_request);
    const Permit permit(*service);
    if (permit.previous >= service->options.max_concurrent) co_return unavailable;
    const auto parent = co_await pace::this_task::cancellation();
    try {
        co_return co_await pace::with_deadline(deadline, exchange(*service, keys.get(), request));
    } catch (const std::system_error&) {
        parent.throw_if_cancelled();
        co_return unavailable;
    }
}
void validate(const SessionOptions& options) {
    if (options.host.empty() || options.host.size() > 253 ||
        options.host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos ||
        !options.port || options.timeout.count() <= 0 || !options.max_concurrent)
        throw std::invalid_argument("Invalid session service options");
}
} // namespace

VerifySession session_verifier(SessionOptions options, std::shared_ptr<auth::ChatTrust> directory,
                               std::optional<SessionOptions> key_service) {
    validate(options);
    std::shared_ptr<KeyService> keys;
    if (directory) {
        if (!key_service) key_service.emplace().host = "api.minecraftservices.com";
        validate(*key_service);
        keys = std::make_shared<KeyService>(std::move(*key_service), std::move(directory));
    }
    return [service = std::make_shared<Service>(std::move(options)), keys = std::move(keys)]
           (const auth::login_request& request) {
        return verify(service, keys, request);
    };
}

} // namespace circuit::net
