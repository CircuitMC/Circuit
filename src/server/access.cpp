// SPDX-License-Identifier: AGPL-3.0-only
#include "access.hpp"
#include "wire.hpp"
#include <circuit/auth/crypto.hpp>
#include <algorithm>
#include <format>
#include <stdexcept>
#include <utility>

namespace circuit::server::access {
namespace {
constexpr std::string_view names_file = "usercache.json";
constexpr File lists[]{File::operators, File::allowed, File::banned, File::addresses};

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

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }
} // namespace

Book::Book(storage::Filesystem& disk, storage::Path root, Settings settings)
    : disk_(&disk), root_(std::move(root)), settings_(std::move(settings)) {
    for (const auto file : lists) load(file);
    if (!settings_.external) load(File::settings);
    if (const auto text = read(names_file)) {
        names_ = decode_names(*text, std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
        if (names_.size() > max_known) names_.resize(max_known);
    }
    publish();
}

std::expected<std::string, std::string> Book::read(std::string_view name) const {
    const auto path = root_ / name;
    if (!disk_ || !disk_->exists(path)) return std::string{};
    const auto bytes = disk_->read_file(path);
    if (!bytes) return std::unexpected(bytes.error());
    return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

void Book::load(File file) {
    const auto name = filename(file);
    const auto text = read(name);
    if (!text) throw std::runtime_error(std::format("{}: {}", name, text.error()));
    // An empty file is an empty list. The settings are not a list.
    if (text->empty() && (file != File::settings || !disk_->exists(root_ / name))) return;
    auto parsed = decode(file, *text, std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
    if (parsed) return install(current_, file, std::move(*parsed));
    if (file == File::operators) warnings_.push_back("Failed to load operators list: " + parsed.error());
    else if (file == File::allowed) warnings_.push_back("Failed to load white-list: " + parsed.error());
    else throw std::runtime_error(std::format("{}: {}", name, parsed.error()));
}

void Book::settle() {
    if (!disk_) return;
    for (const auto file : lists) {
        const auto text = encode(file, current_);
        const auto old = read(filename(file));
        if (old && *old == text) continue;
        // An official server leaves a whitelist it could not read as it was.
        if (file == File::allowed && disk_->exists(root_ / filename(file))) continue;
        if (const auto status = replace(filename(file), text); !status)
            throw std::runtime_error(std::format("{}: {}", filename(file), status.error()));
    }
    names_changed_ = names_changed_ || !disk_->exists(root_ / names_file);
    if (const auto status = save_names(); !status) warnings_.push_back(status.error());
}

void Book::configure(std::optional<bool> whitelist, std::optional<std::int32_t> idle_minutes) {
    if (whitelist) current_.whitelist = *whitelist;
    if (idle_minutes) current_.idle_minutes = *idle_minutes;
    publish();
}

std::uint8_t Book::level(Uuid player) const {
    const auto op = current_.operators.find(player);
    return op == current_.operators.end() ? 0 : static_cast<std::uint8_t>(std::clamp(op->second.level, 0, 4));
}

void Book::publish() {
    published_.store(std::make_shared<const Lists>(current_));
}

std::optional<Refusal> Book::refusal(Uuid id, std::string_view ip, bool full, Time now, bool allow_operator) const {
    const auto snapshot = published_.load();
    const auto& data = *snapshot;
    if (const auto it = data.banned.find(id); it != data.banned.end() && it->second.active(now))
        return Refusal{Denial::banned_player, it->second.reason, it->second.expires};
    const auto op = allow_operator ? data.operators.find(id) : data.operators.end();
    if (data.whitelist && op == data.operators.end() && !data.allowed.contains(id)) return Refusal{Denial::not_listed};
    if (!data.addresses.empty()) {
        if (const auto key = address(ip)) {
            const auto it = data.addresses.find(*key);
            if (it != data.addresses.end() && it->second.active(now))
                return Refusal{Denial::banned_address, it->second.reason, it->second.expires};
        }
    }
    if (full && (op == data.operators.end() || !op->second.bypasses_limit)) return Refusal{Denial::full};
    return {};
}

std::string_view Refusal::key() const {
    switch (why) {
    case Denial::banned_player: return "multiplayer.disconnect.banned.reason";
    case Denial::banned_address: return "multiplayer.disconnect.banned_ip.reason";
    case Denial::not_listed: return "multiplayer.disconnect.not_whitelisted";
    case Denial::full: return "multiplayer.disconnect.server_full";
    case Denial::none: break;
    }
    throw std::logic_error("no refusal");
}

std::string Refusal::json() const {
    auto text = std::format(R"({{"translate":"{}")", key());
    if (why == Denial::banned_player || why == Denial::banned_address) {
        // A file can hold a longer reason than the packet.
        constexpr std::string_view cut = "...";
        const auto shown = json_escape(reason);
        text += std::format(R"(,"with":["{}"])", shown.size() > 16384 ? cut : std::string_view(shown));
        if (expires)
            text += std::format(R"(,"extra":[{{"translate":"multiplayer.disconnect.{}.expiration","with":["{}"]}}])",
                                why == Denial::banned_player ? "banned" : "banned_ip", json_escape(spoken_date(*expires)));
    }
    return text + '}';
}

storage::Status Book::reload_whitelist() {
    if (!disk_) return {};
    const auto text = read(filename(File::allowed));
    auto parsed = !text ? std::unexpected(text.error()) :
                  text->empty() ? std::expected<Lists, std::string>{} : decode(File::allowed, *text);
    auto status = parsed ? storage::Status{} : std::unexpected(parsed.error());
    install(current_, File::allowed, parsed ? std::move(*parsed) : Lists{});
    publish();
    return status;
}

// Puts the file in its place without making that durable.
static storage::Status place(storage::Filesystem& disk, const storage::Path& path, std::string_view text) {
    // Escaping and indentation can make a readable list too big to reopen.
    if (text.size() > max_file_bytes) return std::unexpected("the file is too large");
    auto stage = path;
    stage += ".pending-";
    for (auto byte : auth::random_bytes(12)) stage += std::format("{:02x}", std::to_integer<unsigned>(byte));
    if (disk.exists(stage)) return std::unexpected("occupied access staging path");
    auto status = disk.write_file(stage, std::as_bytes(std::span(text)));
    if (status) status = disk.rename(stage, path);
    if (!status) (void)disk.remove(stage);
    return status;
}

storage::Status Book::replace(std::string_view name, std::string_view text) {
    if (auto status = place(*disk_, root_ / name, text); !status) return status;
    // Once the rename succeeds the visible file has changed. Report
    // any durability failure without continuing with a divergent list.
    if (auto status = disk_->sync_directory(root_); !status)
        throw std::runtime_error("cannot sync access list directory: " + status.error());
    return {};
}

storage::Status Book::commit(File file, Lists next) {
    if (file == File::settings && settings_.external) {
        if (auto status = settings_.external(next.whitelist, next.idle_minutes); !status) return status;
    } else {
        const auto encoded = encode(file, next);
        auto parsed = decode(file, encoded);
        if (!parsed) return std::unexpected(parsed.error());
        if (disk_)
            if (auto status = replace(filename(file), encoded); !status) return status;
        next = std::move(*parsed);
    }
    install(current_, file, std::move(next));
    publish();
    return {};
}

void Book::remember(Uuid player, std::string_view name, Time now) {
    using namespace std::chrono;
    // One calendar month, as in the official cache.
    const auto day = floor<days>(now);
    auto date = year_month_day(day) + months(1);
    if (!date.ok()) date = date.year() / date.month() / last;
    const Time expires = sys_days(date) + (now - day);
    std::erase_if(names_, [&](const KnownName& entry) { return entry.uuid == player || entry.name == name || entry.expires <= now; });
    names_.insert(names_.begin(), KnownName{std::string(name), player, expires});
    if (names_.size() > max_known) names_.pop_back();
    names_changed_ = true;
}

const KnownName* Book::known(std::string_view name, Time now) const {
    const auto same = [](char a, char b) { return lower(a) == lower(b); };
    const KnownName* found = nullptr;
    for (const auto& entry : names_) {
        if (entry.expires <= now || !std::ranges::equal(entry.name, name, same)) continue;
        // Offline names that differ only by case are different players.
        if (entry.name == name) return &entry;
        if (!found) found = &entry;
    }
    return found;
}

storage::Status Book::save_names(bool background) try {
    storage::Status previous;
    if (saving_names_.valid()) {
        if (background && saving_names_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
        try {
            previous = saving_names_.get();
        } catch (const std::exception& error) {
            previous = std::unexpected(std::format("cannot save {}: {}", names_file, error.what()));
        }
        if (!previous) {
            names_changed_ = true;
            // Shutdown has no later save. Write the latest names here and
            // still report the earlier failure to the operator.
            if (background) return previous;
        }
    }
    if (!disk_ || !names_changed_) return previous;
    auto write = [disk = disk_, root = root_, names = names_]() -> storage::Status {
        auto status = place(*disk, root / names_file, encode(names));
        if (status) status = disk->sync_directory(root);
        if (!status) return std::unexpected(std::format("cannot save {}: {}", names_file, status.error()));
        return {};
    };
    if (background) saving_names_ = std::async(std::launch::async, std::move(write));
    else if (auto status = write(); !status) {
        if (!previous) return std::unexpected(previous.error() + "\n" + status.error());
        return status;
    }
    names_changed_ = false;
    return previous;
} catch (const std::exception& error) {
    names_changed_ = true;
    return std::unexpected(std::format("cannot save {}: {}", names_file, error.what()));
}

std::vector<std::string> occupied(const storage::Filesystem& disk, const storage::Path& dir) {
    std::vector<std::string> found;
    for (const auto file : {File::operators, File::allowed, File::banned, File::addresses, File::settings}) {
        const auto path = dir / filename(file);
        if (!disk.exists(path)) continue;
        const auto bytes = disk.read_file(path);
        // Lists without entries lose nothing. What cannot be read may.
        if (bytes) {
            const std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
            if (text.find_first_not_of("[] \t\r\n") == std::string_view::npos) continue;
        }
        found.emplace_back(filename(file));
    }
    return found;
}
} // namespace circuit::server::access
