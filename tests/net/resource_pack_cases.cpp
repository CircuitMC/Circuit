// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/net/resource_pack.hpp"
#include "../../src/net/listener.hpp"
#include "../support/check.hpp"
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace circuit;
using net::make_resource_pack_offer;
using test::require;

// Both official releases offered these values for a local, empty ZIP.
// No client requests the URL in these tests.
constexpr auto url = "http://127.0.0.1:25959/circuit-offer-empty.zip";
constexpr auto id = "f5aa2aaa-2418-4779-8601-aa55dec78039";
constexpr auto sha1 = "b04f3ee8f5e43fa3b162981b50bb72fe1acabb33";

void invalid(auto operation, std::string_view reason) {
    try {
        operation();
    } catch (const std::invalid_argument&) {
        return;
    }
    require(false, reason);
}

CIRCUIT_TEST("a resource pack is absent by default and independent of server data packs") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        net::ListenerConfig config;
        config.version = version;
        require(!config.resource_pack, "no offer by default");
        config.resource_pack = make_resource_pack_offer(url, id, sha1, true, "Circuit local test");
        const auto copy = config;
        config.resource_pack.reset();
        const auto& pack = *copy.resource_pack;
        require(!copy.data && pack.id.text() == id && pack.url == url && pack.sha1 == sha1 && pack.required &&
                pack.prompt == "Circuit local test", "listener owns its offer independently");
    }
}

CIRCUIT_TEST("a resource pack uses the raw URL as the version 3 UUID input") {
    const auto pack = make_resource_pack_offer(url);
    require(pack.id == protocol::Uuid{0x5dbeb5c93e1c3931ULL, 0x9b909abf56e73244ULL},
            "observed high and low halves in network order");
    require(pack.id.text() == "5dbeb5c9-3e1c-3931-9b90-9abf56e73244" && pack.url == url &&
            pack.sha1.empty() && !pack.required && !pack.prompt, "URL-only defaults");
    const auto explicit_id = make_resource_pack_offer(url, id);
    require(explicit_id.id == protocol::Uuid{0xf5aa2aaa24184779ULL, 0x8601aa55dec78039ULL}, "explicit UUID preserved");
    require(make_resource_pack_offer(std::string(url) + "?v=2").id != pack.id, "query is part of the identity");
}

CIRCUIT_TEST("resource pack identity and digest follow local configuration validation") {
    for (const auto* bad : {"00000000-0000-0000-0000-000000000000", "F5AA2AAA-2418-4779-8601-AA55DEC78039",
                            "f5aa2aaa241847798601aa55dec78039", "f5aa2aa-a2418-4779-8601-aa55dec78039",
                            "f5aa2aaa-2418-4779-8601-aa55dec7803x", "------------------------------------"})
        invalid([&] { (void)make_resource_pack_offer(url, bad); }, "noncanonical or zero UUID");
    for (const auto& bad : {std::string(39, '0'), std::string(41, '0'), std::string(39, 'f') + "g"})
        invalid([&] { (void)make_resource_pack_offer(url, id, bad); }, "invalid SHA-1");
    const auto upper = std::string(40, 'A');
    auto direct = make_resource_pack_offer(url, id, upper);
    require(direct.sha1 == upper, "hexadecimal spelling is preserved");
    direct.id = {};
    invalid([&] { net::validate_resource_pack_offer(direct); }, "a directly supplied UUID must be nonzero");
}

CIRCUIT_TEST("resource pack URL and literal prompt use their respective protocol limits") {
    const std::string supplementary = "\xf0\x9f\x8c\x8d";
    const auto limit = std::string(32765, 'a') + supplementary;
    require(make_resource_pack_offer(limit, id).url == limit, "32767 UTF-16 units");
    invalid([&] { (void)make_resource_pack_offer(limit + "x", id); }, "too many UTF-16 units");
    invalid([] { (void)make_resource_pack_offer(""); }, "missing URL");
    const auto prompt = std::string(65527, 'a') + '\0' + supplementary;
    require(make_resource_pack_offer(url, id, {}, false, prompt).prompt == prompt, "65535 modified UTF-8 bytes");
    invalid([&] { (void)make_resource_pack_offer(url, id, {}, false, prompt + "x"); }, "modified UTF-8 overflow");
    for (const auto* bad : {"\x80", "\xc0\x80", "\xed\xa0\x80", "\xf0\x9f\x8c"}) {
        invalid([&] { (void)make_resource_pack_offer(bad); }, "invalid UTF-8 URL");
        invalid([&] { (void)make_resource_pack_offer(url, id, {}, false, bad); }, "invalid UTF-8 prompt");
    }
}
} // namespace
