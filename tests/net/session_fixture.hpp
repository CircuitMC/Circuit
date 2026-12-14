// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../../src/net/session.hpp"
#include <pace/tls.hpp>

namespace circuit::test {

struct SessionServer {
    explicit SessionServer(pace::io_context& io);

    pace::tcp::listener listener;
    pace::tls::context tls{pace::tls::role::server};
    std::string certificate;

    [[nodiscard]] net::SessionOptions options() const;
    pace::task<pace::tls::stream> accept();
    static pace::task<std::string> request(pace::tls::stream& client);
    // Respond, observe the client's close_notify, and return the GET.
    pace::task<std::string> reply(std::string response);

    static std::string ok(std::string_view body);
    static constexpr std::string_view profile =
        R"({"id":"0123456789ABCDEF0123456789ABCDEF","name":"Claimed","extra":-0.5e+2,"properties":[)"
        R"({"name":"textures","value":"dGV4dHVyZXM=","signature":"c2ln"},{"name":"other","value":"value"}]})";
};

} // namespace circuit::test
