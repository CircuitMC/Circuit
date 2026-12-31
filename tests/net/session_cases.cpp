// SPDX-License-Identifier: AGPL-3.0-only
#include "session_fixture.hpp"
#include "../support/check.hpp"
#include <openssl/evp.h>
#include <circuit/auth/crypto.hpp>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <pace/runtime/operation.hpp>
#include <pace/runtime/task_group.hpp>
#include <array>
#include <chrono>
#include <cstdio>
#include <format>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace circuit::test {
namespace {
struct MissingRequest : std::runtime_error { using std::runtime_error::runtime_error; };

// PACE loads server credentials by pathname. Both files are anonymous and
// closed immediately after loading. No persistent key or external CA.
struct Pem {
    Pem() { require(file != nullptr, "temporary PEM file"); }
    Pem(const Pem&) = delete;
    ~Pem() { std::fclose(file); }
    std::FILE* file = std::tmpfile();
    std::string path() const {
        require(!std::fflush(file), "flush temporary credentials");
        return std::format("/proc/self/fd/{}", fileno(file));
    }
};
} // namespace

SessionServer::SessionServer(pace::io_context& io) : listener(io, {"127.0.0.1", 0}) {
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
        EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "prime256v1"), EVP_PKEY_free);
    std::unique_ptr<X509, decltype(&X509_free)> cert(X509_new(), X509_free);
    std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)> san(
        X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, "DNS:localhost"), X509_EXTENSION_free);
    require(key && cert && san, "ephemeral loopback key and certificate");
    auto* x = cert.get();
    auto* subject = X509_get_subject_name(x);
    require(X509_set_version(x, 2) && ASN1_INTEGER_set(X509_get_serialNumber(x), 1) &&
            X509_gmtime_adj(X509_getm_notBefore(x), -60) && X509_gmtime_adj(X509_getm_notAfter(x), 3600) &&
            X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC,
                                       reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0) &&
            X509_set_issuer_name(x, subject) && X509_set_pubkey(x, key.get()) &&
            X509_add_ext(x, san.get(), -1) && X509_sign(x, key.get(), EVP_sha256()) > 0,
            "sign the localhost certificate");
    Pem chain, secret;
    require(PEM_write_X509(chain.file, x) &&
            PEM_write_PrivateKey(secret.file, key.get(), nullptr, nullptr, 0, nullptr, nullptr), "encode credentials");
    pace::tls::use_certificate_chain(tls, chain.path(), secret.path());
    std::rewind(chain.file);
    std::array<char, 4096> pem{};
    const auto size = std::fread(pem.data(), 1, pem.size(), chain.file);
    require(size && size < pem.size(), "read the public certificate");
    certificate.assign(pem.data(), size);
}

net::SessionOptions SessionServer::options() const {
    return {.host = "localhost", .port = listener.local_endpoint().port, .trust_pem = certificate,
            .resolve = [](std::string) -> pace::task<std::vector<std::string>> {
                co_return std::vector<std::string>{"127.0.0.1"};
            }};
}

pace::task<pace::tls::stream> SessionServer::accept() {
    co_return co_await pace::tls::accept(co_await listener.accept(), tls);
}

pace::task<std::string> SessionServer::request(pace::tls::stream& client) {
    std::array<char, 1024> buffer{};
    std::string get;
    for (unsigned i = 0; i < 16; ++i) {
        const auto count = co_await client.read_some(pace::as_writable_bytes(buffer));
        if (!count) break;
        get.append(buffer.data(), count);
        if (get.ends_with("\r\n\r\n")) co_return get;
    }
    throw MissingRequest("missing hasJoined request");
}

pace::task<std::string> SessionServer::reply(std::string response) {
    auto client = co_await accept();
    auto get = co_await request(client);
    co_await client.write_all(pace::as_bytes(response));
    std::array<char, 1> byte{};
    require(co_await client.read_some(pace::as_writable_bytes(byte)) == 0, "client sent close_notify first");
    co_await client.close_gracefully();
    co_return get;
}

std::string SessionServer::ok(std::string_view body) {
    return std::format("HTTP/1.1 200 OK\r\nContent-Length: {}\r\n\r\n{}", body.size(), body);
}
} // namespace circuit::test

namespace {
using namespace circuit;
using namespace std::chrono_literals;
using test::require;
using test::SessionServer;
using auth::error;

const auth::login_request login{"claimed", "-123abc", {}};

template<class Test>
void sessions(Test test) {
    pace::run([&](pace::io_context& io) -> pace::task<void> {
        SessionServer server(io);
        co_await pace::with_task_group({.deadline = pace::deadline::after(30s)},
                                      [&](pace::task_group& group) { return test(server, group); });
    });
}
} // namespace

CIRCUIT_TEST("online profiles require a complete HTTPS certificate directory and reuse it across logins") {
    const auto issuer = auth::RsaKeyPair::generate(2048);
    const auto& der = issuer.public_der();
    std::string encoded(4 * ((der.size() + 2) / 3) + 1, '\0');
    const auto n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()),
        reinterpret_cast<const unsigned char*>(der.data()), static_cast<int>(der.size()));
    require(n > 0, "encode synthetic issuer");
    encoded.resize(n);
    const auto directory = R"({"playerCertificateKeys":[{"publicKey":")" + encoded + R"("}]})";
    sessions([&](SessionServer& server, pace::task_group& group) -> pace::task<void> {
        const auto trust = std::make_shared<auth::ChatTrust>();
        const auto verify = net::session_verifier(server.options(), trust, server.options());
        for (int i = 0; i < 3; ++i) {
            auto pending = group.spawn(verify(login));
            const auto original = co_await server.reply(SessionServer::ok(SessionServer::profile));
            require(original.starts_with("GET /session/minecraft/hasJoined?"), "fresh identity check");
            if (i < 2) {
                const auto request = co_await server.reply(SessionServer::ok(i == 0 ? "{}" : directory));
                require(request.starts_with("GET /publickeys HTTP/1.1\r\n") && !request.contains("claimed"),
                        "directory endpoint carries no player parameters");
            }
            const auto result = co_await std::move(pending);
            require(result.has_value() == (i != 0) && trust->fresh(auth::ChatTrust::Clock::now()) == (i != 0),
                    "unusable key response never admits a profile");
        }
    });
}

CIRCUIT_TEST("HTTPS session resolves localhost and reads fragmented chunked and close-delimited answers") {
    sessions([](SessionServer& server, pace::task_group& group) -> pace::task<void> {
        auto options = server.options();
        options.resolve = {}; // Actual system lookup, scoped to localhost.
        const auto verify = net::session_verifier(options);
        const auto body = SessionServer::profile;
        for (const bool chunked : {true, false}) {
            auto pending = group.spawn(verify(login));
            auto client = co_await server.accept();
            const auto request = co_await SessionServer::request(client);
            require(request == std::format("GET /session/minecraft/hasJoined?username=claimed&serverId=-123abc HTTP/1.1\r\n"
                                           "Host: localhost:{}\r\nUser-Agent: Circuit\r\nAccept: application/json\r\n"
                                           "Connection: close\r\n\r\n", options.port), "hasJoined GET and host authority");
            if (chunked) {
                const auto response = std::format("HTTP/1.1 200 OK\r\ntRaNsFer-ENCODING:\tChunked\r\n\r\n"
                                                  "2\r\n{}\r\n{:X}\r\n{}\r\n0\r\n\r\n",
                                                  body.substr(0, 2), body.size() - 2, body.substr(2));
                for (std::size_t i = 0; i < response.size(); i += 3) {
                    if (i % 24 == 0) co_await client.context().yield();
                    co_await client.write_all(pace::as_bytes(std::string_view(response).substr(i, 3)));
                }
            } else {
                co_await client.write_all(pace::as_bytes("HTTP/1.0 200 OK\r\n\r\n"));
                co_await client.write_all(pace::as_bytes(body));
            }
            co_await client.close_gracefully();
            const auto result = co_await std::move(pending);
            require(result && result->name == "Claimed" && result->verified && result->properties.size() == 2,
                    "verified profile with the service's canonical spelling");
        }
    });
}

CIRCUIT_TEST("HTTPS session concurrent system lookups never borrow a temporary provider") {
    sessions([](SessionServer& server, pace::task_group& group) -> pace::task<void> {
        auto options = server.options();
        options.resolve = {};
        using Result = std::expected<net::Identity, error>;
        std::vector<pace::join_handle<Result>> pending;
        for (int i = 0; i < 8; ++i) pending.push_back(group.spawn(net::session_verifier(options)(login)));
        for (std::size_t i = 0; i < pending.size(); ++i)
            (void)co_await server.reply(SessionServer::ok(SessionServer::profile));
        for (auto& handle : pending) {
            const auto result = co_await std::move(handle);
            require(result && result->verified, "all localhost waiters made progress");
        }
    });
}

CIRCUIT_TEST("HTTPS session rejects wrong peer names and untrusted roots before a GET") {
    sessions([](SessionServer& server, pace::task_group& group) -> pace::task<void> {
        for (bool wrong_name : {true, false}) {
            auto options = server.options();
            if (wrong_name) options.host = "other.invalid";
            else options.trust_pem.clear();
            auto pending = group.spawn(net::session_verifier(options)(login));
            try {
                auto client = co_await server.accept();
                std::array<char, 1> byte{};
                require(co_await client.read_some(pace::as_writable_bytes(byte)) == 0, "no request to an unauthenticated server");
            } catch (const std::system_error&) {
                // TLS verification failed while the server was handshaking.
            }
            const auto result = co_await std::move(pending);
            require(!result && result.error() == error::unavailable, "failed peer authentication");
        }
    });
}

CIRCUIT_TEST("HTTPS session refuses malformed replies, wrong identities, ambiguous lengths and partial bodies") {
    sessions([](SessionServer& server, pace::task_group& group) -> pace::task<void> {
        const auto verify = net::session_verifier(server.options());
        const auto ok = SessionServer::ok;
        const std::string valid(SessionServer::profile);
        const std::string start = R"({"id":"0123456789abcdef0123456789abcdef","name":"claimed",)";
        const std::string chunked = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n";
        const std::vector<std::string> bad = {
            "HTTP/1.1 2000 OK\r\n\r\n" + valid,
            "HTTP/1.1 200 OK\r\nContent-Length: 1048577\r\n\r\n",
            "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nContent-Length: 0\r\n\r\n",
            chunked + "Content-Length: 0\r\n\r\n0\r\n\r\n",
            chunked + "\r\n1x\r\nX\r\n0\r\n\r\n",
            chunked + "\r\nFFFFFFFFFFFFFFFF\r\n",
            chunked + "\r\n3\r\n{} ab0\r\n\r\n",
            "HTTP/1.1 200 OK\r\n" + std::string(16384, 'x'),
            ok(start + R"("extra":01})"), ok(start + R"("extra":1.})"), ok(start + R"("extra":.3})"),
            ok(start + R"("extra":1e+})"), ok(start + R"("extra":--1})"), ok("{"), ok("[]"), ok(R"({"id":"bad","name":"claimed"})"),
            ok(R"({"id":"00000000000000000000000000000000","name":"claimed"})"),
            ok(R"({"id":"0123456789abcdef0123456789abcdef","name":"another"})"),
            ok(start + R"("name":"claimed"})"), ok(start + R"("properties":null})"),
            ok(start + R"("properties":[{"name":"a"}]})"),
            ok(start + R"("properties":[{"name":"a","value":"b","signature":false}]})"),
            ok(start + "\"properties\":[{\"name\":\"a\",\"value\":\"\xFF\"}]}")};
        for (const auto& response : bad) {
            auto reply = group.spawn(server.reply(response));
            const auto result = co_await verify(login);
            require(!result && result.error() == error::upstream_failure, "invalid response");
            (void)co_await std::move(reply);
        }
        for (const auto& partial : {"HTTP/1.1 200 OK\r\nContent-Length: 900\r\n\r\n" + valid,
                                   chunked + std::format("\r\n{:x}\r\n{}\r\n0\r\n", valid.size(), valid)}) {
            auto pending = group.spawn(verify(login));
            auto client = co_await server.accept();
            (void)co_await SessionServer::request(client);
            co_await client.write_all(pace::as_bytes(partial));
            co_await client.close_gracefully();
            require(!(co_await std::move(pending)), "clean TLS EOF cannot repair incomplete framing");
        }
        {
            auto pending = group.spawn(verify(login));
            auto client = co_await server.accept();
            (void)co_await SessionServer::request(client);
            const auto unframed = "HTTP/1.1 200 OK\r\n\r\n" + valid;
            co_await client.write_all(pace::as_bytes(unframed));
            client.close();
            require(!(co_await std::move(pending)), "a missing close_notify cannot complete an unframed body");
        }
        auto reply = group.spawn(server.reply("HTTP/1.1 503 Busy\r\nContent-Length: 0\r\n\r\n"));
        const auto result = co_await verify(login);
        require(!result && result.error() == error::unavailable, "service unavailable");
        (void)co_await std::move(reply);
    });
}

CIRCUIT_TEST("HTTPS session permits parallel logins and shares the cap and TLS context across provider copies") {
    sessions([](SessionServer& server, pace::task_group& group) -> pace::task<void> {
        auto options = server.options();
        options.max_concurrent = 2;
        options.resolve = [](std::string) -> pace::task<std::vector<std::string>> {
            co_return std::vector<std::string>{"bad address", "127.0.0.1"};
        };
        const auto verify = net::session_verifier(options);
        const auto copy = verify;
        auto a = group.spawn(verify(login));
        auto first = co_await server.accept();
        (void)co_await SessionServer::request(first);
        auto b = group.spawn(copy(login));
        auto second = co_await server.accept();
        (void)co_await SessionServer::request(second);
        const auto third = co_await verify(login);
        require(!third && third.error() == error::unavailable, "excess login failed before connecting");
        const auto ok = SessionServer::ok(SessionServer::profile);
        co_await second.write_all(pace::as_bytes(ok));
        co_await second.close_gracefully();
        require((co_await std::move(b)).has_value(), "second login finished before first");
        auto reply = group.spawn(server.reply(ok));
        require((co_await copy(login)).has_value(), "returned capacity usable by either copy");
        (void)co_await std::move(reply);
        co_await first.write_all(pace::as_bytes("HTTP/1.1 204 No Content\r\n\r\n"));
        co_await first.close_gracefully();
        const auto result = co_await std::move(a);
        require(!result && result.error() == error::rejected, "a 204 rejects only its caller");
    });
}

// The responder may still be waiting for a connection when verification ends.
pace::task<void> expect_timeout(pace::task_group& group, const net::SessionOptions& options, pace::task<void> reply) {
    pace::cancellation_source done;
    const auto serve = [&]() -> pace::task<void> {
        try {
            co_await pace::with_cancellation(done.token(), std::move(reply));
        } catch (const std::system_error&) {
            // The verification deadline can interrupt accept, TLS, read or write.
        } catch (const test::MissingRequest&) {
            // EOF before the complete request.
        }
    };
    auto serving = group.spawn(serve());
    const auto start = std::chrono::steady_clock::now();
    const auto result = co_await net::session_verifier(options)(login);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    done.request_cancellation();
    co_await std::move(serving);
    require(elapsed >= options.timeout && !result && result.error() == error::unavailable, "the session expired");
}

CIRCUIT_TEST("HTTPS session timeout during resolution releases a waiting responder") {
    pace::run([](pace::io_context&) -> pace::task<void> {
        co_await pace::with_task_group({.deadline = pace::deadline::after(30s)}, [](pace::task_group& group) -> pace::task<void> {
            net::SessionOptions options{.host = "localhost", .timeout = 60ms};
            bool resolving = false;
            options.resolve = [&](std::string) -> pace::task<std::vector<std::string>> {
                resolving = true;
                co_await pace::this_context().sleep_for(10s);
                co_return std::vector<std::string>{};
            };
            const auto waiting = []() -> pace::task<void> {
                co_await pace::this_context().sleep_for(10s);
                require(false, "the responder was left waiting after DNS timed out");
            };
            co_await expect_timeout(group, options, waiting());
            require(resolving, "the resolver ran");
        });
    });
}

CIRCUIT_TEST("HTTPS session uses one deadline across resolution, handshake, transfer and shutdown") {
    sessions([](SessionServer& server, pace::task_group& group) -> pace::task<void> {
        auto options = server.options();
        options.timeout = 300ms;
        options.resolve = [](std::string host) -> pace::task<std::vector<std::string>> {
            require(host == "localhost", "resolve the configured host");
            co_await pace::this_context().sleep_for(180ms);
            co_return std::vector<std::string>{"127.0.0.1"};
        };
        const auto respond = [&]() -> pace::task<void> {
            auto client = co_await server.accept();
            (void)co_await SessionServer::request(client);
            co_await client.context().sleep_for(180ms);
            const auto response = SessionServer::ok(SessionServer::profile);
            co_await client.write_all(pace::as_bytes(response));
            co_await client.close_gracefully();
        };
        // Each delay fits separately. A fresh clock for the response would allow this login.
        co_await expect_timeout(group, options, respond());
    });
}

CIRCUIT_TEST("HTTPS session cancels stalled DNS under both local and inherited deadlines and returns capacity") {
    sessions([](SessionServer& server, pace::task_group&) -> pace::task<void> {
        auto options = server.options();
        options.max_concurrent = 1;
        options.timeout = 60ms;
        int started = 0, cancelled = 0;
        options.resolve = [&](std::string) -> pace::task<std::vector<std::string>> {
            ++started;
            try {
                co_await pace::this_context().sleep_for(10s);
            } catch (const std::system_error&) {
                ++cancelled;
                throw;
            }
            co_return std::vector<std::string>{};
        };
        const auto verify = net::session_verifier(options);
        try {
            (void)co_await pace::with_deadline(pace::deadline::after(15ms), verify(login));
            require(false, "an earlier caller deadline must propagate");
        } catch (const std::system_error& e) {
            require(e.code() == std::errc::timed_out, "caller timed out");
        }
        for (int i = 0; i < 2; ++i) {
            const auto result = co_await verify(login);
            require(!result && result.error() == error::unavailable, "DNS timeout");
        }
        require(started == 3 && cancelled == 3, "all cancelled resolutions returned their only slot");
        for (const auto& invalid : {auth::login_request{"bad?", "-abcd", {}}, auth::login_request{"A", "ab&x", {}}}) {
            const auto result = co_await verify(invalid);
            require(!result && result.error() == error::invalid_request && started == 3, "invalid request before DNS");
        }
    });
}

CIRCUIT_TEST("HTTPS session validates authority, deadline and concurrency configuration") {
    const net::SessionOptions defaults;
    require(defaults.host == "sessionserver.mojang.com" && defaults.port == 443 && defaults.trust_pem.empty() &&
            defaults.timeout == 5s && !defaults.resolve, "official service with system trust and resolver");
    for (const auto& bad : {net::SessionOptions{.host = "localhost\r\nHost: other"}, net::SessionOptions{.port = 0},
                            net::SessionOptions{.timeout = 0s}, net::SessionOptions{.max_concurrent = 0}}) {
        try {
            (void)net::session_verifier(bad);
            require(false, "invalid service configuration");
        } catch (const std::invalid_argument&) {
        }
    }
}
