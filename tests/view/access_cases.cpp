// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/access.hpp"
#include "../../src/server/access_command.hpp"
#include "../storage/memory_fs.hpp"
#include "../support/check.hpp"
#include <cstdlib>
#include <ctime>
#include <format>
#include <stdexcept>

namespace circuit::test {
namespace {
using namespace server::access;
using namespace std::chrono_literals;

CIRCUIT_TEST("access lists survive restart and a malformed whitelist is empty after a reload") {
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
    const auto why = [](const Book& from, Uuid id, bool full = false) {
        const auto refusal = from.refusal(id, "127.0.0.1", full, {});
        return refusal ? refusal->why : Denial::none;
    };
    require(loaded.entries() == book.entries() && why(loaded, alice) == Denial::none && why(loaded, bob) == Denial::none &&
            why(loaded, {1, 2}) == Denial::not_listed, "whitelist and implicit operator membership");
    require(!loaded.listed(alice), "an operator is not a member of the list itself");
    require(why(loaded, alice, true) == Denial::full, "no implicit bypass");
    auto changed = loaded.entries();
    changed.operators.at(alice).bypasses_limit = true;
    require(loaded.commit(File::operators, changed) &&
            why(loaded, alice, true) == Denial::none, "explicit bypass");
    image.fail_once(image.operations(), "no space");
    require(!loaded.commit(File::allowed, {}) && loaded.listed(bob), "failed write retains previous state");
    const std::string corrupt = "[{";
    require(image.write_file("world/whitelist.json", std::as_bytes(std::span(corrupt))) &&
            !loaded.reload_whitelist() && !loaded.listed(bob), "a broken file admits nobody");
    Context context{"Server", {}, 4, 4, true, true, {}, {}};
    const auto told = run(loaded, context, "whitelist reload");
    require(told.replies.front().key == "commands.whitelist.reloaded" && !told.replies.front().error && !told.warning.empty(),
            "the command still succeeds and the log has the reason");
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
        require(!run(book, context, "whitelist off").recheck_whitelist && run(book, context, "whitelist reload").recheck_whitelist,
                "switching off removes nobody");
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
    require(book.refusal(player, "::1", false, {}).has_value(), "pending addition invisible");
    require(book.commit(File::allowed, changed) && !book.refusal(player, "::1", false, {}), "addition visible");
    changed.banned.emplace(player, Ban{"Alice", "Server", "example", {}, {}});
    require(book.commit(File::banned, changed).has_value(), "ban");
    const auto refusal = book.refusal(player, "::1", false, {});
    require(refusal && refusal->json() == R"({"translate":"multiplayer.disconnect.banned.reason","with":["example"]})",
            "a ban counts before the whitelist, with its reason");
}

CIRCUIT_TEST("address bans normalize mapped addresses and honor the signed time zone offset") {
    const auto entries = decode(File::addresses,
        R"([{"ip":"192.0.2.1","source":"alice","created":"2026-12-20 21:40:10 +0000",)"
        R"("expires":"2026-12-21 05:40:11 +0800","reason":"example address"}])");
    require(entries && entries->addresses.size() == 1, "observed ban format");
    const auto& ban = entries->addresses.begin()->second;
    Book book;
    require(book.commit(File::addresses, *entries) && ban.expires == ban.created + 1s &&
            book.refusal({1, 2}, "::ffff:192.0.2.1", false, ban.created)->why == Denial::banned_address &&
            !book.refusal({1, 2}, "192.0.2.1", false, *ban.expires), "expiry and address");
    require(address("2001:0db8::1") == "2001:db8::1" && !address("example.invalid"), "numeric addresses only");
}
struct TimeZone {
    std::optional<std::string> old;
    explicit TimeZone(const char* name) {
        if (const char* now = std::getenv("TZ")) old = now;
        ::setenv("TZ", name, 1);
        ::tzset();
    }
    ~TimeZone() {
        if (old) ::setenv("TZ", old->c_str(), 1);
        else ::unsetenv("TZ");
        ::tzset();
    }
};

void put(MemoryFilesystem& disk, const char* file, std::string_view text) {
    require(disk.write_file(std::filesystem::path("server") / file, std::as_bytes(std::span(text))).has_value(), file);
}
std::string get(const MemoryFilesystem& disk, const char* file) {
    const auto bytes = disk.read_file(std::filesystem::path("server") / file).value();
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}
constexpr auto alice_id = "40f5db53-a47a-33ee-b1f6-db0e20deded4";

CIRCUIT_TEST("operator files read the recorded oddities and are written in the official layout") {
    MemoryFilesystem disk;
    require(disk.create_directories("server").has_value(), "directory");
    const auto level = [&](std::string_view entry) {
        put(disk, "ops.json", std::format(R"([{{"uuid":"{}","name":"alice"{}}}])", alice_id, entry));
        return int(Book(disk, "server").level(uuid(alice_id).value()));
    };
    require(level(R"(,"level":2)") == 2 && level(R"(,"level":"2")") == 2 && !level("") &&
            level(R"(,"level":2.5)") == 2 && !level(R"(,"level":-1)") && level(R"(,"level":2,"bypassesPlayerLimit":"yes")") == 2 &&
            level(R"(,"level":7)") == 4, "a number in a string counts, a missing level is 0 and 7 acts as 4");
    Book seven(disk, "server");
    seven.settle();
    require(get(disk, "ops.json") == std::format("[\n  {{\n    \"uuid\": \"{}\",\n    \"name\": \"alice\",\n    \"level\": 7,\n"
                                                 "    \"bypassesPlayerLimit\": false\n  }}\n]", alice_id), "7 stays in the file");
    put(disk, "whitelist.json", std::format(R"([{{"uuid":"{}","name":"it's <a>"}}])", alice_id));
    put(disk, "banned-ips.json", R"([{"ip":"/10.0.0.2"},{"ip":"example.invalid"},{"ip":""}])");
    {
        Book book(disk, "server");
        book.settle();
        auto lists = book.entries();
        require(book.commit(File::allowed, std::move(lists)).has_value(), "write");
        require(get(disk, "whitelist.json").contains(R"("name": "it\u0027s \u003ca\u003e")"), "escapes as in the official file");
        const auto kept = get(disk, "banned-ips.json");
        require(kept.contains("/10.0.0.2") && kept.contains("example.invalid"), "text that is no address stays");
    }
    for (auto file : {"banned-players.json", "usercache.json"})
        require(get(disk, file) == "[]", "all files exist after the first start");
    put(disk, "ops.json", std::format(R"([{{"uuid":"{0}","name":"a","level":2}},{{"uuid":"{0}","name":"a","level":3}}])", alice_id));
    require(Book(disk, "server").level(uuid(alice_id).value()) == 3, "the last of two entries");
    for (auto dropped : {R"([{"name":"alice","level":4}])", R"([{"uuid":"40f5db53-a47a-33ee-b1f6-db0e20deded4","level":4}])",
                          R"([{"uuid":"40f5db53a47a33eeb1f6db0e20deded4","name":"alice","level":4}])", ""}) {
        put(disk, "ops.json", dropped);
        Book book(disk, "server");
        book.settle();
        require(book.warnings().empty() && book.entries().operators.empty() && get(disk, "ops.json") == "[]", "dropped in silence");
    }
    for (auto broken : {"[{", "{}", "null", "[1]", R"([{"uuid":"40f5db53-a47a-33ee-b1f6-db0e20deded4","name":"alice","level":true}])"}) {
        put(disk, "ops.json", broken);
        Book book(disk, "server");
        require(book.warnings().size() == 1 && book.warnings().front().starts_with("Failed to load operators list: "), "reported");
        book.settle();
        require(get(disk, "ops.json") == "[]", "and replaced");
    }
}

CIRCUIT_TEST("rewriting operator names cannot leave an unreadable list for the next start") {
    MemoryFilesystem disk;
    disk.create_directories("server").value();
    std::string original = "[";
    const std::string name(32767, '&'); // six bytes each in the official layout
    for (std::uint64_t i = 1; i <= 86; ++i) {
        if (i > 1) original += ',';
        original += std::format(R"({{"uuid":"{}","name":"{}","level":4}})", Uuid{1, i}.text(), name);
    }
    original += ']';
    put(disk, "ops.json", original);
    Book book(disk, "server");
    require(book.entries().operators.size() == 86, "the compact input fits");
    bool stopped = false;
    try { book.settle(); } catch (const std::runtime_error&) { stopped = true; }
    require(stopped && get(disk, "ops.json") == original, "the original file stays intact");
}

CIRCUIT_TEST("a broken whitelist starts empty and stays on disk while a broken ban list stops the start") {
    for (auto file : {"whitelist.json", "banned-players.json", "banned-ips.json"}) {
        MemoryFilesystem disk;
        require(disk.create_directories("server").has_value(), "directory");
        put(disk, file, "[{");
        bool stopped = false;
        try {
            Book book(disk, "server");
            book.settle();
            require(book.warnings().size() == 1 && book.entries().allowed.empty(), "reported");
        } catch (const std::runtime_error&) { stopped = true; }
        require(stopped == (std::string_view(file) != "whitelist.json") && get(disk, file) == "[{", "the file is untouched");
    }
}

CIRCUIT_TEST("ban entries take the official defaults and refusals speak the server's time zone") {
    const TimeZone zone("Europe/London");
    const Time now = std::chrono::sys_days(std::chrono::year{2026} / 12 / 24) + 4h + 36min + 53s;
    const auto bans = decode(File::banned, std::format(R"([{{"uuid":"{}","name":"bob","created":"soon","expires":"never"}}])", alice_id), now);
    require(bans && encode(File::banned, *bans) == std::format("[\n  {{\n    \"uuid\": \"{}\",\n    \"name\": \"bob\",\n"
            "    \"created\": \"2026-12-24 04:36:53 +0000\",\n    \"source\": \"(Unknown)\",\n    \"expires\": \"forever\",\n"
            "    \"reason\": \"Banned by an operator.\"\n  }}\n]", alice_id), "recorded defaults and layout");
    const auto until = R"({"created":"2024-01-02 03:04:05 +0000","source":"S","expires":"2050-06-07 09:09:10 +0100","reason":"r")";
    const auto addresses = decode(File::addresses, "[" + std::string(until) + R"(,"ip":"127.0.0.1"}])", now);
    require(addresses && encode(File::addresses, *addresses).contains("\"expires\": \"2050-06-07 09:09:10 +0100\""), "summer time");
    Book book;
    require(book.commit(File::addresses, *addresses).has_value(), "ban");
    require(book.refusal({1, 2}, "127.0.0.1", false, now)->json() ==
            R"({"translate":"multiplayer.disconnect.banned_ip.reason","with":["r"],"extra":[{"translate":)"
            R"("multiplayer.disconnect.banned_ip.expiration","with":["2050-06-07 at 09:09:10 BST"]}]})", "recorded text");
    Refusal quoted{Denial::banned_player, "say \"no\"\n", {}};
    require(quoted.json() == R"({"translate":"multiplayer.disconnect.banned.reason","with":["say \"no\"\n"]})", "escaped reason");
    quoted.reason.assign(1 << 20, 'x');
    require(quoted.json().size() < 200, "bounded reason");
}

CIRCUIT_TEST("admission checks the ban, the whitelist, the address and the limit in the recorded order") {
    Book book;
    book.configure(true, {});
    const Uuid player{3, 4};
    auto lists = book.entries();
    lists.banned.emplace(player, Ban{"p5", "Server", "x", {}, {}});
    lists.addresses.emplace("127.0.0.1", Ban{"127.0.0.1", "Server", "y", {}, {}});
    require(book.commit(File::banned, lists) && book.commit(File::addresses, lists), "bans");
    const auto why = [&] {
        const auto refusal = book.refusal(player, "127.0.0.1", true, {});
        return refusal ? refusal->why : Denial::none;
    };
    require(why() == Denial::banned_player, "ban");
    require(book.commit(File::banned, {}) && why() == Denial::not_listed, "whitelist");
    book.configure(false, {});
    require(why() == Denial::banned_address, "address");
    require(book.commit(File::addresses, {}) && why() == Denial::full, "limit");
}

CIRCUIT_TEST("a cache of names that cannot be synced is reported and written again") {
    MemoryFilesystem disk;
    require(disk.create_directories("server").has_value(), "directory");
    const Time now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    Book book(disk, "server");
    book.settle();
    book.remember({5, 6}, "Bob", now);
    for (std::size_t step = 0; step < 3; ++step) {
        disk.fail_once(disk.operations() + step, "disk error");
        bool threw = false;
        try {
            require(!book.save_names().has_value(), "the failure is reported");
        } catch (const std::exception&) {
            threw = true;
        }
        require(!threw, "a lost cache of names ends nothing");
        const auto files = disk.list("server").value();
        for (const auto& name : files) require(!name.contains(".pending-"), "no staging file stays");
    }
    require(book.save_names().has_value() && get(disk, "usercache.json").contains("Bob"), "the next save writes it");
}

CIRCUIT_TEST("a background name cache failure leaves later names for a fresh write") {
    MemoryFilesystem disk;
    disk.create_directories("server").value();
    Book book(disk, "server");
    book.settle();
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    book.remember({5, 6}, "Bob", now);
    disk.fail_once(disk.operations() + 2, "directory sync failed");
    book.save_names(true).value();
    book.remember({7, 8}, "alice", now);
    auto status = book.save_names();
    require(!status && status.error().contains("directory sync failed"), "collect the earlier error");
    book.save_names().value();
    const auto saved = get(disk, "usercache.json");
    require(saved.contains("Bob") && saved.contains("alice"), "both names saved");
}

CIRCUIT_TEST("shutdown writes the latest names even when the previous background write failed") {
    struct Disk : MemoryFilesystem {
        bool throw_once{};
        Status write_file(const Path& path, std::span<const std::byte> bytes) override {
            if (throw_once) {
                throw_once = false;
                throw std::runtime_error("first write failed");
            }
            return MemoryFilesystem::write_file(path, bytes);
        }
    };
    for (bool throws : {false, true}) {
        Disk disk;
        disk.create_directories("server").value();
        Book book(disk, "server");
        book.settle();
        const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
        book.remember({5, 6}, "Bob", now);
        if (throws) disk.throw_once = true;
        else disk.fail_once(disk.operations(), "first write failed");
        book.save_names(true).value();
        book.remember({7, 8}, "Alice", now);
        const auto status = book.save_names();
        require(!status && status.error().contains("first write failed"), "the earlier error is reported");
        auto image = disk.crashed();
        Book loaded(image, "server");
        require(loaded.known("Bob", now) && loaded.known("Alice", now), "both names survive without another save");
    }
}

CIRCUIT_TEST("lists left in another directory are named unless they are empty") {
    MemoryFilesystem disk;
    require(disk.create_directories("server").has_value(), "directory");
    require(occupied(disk, "server").empty(), "no files");
    put(disk, "ops.json", "[]");
    put(disk, "whitelist.json", "[ \n]");
    put(disk, "banned-players.json", R"([{"uuid":"40f5db53-a47a-33ee-b1f6-db0e20deded4","name":"Bob"}])");
    put(disk, "banned-ips.json", "[{");
    put(disk, "usercache.json", R"([{"name":"Bob"}])");
    require(occupied(disk, "server") == std::vector<std::string>{"banned-players.json", "banned-ips.json"},
            "an entry or broken text counts, a cache of names does not");
}

CIRCUIT_TEST("players seen before are found offline by their last spelling for one month") {
    MemoryFilesystem disk;
    require(disk.create_directories("server").has_value(), "directory");
    const Time now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    const Uuid bob{5, 6};
    {
        Book book(disk, "server");
        book.settle();
        book.remember({7, 8}, "alice", now);
        book.remember(bob, "Bob", now);
        book.remember({7, 8}, "alice", now);
        require(book.save_names().has_value(), "write");
    }
    require(get(disk, "usercache.json").starts_with(R"([{"name":"alice","uuid":"00000000-0000-0007-0000-000000000008","expiresOn":")"),
            "most recent first");
    Book book(disk, "server");
    Context context{"Server", now, 4, 3, true, false, {}, {}};
    require(!run(book, context, "op bob").replies.front().error && book.level(bob) == 3 && book.entries().operators.at(bob).name == "Bob",
            "no lookup for a known name, also with verified logins");
    require(run(book, context, "op stranger").replies.front().key == "argument.player.unknown", "others stay unknown");
    book.remember({9, 9}, "BOB", now);
    require(run(book, context, "deop Bob").replies.front().arguments.front() == "Bob" && !book.level(bob), "the entry of the list itself");
    require(book.known("BOB", now)->uuid == Uuid{9, 9} && book.known("Bob", now)->uuid == bob, "letter case tells offline players apart");
    require(!book.known("bob", now + std::chrono::days(32)), "expired");
    for (int i = 0; i < 1200; ++i) book.remember({20, static_cast<std::uint64_t>(i)}, std::format("p{}", i), now);
    require(!book.known("p100", now) && book.known("p1199", now) && book.known("p200", now), "bounded memory");
}

CIRCUIT_TEST("the whitelist switch and idle minutes go to an outside owner when there is one") {
    MemoryFilesystem disk;
    require(disk.create_directories("server").has_value(), "directory");
    std::vector<std::pair<bool, int>> stored;
    bool works = true;
    Book book(disk, "server", {.external = [&](bool on, std::int32_t minutes) -> storage::Status {
        if (!works) return std::unexpected("read-only");
        stored.emplace_back(on, minutes);
        return {};
    }});
    book.settle();
    Context context{"Server", {}, 4, 4, true, true, {}, {}};
    require(!run(book, context, "whitelist on").replies.front().error && !run(book, context, "setidletimeout 9").replies.front().error &&
            stored == std::vector<std::pair<bool, int>>{{true, 0}, {true, 9}}, "both values each time");
    require(!disk.exists("server/circuit-access.json"), "no second copy");
    works = false;
    require(run(book, context, "whitelist off").replies.front().error && book.entries().whitelist, "a failed write changes nothing");
}
} // namespace
} // namespace circuit::test
