// SPDX-License-Identifier: AGPL-3.0-only
#include "access.hpp"
#include "wire.hpp"
#include <circuit/auth.hpp>
#include <circuit/auth/json.hpp>
#include <arpa/inet.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <set>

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

bool fields(const Json& entry) {
    if (entry.kind() != Json::Kind::object) return false;
    std::set<std::string_view> unique;
    for (const auto& field : entry.members()) if (!unique.insert(field.first).second) return false;
    return true;
}

std::optional<int> integer(const Json* value, int low, int high) {
    if (!value || value->kind() != Json::Kind::number) return {};
    const double n = value->as_number();
    if (!(n >= low && n <= high) || n != std::trunc(n)) return {};
    return static_cast<int>(n);
}

std::optional<Ban> penalty(const Json& item, std::string name) {
    const auto* created = item.string("created");
    const auto* expires = item.string("expires");
    const auto* source = item.string("source");
    const auto* reason = item.string("reason");
    if (!created || !expires || !source || !reason || !protocol::utf16_units(*source) ||
        !protocol::utf16_units(*reason) || reason->size() > 32767 || source->size() > 32767) return {};
    const auto start = parse_time(*created);
    if (!start) return {};
    Ban ban{std::move(name), *source, *reason, *start, {}};
    if (*expires != "forever") {
        ban.expires = parse_time(*expires);
        if (!ban.expires) return {};
    }
    return ban;
}
} // namespace

std::string date(Time time) {
    const auto day = std::chrono::floor<std::chrono::days>(time);
    const std::chrono::year_month_day ymd(day);
    const std::chrono::hh_mm_ss hms(time - day);
    return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02} +0000", int(ymd.year()), unsigned(ymd.month()),
                       unsigned(ymd.day()), hms.hours().count(), hms.minutes().count(), hms.seconds().count());
}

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

std::expected<Lists, std::string> decode(File file, std::string_view text) {
    const auto invalid = std::unexpected(std::string("invalid access list"));
    if (text.size() > 16 * 1024 * 1024) return invalid;
    const auto root = Json::parse(text, 8);
    if (!root) return invalid;
    Lists result;
    if (file == File::settings) {
        if (!fields(*root)) return invalid;
        const auto* flag = root->find("white-list");
        const auto timeout = integer(root->find("player-idle-timeout"), 0, INT32_MAX);
        if (!flag || flag->kind() != Json::Kind::boolean || !timeout) return invalid;
        result.whitelist = flag->as_bool();
        result.idle_minutes = *timeout;
        return result;
    }
    if (root->kind() != Json::Kind::array) return invalid;
    for (const auto& item : root->items()) {
        if (!fields(item)) return invalid;
        if (file == File::addresses) {
            const auto* raw = item.string("ip");
            const auto ip = raw ? address(*raw) : std::nullopt;
            if (!ip) return invalid;
            auto ban = penalty(item, *ip);
            if (!ban || !result.addresses.emplace(*ip, std::move(*ban)).second) return invalid;
            continue;
        }
        const auto* raw = item.string("uuid");
        const auto id = raw ? uuid(*raw) : std::nullopt;
        const auto* name = item.string("name");
        if (!id || !name || !auth::valid_player_name(*name)) return invalid;
        if (file == File::operators) {
            const auto level = integer(item.find("level"), 0, 4);
            const auto* bypass = item.find("bypassesPlayerLimit");
            if (!level || (bypass && bypass->kind() != Json::Kind::boolean) ||
                !result.operators.emplace(*id, Operator{*name, static_cast<std::uint8_t>(*level),
                                                       bypass && bypass->as_bool()}).second) return invalid;
        } else if (file == File::allowed) {
            if (!result.allowed.emplace(*id, *name).second) return invalid;
        } else {
            auto ban = penalty(item, *name);
            if (!ban || !result.banned.emplace(*id, std::move(*ban)).second) return invalid;
        }
    }
    return result;
}

std::string encode(File file, const Lists& data) {
    if (file == File::settings) return std::format("{{\"white-list\":{},\"player-idle-timeout\":{}}}\n",
                                                    data.whitelist, data.idle_minutes);
    std::string text = "[";
    const auto begin = [&](const std::string& key) {
        if (text.size() > 1) text += ',';
        text += "\n  {" + key;
    };
    const auto person = [&](Uuid id, const std::string& name) {
        begin(std::format("\"uuid\":\"{}\",\"name\":\"{}\"", id.text(), json_escape(name)));
    };
    const auto reason = [&](const Ban& ban) {
        text += std::format(",\"created\":\"{}\",\"source\":\"{}\",\"expires\":\"{}\",\"reason\":\"{}\"}}",
            date(ban.created), json_escape(ban.source), ban.expires ? date(*ban.expires) : "forever", json_escape(ban.reason));
    };
    if (file == File::operators) for (const auto& [id, op] : data.operators) {
        person(id, op.name);
        text += std::format(",\"level\":{},\"bypassesPlayerLimit\":{}}}", op.level, op.bypasses_limit);
    }
    if (file == File::allowed) for (const auto& [id, name] : data.allowed) {
        person(id, name);
        text += '}';
    }
    if (file == File::banned) for (const auto& [id, ban] : data.banned) {
        person(id, ban.name);
        reason(ban);
    }
    if (file == File::addresses) for (const auto& [ip, ban] : data.addresses) {
        begin("\"ip\":\"" + json_escape(ip) + "\"");
        reason(ban);
    }
    return text + "\n]\n";
}
} // namespace circuit::server::access
