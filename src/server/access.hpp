// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/codec.hpp>
#include <circuit/storage/filesystem.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string_view>

namespace circuit::server::access {

using Time = std::chrono::sys_seconds;
using Uuid = protocol::Uuid;
struct Operator {
    std::string name;
    std::uint8_t level{4};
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

[[nodiscard]] std::optional<std::string> address(std::string_view text);
[[nodiscard]] std::optional<Uuid> uuid(std::string_view text);
[[nodiscard]] std::string date(Time time);
[[nodiscard]] std::expected<Lists, std::string> decode(File, std::string_view json);
[[nodiscard]] std::string encode(File, const Lists&);

// Simulation-thread owner. Publish a changed list only after persisting
// that file. A reload cannot discard the last valid list on a parse error.
class Book {
public:
    Book() = default;
    Book(storage::Filesystem& disk, storage::Path root);
    [[nodiscard]] const Lists& entries() const { return current_; }
    [[nodiscard]] std::uint8_t level(Uuid player) const;
    [[nodiscard]] bool listed(Uuid player) const;
    [[nodiscard]] Denial check(Uuid, std::string_view ip, bool full, Time now) const;
    // Called on PACE reactors and on admission. No reference into the
    // mutable simulation-thread lists survives this call.
    [[nodiscard]] std::optional<std::string> rejection(Uuid, std::string_view ip, bool full, Time now) const;
    [[nodiscard]] storage::Status reload(File file);
    [[nodiscard]] storage::Status commit(File file, Lists next);
    // Configuration-file values can override the saved console settings.
    void configure(std::optional<bool> whitelist, std::optional<std::int32_t> idle_minutes);

private:
    storage::Filesystem* disk_{};
    storage::Path root_;
    Lists current_;
    std::atomic<std::shared_ptr<const Lists>> published_{std::make_shared<const Lists>()};
    void publish();
};
} // namespace circuit::server::access
