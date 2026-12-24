// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/config.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <array>

namespace {
using namespace circuit;
using test::require;

constexpr auto location = "http://127.0.0.1:25959/circuit-offer-empty.zip";
const std::string address = std::string("resource-pack=") + location + "\n";

void reject_offer(const std::string& text) {
    try {
        (void)app::parse_config(text).bundle();
    } catch (const std::invalid_argument&) {
        return;
    }
    require(false, "invalid client pack accepted");
}

CIRCUIT_TEST("inbound transfers and the bug report link are independent listener settings") {
    const auto defaults = app::parse_config("bug-report-link=\n");
    require(!defaults.accepts_transfers && defaults.bug_report_link.empty(), "no transfer or link by default");
    const auto config = app::parse_config("bug-report-link=https://test.invalid/help?a=b\naccepts-transfers=true\n");
    require(config.accepts_transfers && config.bug_report_link == "https://test.invalid/help?a=b", "preserve URL query");
    reject_offer("accepts-transfers=on\n");
    reject_offer("bug-report-link=file:///test\n");
    reject_offer("bug-report-link=https:///missing\n");
}

CIRCUIT_TEST("a single client resource pack has no dependency on property order or the game data pack stack") {
    const std::array<std::string, 5> keys{
        address,
        "resource-pack-id=f5aa2aaa-2418-4779-8601-aa55dec78039\n",
        "resource-pack-sha1=b04f3ee8f5e43fa3b162981b50bb72fe1acabb33\n",
        "resource-pack-prompt={\"text\":\"Line 1\\nLine 2 = \\u2615\"}\n",
        "require-resource-pack=true\n",
    };
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        std::array order{0, 1, 2, 3, 4};
        do {
            std::string text;
            for (int i : order) text += keys[i];
            const auto c = app::parse_config(text + "game-version=" + version + "\n");
            (void)c.bundle();
            const auto p = c.client_pack.resolve();
            require(p && p->id.text() == "f5aa2aaa-2418-4779-8601-aa55dec78039" && p->url == location &&
                    p->sha1 == "b04f3ee8f5e43fa3b162981b50bb72fe1acabb33" && p->required &&
                    p->prompt == "Line 1\nLine 2 = ☕", "offer retains every configured field");
            require(c.builtin_pack.empty() && c.packs.vanilla_jar.empty() && c.packs.packs.empty(),
                    "client resource selection leaves gameplay data unchanged");
        } while (std::next_permutation(order.begin(), order.end()));
    }
    for (const auto& field : keys) reject_offer(address + field + field);
}

CIRCUIT_TEST("resource pack defaults preserve the exact URL and distinguish an empty prompt from no prompt") {
    const auto disabled = app::parse_config("resource-pack=\r\nresource-pack-id=\r\nresource-pack-prompt=\r\n"
                                            "resource-pack-sha1=\r\nrequire-resource-pack=false\r\n");
    (void)disabled.bundle();
    require(!app::Config{}.client_pack.resolve() && !disabled.client_pack.resolve(), "no offer by default");
    const auto p = app::parse_config(address).client_pack.resolve();
    require(p && p->url == location && p->id.text() == "5dbeb5c9-3e1c-3931-9b90-9abf56e73244" &&
            p->sha1.empty() && !p->required && !p->prompt, "URL identifies a pack without an explicit id");
    const auto q = app::parse_config("resource-pack-prompt=\"\"\r\nresource-pack=https://example.invalid/from?a=1&b=2#part\r\n")
                       .client_pack.resolve();
    require(q && q->url == "https://example.invalid/from?a=1&b=2#part" && q->prompt && q->prompt->empty() &&
            q->id != p->id, "query and fragment survive the properties parser");
    auto plain = app::parse_config("resource-pack-prompt=\"hello\"\n" + address);
    require(plain.client_pack.resolve()->prompt == "hello", "literal text component");
}

CIRCUIT_TEST("resource pack properties reject partial configuration and unsupported component forms before serving") {
    for (const auto* property : {"resource-pack-id=f5aa2aaa-2418-4779-8601-aa55dec78039\n",
                                 "resource-pack-sha1=b04f3ee8f5e43fa3b162981b50bb72fe1acabb33\n",
                                 "resource-pack-prompt=\"message\"\n", "require-resource-pack=true\n"}) {
        reject_offer(property);
        reject_offer(std::string(property) + "resource-pack=\n");
    }
    for (const auto* property : {"resource-pack-id=00000000-0000-0000-0000-000000000000\n", "resource-pack-id=xyz\n",
                                 "resource-pack-sha1=0000\n", "resource-pack-sha1=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaag\n",
                                 "require-resource-pack=yes\n", "require-resource-pack=0\n", "require-resource-pack=\n",
                                 "require-resource-pack=false\nrequire-resource-pack=true\n",
                                 "resource-pack-id=\nresource-pack-id=\n"}) reject_offer(address + property);
    for (const auto* message : {"{", "hello", "0", "null", "false", "[]", "{}", "{\"text\":false}",
                                "{\"translate\":\"x\"}", "{\"text\":\"a\",\"color\":\"red\"}",
                                "{\"text\":\"a\",\"text\":\"b\"}", "\"a\"\"b\""}) {
        reject_offer(address + "resource-pack-prompt=" + message + "\n");
    }
    reject_offer(std::string("resource-pack=https://example.invalid/") + '\0' + "x\n");
    reject_offer("resource-pack=https://example.invalid/x\tx\n");
    reject_offer("resource-pack=" + std::string(32768, 'x'));
    reject_offer(address + "resource-pack-prompt=\"" + std::string(65536, 'a') + "\"");
}
} // namespace
