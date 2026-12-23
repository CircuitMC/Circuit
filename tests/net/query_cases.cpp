// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/net/query.hpp"
#include "../support/check.hpp"
#include <string_view>

namespace {
using namespace circuit;
using namespace test;
using namespace std::string_view_literals;
using namespace std::chrono_literals;

CIRCUIT_TEST("Query encodes both layouts with a single public snapshot and expires old requests") {
    net::QueryResponder responder({"Town", "1.21.8", "world", "127.0.0.1", 25565, 20});
    net::PlayerListing listing{2, {}, {"alice"}};
    const net::QueryResponder::Endpoint source{"127.0.0.1", 52000};
    const auto now = net::QueryResponder::Time{};
    auto bytes = [](std::string_view s) { return std::as_bytes(std::span(s.data(), s.size())); };
    auto text = [](const auto& data) {
        return std::string(reinterpret_cast<const char*>(data.data()), data.size());
    };
    const auto issued = responder.reply(now, source, bytes("\xfe\xfd\x09\x01\x02\x03\x04"sv), listing);
    require(issued.size() >= 7 && text(issued).starts_with("\x09\x01\x02\x03\x04"sv) &&
            issued.back() == std::byte{}, "type, request id and decimal token");
    auto value = std::stoul(text(issued).substr(5));
    std::string format("\xfe\xfd\0\x01\x02\x03\x04"sv);
    for (auto shift : {24, 16, 8, 0}) format += static_cast<char>(value >> shift);
    const auto basic = responder.reply(now + 1s, source, bytes(format), listing);
    require(!basic.empty() && text(basic) == "\0\x01\x02\x03\x04Town\0SMP\0world\0" "2\0" "20\0\xdd\x63" "127.0.0.1\0"sv,
            "game port is little endian only in short form");
    format.append(4, '\0');
    const auto full = responder.reply(now + 29s, source, bytes(format), listing);
    require(!full.empty() && text(full).starts_with("\0\x01\x02\x03\x04splitnum\0\x80\0hostname\0Town\0"sv) &&
            text(full).ends_with("hostip\0" "127.0.0.1\0\0\x01player_\0\0alice\0\0"sv),
            "full result exposes only the names authorized for Query");
    require(responder.reply(now + 30s, source, bytes(format), listing).empty(), "challenge lifetime");
}
} // namespace
