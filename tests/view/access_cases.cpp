// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/access.hpp"
#include "../../src/server/access_command.hpp"
#include "../storage/memory_fs.hpp"
#include "../support/check.hpp"

namespace circuit::test {
namespace {
using namespace server::access;
using namespace std::chrono_literals;

CIRCUIT_TEST("access lists survive restart and malformed replacements leave the last whitelist in force") {
    MemoryFilesystem disk;
    require(disk.create_directories("world").has_value(), "directory");
    Book book(disk, "world");
    const auto alice = uuid("40f5db53-a47a-33ee-b1f6-db0e20deded4").value();
    const auto bob = uuid("8e289159-2034-3a16-96b9-9fa637848b3b").value();
    const auto ops = decode(File::operators,
        R"([{"uuid":"40f5db53-a47a-33ee-b1f6-db0e20deded4","name":"alice","level":4,"bypassesPlayerLimit":false}])");
    require(ops && book.commit(File::operators, *ops) && book.level(alice) == 4, "observed operator fields");
    Lists next;
    next.whitelist = true;
    next.allowed.emplace(bob, "bob");
    require(book.commit(File::settings, next) && book.commit(File::allowed, next), "independent tables");
    auto image = disk.crashed();
    Book loaded(image, "world");
    require(loaded.entries() == book.entries() && loaded.listed(alice) && loaded.listed(bob) &&
            !loaded.listed({1, 2}), "whitelist and implicit operator membership");
    require(loaded.check(alice, "127.0.0.1", true, {}) == Denial::full, "no implicit bypass");
    auto changed = loaded.entries();
    changed.operators.at(alice).bypasses_limit = true;
    require(loaded.commit(File::operators, changed) &&
            loaded.check(alice, "127.0.0.1", true, {}) == Denial::none, "explicit bypass");
    image.fail_once(image.operations(), "no space");
    require(!loaded.commit(File::allowed, {}) && loaded.listed(bob), "failed write retains previous state");
    const std::string corrupt = "[{}]";
    require(image.write_file("world/whitelist.json", std::as_bytes(std::span(corrupt))) &&
            !loaded.reload(File::allowed) && loaded.listed(bob), "reject incomplete profile");
}

CIRCUIT_TEST("version-specific operator feedback and atomic edits use the authenticated target set") {
    const std::vector<Subject> roster{{{1, 1}, "alice", "::1", true}, {{1, 2}, "bob", "::1", true},
                                      {{1, 3}, "carol", "192.0.2.2", true}};
    for (bool modern : {false, true}) {
        Book book;
        Context context{"alice", {}, 2, 4, modern, true, roster, [&](std::string_view) { return roster; }};
        require(run(book, context, "op bob").replies.front().error && !book.level({1, 2}), "permission floor");
        context.permission = 4;
        require(run(book, context, "op alice").permissions_changed &&
                run(book, context, "op bob").permissions_changed, "two online operators");
        const auto multi = run(book, context, "op @a");
        require(multi.replies.size() == 1 && multi.replies.front().arguments.front() == (modern ? "carol" : "alice") &&
                book.level({1, 3}) == 4, "observed difference in names");
        require(run(book, context, "deop bob").recheck_whitelist &&
                run(book, context, "whitelist on").recheck_whitelist && !book.listed({1, 2}), "enforcement notice");
        require(!run(book, context, "whitelist add bob").replies.front().error && book.listed({1, 2}), "listed");
        require(run(book, context, "whitelist add bob").replies.front().key == "commands.whitelist.add.failed",
                "duplicate feedback");
        const auto denied = run(book, context, "ban-ip bob shared address");
        require(denied.disconnect.size() == 2 && book.entries().addresses.at("::1").reason == "shared address",
                "only players on the selected address");
        require(!run(book, context, "pardon-ip ::1").replies.front().error && book.entries().addresses.empty(),
                "address pardon");
        require(!run(book, context, "ban Guest002 sample reason").replies.front().error &&
                book.entries().banned.at(uuid("68bd0286-35b1-3433-827b-3f3c14bfc6be").value()).name == "guest002",
                "unseen offline name normalization");
        require(run(book, context, "banlist players").replies.size() == 2 &&
                !run(book, context, "pardon Guest002").replies.front().error && book.entries().banned.empty(),
                "list and pardon");
    }
}

CIRCUIT_TEST("reactor admission reads a published access snapshot and never a pending change") {
    Book book;
    book.configure(true, {});
    const Uuid player{9, 22};
    auto changed = book.entries();
    changed.allowed.emplace(player, "Alice");
    require(book.rejection(player, "::1", false, {}).has_value(), "pending addition invisible");
    require(book.commit(File::allowed, changed) && !book.rejection(player, "::1", false, {}), "addition visible");
    changed.banned.emplace(player, Ban{"Alice", "Server", "example", {}, {}});
    require(book.commit(File::banned, changed) &&
            book.rejection(player, "::1", false, {}).value().contains("example"), "ban before whitelist");
    require(book.rejection(player, "::1", false, {}) == "You are banned from this server\nReason: example",
            "separate lines, not an escaped line break");
}

CIRCUIT_TEST("address bans normalize mapped addresses and honor the signed time zone offset") {
    const auto entries = decode(File::addresses,
        R"([{"ip":"192.0.2.1","source":"alice","created":"2026-12-20 21:40:10 +0000",)"
        R"("expires":"2026-12-21 05:40:11 +0800","reason":"example address"}])");
    require(entries && entries->addresses.size() == 1, "observed ban format");
    const auto& ban = entries->addresses.begin()->second;
    Book book;
    require(book.commit(File::addresses, *entries) && ban.expires == ban.created + 1s &&
            book.check({1, 2}, "::ffff:192.0.2.1", false, ban.created) == Denial::banned_address &&
            book.check({1, 2}, "192.0.2.1", false, *ban.expires) == Denial::none, "expiry and address");
    require(address("2001:0db8::1") == "2001:db8::1" && !address("example.invalid"), "numeric addresses only");
    require(!decode(File::operators, R"([{"uuid":"bad","name":"x","level":4}])"), "invalid operator UUID");
}
} // namespace
} // namespace circuit::test
