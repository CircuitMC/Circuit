// SPDX-License-Identifier: AGPL-3.0-only
#include "access.hpp"
#include <circuit/auth/crypto.hpp>
#include <format>
#include <stdexcept>

namespace circuit::server::access {
namespace {
std::string_view filename(File file) {
    switch (file) {
    case File::operators: return "ops.json";
    case File::allowed: return "whitelist.json";
    case File::banned: return "banned-players.json";
    case File::addresses: return "banned-ips.json";
    case File::settings: return "circuit-access.json";
    }
    throw std::invalid_argument("unknown access file");
}

void install(Lists& current, File file, Lists next) {
    switch (file) {
    case File::operators: current.operators = std::move(next.operators); break;
    case File::allowed: current.allowed = std::move(next.allowed); break;
    case File::banned: current.banned = std::move(next.banned); break;
    case File::addresses: current.addresses = std::move(next.addresses); break;
    case File::settings:
        current.whitelist = next.whitelist;
        current.idle_minutes = next.idle_minutes;
        break;
    }
}
} // namespace

Book::Book(storage::Filesystem& disk, storage::Path root) : disk_(&disk), root_(std::move(root)) {
    for (auto file : {File::operators, File::allowed, File::banned, File::addresses, File::settings}) {
        if (const auto status = reload(file); !status)
            throw std::runtime_error(std::format("{}: {}", filename(file), status.error()));
    }
}

void Book::configure(std::optional<bool> whitelist, std::optional<std::int32_t> idle_minutes) {
    if (whitelist) current_.whitelist = *whitelist;
    if (idle_minutes) current_.idle_minutes = *idle_minutes;
    publish();
}

std::uint8_t Book::level(Uuid player) const {
    const auto op = current_.operators.find(player);
    return op == current_.operators.end() ? 0 : op->second.level;
}

bool Book::listed(Uuid player) const {
    return !current_.whitelist || current_.allowed.contains(player) || current_.operators.contains(player);
}

static Denial evaluate(const Lists& data, Uuid id, std::string_view ip, bool full, Time now) {
    if (const auto it = data.banned.find(id); it != data.banned.end() && it->second.active(now))
        return Denial::banned_player;
    if (data.whitelist && !data.operators.contains(id) && !data.allowed.contains(id)) return Denial::not_listed;
    if (!data.addresses.empty()) {
        const auto key = address(ip);
        if (key) {
            const auto it = data.addresses.find(*key);
            if (it != data.addresses.end() && it->second.active(now)) return Denial::banned_address;
        }
    }
    if (full) {
        const auto op = data.operators.find(id);
        if (op == data.operators.end() || !op->second.bypasses_limit) return Denial::full;
    }
    return Denial::none;
}

void Book::publish() {
    published_.store(std::make_shared<const Lists>(current_));
}

Denial Book::check(Uuid player, std::string_view ip, bool full, Time now) const {
    return evaluate(*published_.load(), player, ip, full, now);
}

std::optional<std::string> Book::rejection(Uuid player, std::string_view ip, bool full, Time now) const {
    const auto snapshot = published_.load();
    const auto ban_text = [](const char* what, const Ban& ban) {
        auto text = std::format("{}\\nReason: {}", what, ban.reason);
        if (ban.expires) text += "\\nExpires: " + date(*ban.expires);
        return text;
    };
    switch (evaluate(*snapshot, player, ip, full, now)) {
    case Denial::banned_player:
        return ban_text("You are banned from this server", snapshot->banned.at(player));
    case Denial::banned_address:
        return ban_text("Your IP address is banned from this server", snapshot->addresses.at(address(ip).value()));
    case Denial::not_listed: return "You are not white-listed on this server!";
    case Denial::full: return "The server is full";
    case Denial::none: return {};
    }
    throw std::logic_error("unknown admission result");
}

storage::Status Book::reload(File file) {
    if (!disk_) return {};
    const auto path = root_ / filename(file);
    if (!disk_->exists(path)) {
        install(current_, file, {});
        publish();
        return {};
    }
    const auto bytes = disk_->read_file(path);
    if (!bytes) return std::unexpected(bytes.error());
    if (bytes->empty()) return std::unexpected("empty access file");
    auto parsed = decode(file, {reinterpret_cast<const char*>(bytes->data()), bytes->size()});
    if (!parsed) return std::unexpected(parsed.error());
    install(current_, file, std::move(*parsed));
    publish();
    return {};
}

storage::Status Book::commit(File file, Lists next) {
    const auto encoded = encode(file, next);
    auto parsed = decode(file, encoded);
    if (!parsed) return std::unexpected(parsed.error());
    if (disk_) {
        const auto path = root_ / filename(file);
        auto stage = path;
        stage += ".pending-";
        for (auto byte : auth::random_bytes(12)) stage += std::format("{:02x}", std::to_integer<unsigned>(byte));
        if (disk_->exists(stage)) return std::unexpected("occupied access staging path");
        if (auto status = disk_->write_file(stage, std::as_bytes(std::span(encoded))); !status) return status;
        if (auto status = disk_->rename(stage, path); !status) {
            (void)disk_->remove(stage);
            return status;
        }
        // Once the rename succeeds the visible file has changed. Report
        // any durability failure without continuing with a divergent list.
        if (auto status = disk_->sync_directory(root_); !status)
            throw std::runtime_error("cannot sync access list directory: " + status.error());
    }
    install(current_, file, std::move(*parsed));
    publish();
    return {};
}
} // namespace circuit::server::access
