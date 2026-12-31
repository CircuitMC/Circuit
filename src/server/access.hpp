// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/codec.hpp>
#include <circuit/storage/filesystem.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::server::access {

using Time = std::chrono::sys_seconds;
using Uuid = protocol::Uuid;
inline constexpr std::size_t max_file_bytes = 16 * 1024 * 1024;

struct Operator {
    std::string name;
    // As written in the file. Above 4 it counts as 4.
    std::int32_t level{4};
    bool bypasses_limit{};
    bool operator==(const Operator&) const = default;
};
struct Ban {
    std::string name, source, reason;
    Time created;
    std::optional<Time> expires;
    [[nodiscard]] bool active(Time now) const { return !expires || *expires > now; }
    bool operator==(const Ban&) const = default;
};
struct Lists {
    std::map<Uuid, Operator> operators;
    std::map<Uuid, std::string> allowed;
    std::map<Uuid, Ban> banned;
    std::map<std::string, Ban, std::less<>> addresses;
    bool whitelist{};
    std::int32_t idle_minutes{};
    bool operator==(const Lists&) const = default;
};
enum class File { operators, allowed, banned, addresses, settings };
enum class Denial { none, banned_player, not_listed, banned_address, full };

// Why a login is refused, with the values the client's text needs.
struct Refusal {
    Denial why{};
    std::string reason{};
    std::optional<Time> expires{};
    // The translation key and the complete JSON text component.
    [[nodiscard]] std::string_view key() const;
    [[nodiscard]] std::string json() const;
};

// A player who has joined before, for commands that name someone offline.
struct KnownName {
    std::string name;
    Uuid uuid;
    Time expires;
    bool operator==(const KnownName&) const = default;
};

struct Settings {
    // Stores the whitelist switch and the idle minutes in place of
    // circuit-access.json, which is then neither read nor written.
    using Sink = std::function<storage::Status(bool, std::int32_t)>;
    Sink external{};
};

[[nodiscard]] std::optional<std::string> address(std::string_view text);
[[nodiscard]] std::optional<Uuid> uuid(std::string_view text);
[[nodiscard]] std::string date(Time time);
// As in a refusal: the server's time zone by its short name.
[[nodiscard]] std::string spoken_date(Time time);
// Entries that name nobody are dropped and missing fields get the official
// defaults. Text that is no list of entries is an error.
[[nodiscard]] std::expected<Lists, std::string> decode(File, std::string_view json, Time now = {});
[[nodiscard]] std::vector<KnownName> decode_names(std::string_view json, Time now);
[[nodiscard]] std::string encode(std::span<const KnownName> names);
[[nodiscard]] std::string encode(File, const Lists&);

// Simulation-thread owner. Publish a changed list only after persisting
// that file.
class Book {
public:
    static constexpr std::size_t max_known = 1000;

    Book() = default;
    // A broken operator list or whitelist is reported and starts empty. A
    // broken ban list throws, because an empty one would admit the banned.
    Book(storage::Filesystem& disk, storage::Path root, Settings settings = {});
    [[nodiscard]] const Lists& entries() const { return current_; }
    [[nodiscard]] const std::vector<std::string>& warnings() const { return warnings_; }
    // Creates missing files and writes back what reading them changed.
    void settle();
    [[nodiscard]] std::uint8_t level(Uuid player) const;
    // Membership alone. Neither the switch nor operators count.
    [[nodiscard]] bool listed(Uuid player) const { return current_.allowed.contains(player); }
    // Called on PACE reactors and on admission. No reference into the
    // mutable simulation-thread lists survives this call.
    // Unverified UUIDs outside a loopback listener get no operator exemptions.
    [[nodiscard]] std::optional<Refusal> refusal(Uuid, std::string_view ip, bool full, Time now,
                                                 bool allow_operator = true) const;
    // A file that cannot be read leaves the whitelist empty.
    [[nodiscard]] storage::Status reload_whitelist();
    [[nodiscard]] storage::Status commit(File file, Lists next);
    // Configuration-file values can override the saved console settings.
    void configure(std::optional<bool> whitelist, std::optional<std::int32_t> idle_minutes);

    // Most recent first. Kept in memory until save_names(), which reports a
    // failure and tries again when next called. Losing names is no reason to stop.
    void remember(Uuid player, std::string_view name, Time now);
    [[nodiscard]] const KnownName* known(std::string_view name, Time now) const;
    [[nodiscard]] storage::Status save_names(bool background = false);

private:
    storage::Filesystem* disk_{};
    storage::Path root_;
    Settings settings_;
    Lists current_;
    std::vector<KnownName> names_;
    bool names_changed_{};
    std::future<storage::Status> saving_names_;
    std::vector<std::string> warnings_;
    std::atomic<std::shared_ptr<const Lists>> published_{std::make_shared<const Lists>()};
    [[nodiscard]] std::expected<std::string, std::string> read(std::string_view name) const;
    [[nodiscard]] storage::Status replace(std::string_view name, std::string_view text);
    void load(File file);
    void publish();
};
// Access files in `dir` that hold something. Naming them tells an operator
// that a server with its lists elsewhere does not read these.
[[nodiscard]] std::vector<std::string> occupied(const storage::Filesystem& disk, const storage::Path& dir);
} // namespace circuit::server::access
