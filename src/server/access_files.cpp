// SPDX-License-Identifier: AGPL-3.0-only
#include "access.hpp"
#include "wire.hpp"
#include <circuit/auth.hpp>
#include <circuit/auth/json.hpp>
#include <arpa/inet.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <ctime>
#include <format>
#include <stdexcept>

namespace circuit::server::access {
namespace {
using namespace std::chrono;
using auth::Json;

int digits(std::string_view value) {
    int result{};
    if (value.empty() || value.find_first_not_of("0123456789") != value.npos ||
        std::from_chars(value.begin(), value.end(), result).ec != std::errc{}) return -1;
    return result;
}

std::optional<Time> parse_time(std::string_view text) {
    if (text.size() != 25 || text[4] != '-' || text[7] != '-' || text[10] != ' ' || text[13] != ':' ||
        text[16] != ':' || text[19] != ' ' || (text[20] != '-' && text[20] != '+')) return {};
    const int y = digits(text.substr(0, 4)), m = digits(text.substr(5, 2)), d = digits(text.substr(8, 2));
    const int hh = digits(text.substr(11, 2)), mm = digits(text.substr(14, 2)), ss = digits(text.substr(17, 2));
    const int oh = digits(text.substr(21, 2)), om = digits(text.substr(23, 2));
    if (y < 1 || m < 1 || d < 1 || hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 59 ||
        oh < 0 || oh > 23 || om < 0 || om > 59) return {};
    const auto day = year{y} / m / d;
    if (!day.ok()) return {};
    const auto offset = minutes(oh * 60 + om) * (text[20] == '+' ? 1 : -1);
    return sys_days(day) + hours(hh) + minutes(mm) + seconds(ss) - offset;
}

std::string format_local(Time time, const char* pattern) {
    const std::time_t value = time.time_since_epoch().count();
    std::tm local{};
    char out[128]{};
    if (!::localtime_r(&value, &local) || !std::strftime(out, sizeof(out), pattern, &local))
        throw std::runtime_error("cannot format the local time");
    return out;
}

// The official files also escape what has a meaning in HTML.
std::string literal(std::string_view value) {
    std::string text = "\"";
    for (const char c : json_escape(value)) {
        if (std::string_view("<>&='").contains(c)) text += std::format("\\u{:04x}", static_cast<unsigned>(c));
        else text += c;
    }
    return text + '"';
}

bool usable(std::string_view text) { return text.size() <= 32767 && protocol::utf16_units(text); }

// Strings that hold a number count as that number. Fractions are cut off.
std::optional<int> integer(const Json* value) {
    if (!value) return {};
    double n{};
    if (value->kind() == Json::Kind::number) n = value->as_number();
    else if (value->kind() == Json::Kind::string) {
        const auto& text = value->as_string();
        const auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
        if (ec != std::errc{} || p != text.data() + text.size()) return {};
    } else return {};
    if (!(n >= INT32_MIN && n <= INT32_MAX)) return {};
    return static_cast<int>(n);
}

Ban penalty(const Json& item, std::string name, Time now) {
    const auto text = [&](std::string_view key, std::string_view fallback) {
        const auto* value = item.string(key);
        return value && usable(*value) ? *value : std::string(fallback);
    };
    const auto time = [&](std::string_view key) {
        const auto* value = item.string(key);
        return value ? parse_time(*value) : std::nullopt;
    };
    // A date that cannot be read means now, or no end.
    return {std::move(name), text("source", "(Unknown)"), text("reason", "Banned by an operator."),
            time("created").value_or(now), time("expires")};
}
} // namespace

std::string date(Time time) { return format_local(time, "%Y-%m-%d %H:%M:%S %z"); }
std::string spoken_date(Time time) { return format_local(time, "%Y-%m-%d at %H:%M:%S %Z"); }

std::optional<std::string> address(std::string_view text) {
    if (text.empty() || text.size() >= INET6_ADDRSTRLEN || text.contains('\0')) return {};
    const std::string value(text);
    in6_addr ip6{};
    in_addr ip4{};
    char out[INET6_ADDRSTRLEN]{};
    if (inet_pton(AF_INET6, value.c_str(), &ip6) == 1) {
        if (IN6_IS_ADDR_V4MAPPED(&ip6)) {
            if (inet_ntop(AF_INET, &ip6.s6_addr[12], out, sizeof(out))) return out;
        } else if (inet_ntop(AF_INET6, &ip6, out, sizeof(out))) return out;
    } else if (inet_pton(AF_INET, value.c_str(), &ip4) == 1 && inet_ntop(AF_INET, &ip4, out, sizeof(out))) return out;
    return {};
}

std::optional<Uuid> uuid(std::string_view text) {
    if (text.size() != 36 || text[8] != '-' || text[13] != '-' || text[18] != '-' || text[23] != '-') return {};
    std::string compact(text);
    std::erase(compact, '-');
    if (compact.size() != 32) return {};
    Uuid value{};
    const auto* p = compact.data();
    const auto high = std::from_chars(p, p + 16, value.high, 16);
    const auto low = std::from_chars(p + 16, p + 32, value.low, 16);
    if (high.ec != std::errc{} || low.ec != std::errc{} || high.ptr != p + 16 || low.ptr != p + 32 || value == Uuid{})
        return {};
    return value;
}

std::expected<Lists, std::string> decode(File file, std::string_view text, Time now) {
    if (text.size() > 16 * 1024 * 1024) return std::unexpected("the file is too large");
    const auto root = Json::parse(text, 16);
    if (!root) return std::unexpected(root.error());
    Lists result;
    if (file == File::settings) {
        const auto* flag = root->kind() == Json::Kind::object ? root->find("white-list") : nullptr;
        const auto timeout = flag ? integer(root->find("player-idle-timeout")) : std::nullopt;
        if (!flag || flag->kind() != Json::Kind::boolean || !timeout || *timeout < 0) return std::unexpected("invalid settings");
        result.whitelist = flag->as_bool();
        result.idle_minutes = *timeout;
        return result;
    }
    if (root->kind() != Json::Kind::array) return std::unexpected("expected a list");
    for (const auto& item : root->items()) {
        if (item.kind() != Json::Kind::object) return std::unexpected("expected a list of objects");
        if (file == File::addresses) {
            // Text that is no address matches nobody, yet it stays in the file.
            if (const auto* raw = item.string("ip"); raw && usable(*raw)) {
                const auto ip = address(*raw).value_or(*raw);
                result.addresses.insert_or_assign(ip, penalty(item, ip, now));
            }
            continue;
        }
        const auto* raw = item.string("uuid");
        const auto id = raw ? uuid(*raw) : std::nullopt;
        const auto* name = item.string("name");
        if (!id || !name || name->empty() || !usable(*name)) continue;
        if (file == File::operators) {
            const auto* bypass = item.find("bypassesPlayerLimit");
            const auto* written = item.find("level");
            const auto level = integer(written);
            // One such entry makes an official server drop the whole list.
            if (written && !level) return std::unexpected("a level is not a number");
            result.operators.insert_or_assign(*id, Operator{*name, level.value_or(0),
                                              bypass && bypass->kind() == Json::Kind::boolean && bypass->as_bool()});
        } else if (file == File::allowed) result.allowed.insert_or_assign(*id, *name);
        else result.banned.insert_or_assign(*id, penalty(item, *name, now));
    }
    return result;
}

std::vector<KnownName> decode_names(std::string_view text, Time now) {
    std::vector<KnownName> names;
    if (text.size() > 16 * 1024 * 1024) return names;
    const auto root = Json::parse(text, 16);
    if (!root || root->kind() != Json::Kind::array) return names;
    for (const auto& item : root->items()) {
        if (item.kind() != Json::Kind::object) continue;
        const auto* raw = item.string("uuid");
        const auto id = raw ? uuid(*raw) : std::nullopt;
        const auto* name = item.string("name");
        const auto* until = item.string("expiresOn");
        const auto expires = until ? parse_time(*until) : std::nullopt;
        if (id && name && !name->empty() && usable(*name) && expires && *expires > now) names.push_back({*name, *id, *expires});
    }
    return names;
}

std::string encode(std::span<const KnownName> names) {
    std::string text = "[";
    for (const auto& entry : names) {
        if (text.size() > 1) text += ',';
        text += std::format(R"({{"name":{},"uuid":"{}","expiresOn":"{}"}})", literal(entry.name), entry.uuid.text(), date(entry.expires));
    }
    return text + ']';
}

std::string encode(File file, const Lists& data) {
    if (file == File::settings) return std::format("{{\"white-list\":{},\"player-idle-timeout\":{}}}\n",
                                                    data.whitelist, data.idle_minutes);
    // The layout of the official files, so that an unchanged list keeps its bytes.
    std::string text = "[";
    bool first = true;
    const auto field = [&](std::string_view key, const std::string& value) {
        text += std::format("{}\n    \"{}\": {}", first ? "" : ",", key, value);
        first = false;
    };
    const auto entry = [&](auto&& body) {
        text += text.size() > 1 ? ",\n  {" : "\n  {";
        first = true;
        body();
        text += "\n  }";
    };
    const auto penalty = [&](const Ban& ban) {
        field("created", literal(date(ban.created)));
        field("source", literal(ban.source));
        field("expires", literal(ban.expires ? date(*ban.expires) : "forever"));
        field("reason", literal(ban.reason));
    };
    if (file == File::operators) for (const auto& [id, op] : data.operators) entry([&] {
        field("uuid", literal(id.text()));
        field("name", literal(op.name));
        field("level", std::to_string(op.level));
        field("bypassesPlayerLimit", op.bypasses_limit ? "true" : "false");
    });
    if (file == File::allowed) for (const auto& [id, name] : data.allowed) entry([&] {
        field("uuid", literal(id.text()));
        field("name", literal(name));
    });
    if (file == File::banned) for (const auto& [id, ban] : data.banned) entry([&] {
        field("uuid", literal(id.text()));
        field("name", literal(ban.name));
        penalty(ban);
    });
    if (file == File::addresses) for (const auto& [ip, ban] : data.addresses) entry([&] {
        field("ip", literal(ip));
        penalty(ban);
    });
    return text + (text.size() > 1 ? "\n]" : "]");
}
} // namespace circuit::server::access
