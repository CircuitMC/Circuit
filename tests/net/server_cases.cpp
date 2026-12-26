// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/tick_clock.hpp"
#include "../../src/net/server.hpp"
#include "../support/check.hpp"
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <poll.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

// Observe descriptor exhaustion and successful accepts on the target port.
// `next_error` is reported once in place of an accept there.
namespace {
std::atomic<unsigned> exhausted{}, accepted{}, accepting{};
std::atomic<in_port_t> watched_port{};
std::atomic<int> next_error{};

bool watched(int fd) {
    const auto port = watched_port.load();
    sockaddr_in local{};
    socklen_t size = sizeof(local);
    return port && getsockname(fd, reinterpret_cast<sockaddr*>(&local), &size) == 0 && local.sin_port == port;
}

bool fails_once(int fd) {
    if (!next_error.load() || !watched(fd)) return false;
    errno = next_error.exchange(0);
    return true;
}

int observe_accept(int fd, int result) {
    const auto port = watched_port.load();
    if (port && (result >= 0 || errno == EMFILE || errno == ENFILE)) {
        const auto saved = errno;
        sockaddr_in local{};
        socklen_t size = sizeof(local);
        if (getsockname(fd, reinterpret_cast<sockaddr*>(&local), &size) == 0 && local.sin_port == port) {
            if (result >= 0) ++accepted;
            else ++exhausted;
        }
        errno = saved;
    }
    --accepting;
    return result;
}
} // namespace

extern "C" int __real_accept(int, sockaddr*, socklen_t*);
extern "C" int __real_accept4(int, sockaddr*, socklen_t*, int);
extern "C" int __wrap_accept(int fd, sockaddr* address, socklen_t* size) {
    if (fails_once(fd)) return -1;
    ++accepting;
    return observe_accept(fd, __real_accept(fd, address, size));
}
extern "C" int __wrap_accept4(int fd, sockaddr* address, socklen_t* size, int flags) {
    if (fails_once(fd)) return -1;
    ++accepting;
    return observe_accept(fd, __real_accept4(fd, address, size, flags));
}

namespace {
using namespace circuit;
using test::require;
using namespace std::chrono_literals;
using Endpoint = pace::tcp::endpoint;

// Already-open sockets can still connect. A zero soft limit prevents
// a concurrent close from creating a spare slot during the shortage.
struct Shortage {
    struct rlimit prior{};

    Shortage() {
        require(getrlimit(RLIMIT_NOFILE, &prior) == 0, "read descriptor limit");
        auto limit = prior;
        limit.rlim_cur = 0;
        require(setrlimit(RLIMIT_NOFILE, &limit) == 0, "lower descriptor limit");
    }
    ~Shortage() {
        struct rlimit limit{};
        if (setrlimit(RLIMIT_NOFILE, &prior) != 0 || getrlimit(RLIMIT_NOFILE, &limit) != 0 ||
            limit.rlim_cur != prior.rlim_cur || limit.rlim_max != prior.rlim_max) std::terminate();
    }
};

struct Client {
    int fd{socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    ~Client() { if (fd >= 0) close(fd); }

    void connect_under_pressure(net::Server& server, std::size_t index, bool stop) {
        require(fd >= 0, "prepare loopback client");
        sockaddr_in peer{};
        peer.sin_family = AF_INET;
        peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        peer.sin_port = htons(server.endpoints().at(index).port);
        watched_port = peer.sin_port;
        const auto served = accepted.load();
        Shortage shortage;
        struct rlimit limit{};
        require(getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur == 0, "no spare descriptor slots");
        // Finish any nonblocking accept that began under the old limit.
        const auto until = std::chrono::steady_clock::now() + 3s;
        while (accepting.load()) {
            require(std::chrono::steady_clock::now() < until, "pending accept completed");
            std::this_thread::yield();
        }
        require(::connect(fd, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) == 0, "queue pending connection");
        const auto start = std::chrono::steady_clock::now();
        // Other listeners may hit the process descriptor limit too.
        const auto before = exhausted.load();
        while (exhausted.load() < before + 2 && !server.stop_requested() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(2ms);
        require(exhausted.load() >= before + 2 && !server.stop_requested(), "temporary accept error retried");
        require(std::chrono::steady_clock::now() - start >= 20ms, "accept retries yield under resource pressure");
        if (stop) server.stop();
        require(accepted.load() == served, "connection stayed queued during shortage");
        watched_port = 0;
    }

    void ping() const {
        const auto handshake = protocol::encode_frame(protocol::Writer().varint(0).varint(772).string("localhost")
                                                                       .u16(25565).varint(1).bytes());
        const auto ping = protocol::encode_frame(protocol::Writer().varint(1).i64(4711).bytes());
        const auto request = protocol::Writer().raw(handshake).raw(ping).take();
        require(send(fd, request.data(), request.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(request.size()),
                "send after recovery");
        protocol::Bytes reply(ping.size());
        std::size_t read = 0;
        while (read < reply.size()) {
            pollfd check{fd, POLLIN, 0};
            require(poll(&check, 1, 3000) == 1, "recovered listener replied");
            const auto n = recv(fd, reply.data() + read, reply.size() - read, 0);
            require(n > 0, "complete reply after recovery");
            read += n;
        }
        require(reply == ping, "the original queued client was served");
    }
};

int claim_port(std::uint16_t port) {
    std::string exe = "/proc/self/exe", command = "--claim-loopback", argument = std::to_string(port);
    char* argv[]{exe.data(), command.data(), argument.data(), nullptr};
    pid_t child{};
    require(posix_spawn(&child, exe.c_str(), nullptr, nullptr, argv, environ) == 0, "launch competing server");
    int result{};
    pid_t waited;
    do { waited = waitpid(child, &result, 0); } while (waited < 0 && errno == EINTR);
    require(waited == child && WIFEXITED(result), "competing server exited normally");
    return WEXITSTATUS(result);
}

auto disposition(int signal) {
    struct sigaction current{};
    require(sigaction(signal, nullptr, &current) == 0, "read signal action");
    return current.sa_handler;
}
} // namespace

CIRCUIT_TEST("server ticks preserve cadence through short stalls and reset after a long pause") {
    const std::chrono::steady_clock::time_point start{};
    auto next = app::next_tick(start, start);
    require(next == start + 50ms, "initial deadline");
    next = app::next_tick(next, start + 78ms);
    require(next == start + 100ms, "a delayed wakeup does not move later deadlines");

    const auto resumed = start + 1100ms;
    int ticks = 0;
    while (next <= resumed && ticks < 22) {
        next = app::next_tick(next, resumed);
        ++ticks;
    }
    require(ticks == 21 && next == start + 1150ms, "each due input batch runs once");
    require(app::next_tick(next, next + 2049ms) == next + 50ms, "40 whole ticks still catch up");
    const auto late = next + 2050ms;
    require(app::next_tick(next, late) == late + 50ms, "a longer stall starts a fresh schedule");
}

CIRCUIT_TEST("network server retries resource-limited accepts and can stop during backoff") {
    for (unsigned count : {1, 2}) {
        net::BoundedInbox inbox;
        net::Server server(std::vector<Endpoint>(count), inbox, {});
        server.start();
        for (unsigned i = 0; i < count; ++i) {
            Client client;
            client.connect_under_pressure(server, i, false);
            client.ping();
        }
        Client last;
        last.connect_under_pressure(server, 0, true);
        require(server.stop_requested() && !inbox.pending(), "backoff cancelled without any play traffic");
    }
}

CIRCUIT_TEST("an error of one queued connection does not end the listener") {
    // Linux passes on the errors of the network, of a firewall and of a
    // security module.
    for (const int error : {ETIMEDOUT, EPERM, EACCES, EHOSTDOWN, EOPNOTSUPP, EIO, ECONNABORTED}) {
        net::BoundedInbox inbox;
        net::Server server(std::vector<Endpoint>(1), inbox, {});
        watched_port = htons(server.endpoints().at(0).port);
        next_error = error;
        server.start();
        Client client;
        sockaddr_in peer{};
        peer.sin_family = AF_INET;
        peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        peer.sin_port = watched_port;
        require(::connect(client.fd, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) == 0, "queue a connection");
        client.ping();
        require(!next_error && !server.stop_requested(), "the error was reported and the listener went on");
        watched_port = 0;
        server.stop();
    }
    for (const int error : {EBADF, ENOTSOCK, EINVAL, EFAULT})
        require(net::ends_accepting({error, std::system_category()}), "an unusable listener ends");
}

CIRCUIT_TEST("network server owns each port across processes and releases all endpoints on stop") {
    for (unsigned count : {1, 2}) {
        net::BoundedInbox inbox;
        net::Server server(std::vector<Endpoint>(count), inbox, {});
        server.start();
        server.start();
        for (const auto& endpoint : server.endpoints())
            require(claim_port(endpoint.port) == 3, "a second server cannot take an active port");
        server.stop();
        server.start();
        server.stop();
        for (const auto& endpoint : server.endpoints())
            require(claim_port(endpoint.port) == 0, "another process can claim the released port");
    }
}

CIRCUIT_TEST("network server restores signal ownership after failed startup, stop and destruction") {
    const auto old_int = disposition(SIGINT), old_term = disposition(SIGTERM);
    net::BoundedInbox inbox;
    net::Server occupied({{}}, inbox, {});
    const auto address = occupied.endpoints().front();
    bool busy = false;
    try { net::Server partial({{}, address}, inbox, {}, true); }
    catch (const std::system_error& e) { busy = e.code() == std::errc::address_in_use; }
    require(busy && disposition(SIGINT) == old_int && disposition(SIGTERM) == old_term,
            "late bind failure rolls back signal handlers");
    {
        net::Server first({{}}, inbox, {}, true);
        bool rejected = false;
        try { net::Server duplicate({{}}, inbox, {}, true); }
        catch (const std::logic_error&) { rejected = true; }
        require(rejected && !first.stop_requested(), "one process signal owner");
        require(std::raise(SIGTERM) == 0 && first.stop_requested() && !occupied.stop_requested(),
                "only the opted-in server receives termination");
        first.stop();
        require(disposition(SIGINT) == old_int && disposition(SIGTERM) == old_term, "restore on explicit stop");
        net::Server second({{}, {}}, inbox, {}, true);
        second.start();
        require(!second.stop_requested(), "a previous signal does not stop the new owner");
    }
    require(disposition(SIGINT) == old_int && disposition(SIGTERM) == old_term, "restore on destruction");
    for (auto endpoints : {std::vector<Endpoint>{}, std::vector<Endpoint>(2)}) {
        bool rejected = false;
        try { net::Server invalid(endpoints, inbox, {.reactor = 65535}); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "empty group or overflowing explicit reactor range");
    }
}
