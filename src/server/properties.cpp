// SPDX-License-Identifier: AGPL-3.0-only
#include "properties.hpp"
#include <circuit/protocol/codec.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <ctime>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

namespace circuit::server {
namespace {
enum class Kind { text, flag, integer, wide, range, difficulty, mode, lower };
struct Rule {
    std::string_view key, fallback;
    Kind kind{Kind::text};
    std::int32_t low{}, high{};
};

// Keys and defaults as the official servers write them. Both releases agree.
constexpr std::array rules{
    Rule{"accepts-transfers", "false", Kind::flag},
    Rule{"allow-flight", "false", Kind::flag},
    Rule{"allow-nether", "true", Kind::flag},
    Rule{"broadcast-console-to-ops", "true", Kind::flag},
    Rule{"broadcast-rcon-to-ops", "true", Kind::flag},
    Rule{"bug-report-link", ""},
    Rule{"difficulty", "easy", Kind::difficulty},
    Rule{"enable-command-block", "false", Kind::flag},
    Rule{"enable-jmx-monitoring", "false", Kind::flag},
    Rule{"enable-query", "false", Kind::flag},
    Rule{"enable-rcon", "false", Kind::flag},
    Rule{"enable-status", "true", Kind::flag},
    Rule{"enforce-secure-profile", "true", Kind::flag},
    Rule{"enforce-whitelist", "false", Kind::flag},
    Rule{"entity-broadcast-range-percentage", "100", Kind::range, 10, 1000},
    Rule{"force-gamemode", "false", Kind::flag},
    Rule{"function-permission-level", "2", Kind::integer},
    Rule{"gamemode", "survival", Kind::mode},
    Rule{"generate-structures", "true", Kind::flag},
    Rule{"generator-settings", "{}"},
    Rule{"hardcore", "false", Kind::flag},
    Rule{"hide-online-players", "false", Kind::flag},
    Rule{"initial-disabled-packs", ""},
    Rule{"initial-enabled-packs", "vanilla"},
    Rule{"level-name", "world"},
    Rule{"level-seed", ""},
    Rule{"level-type", "minecraft:normal", Kind::lower},
    Rule{"log-ips", "true", Kind::flag},
    Rule{"max-chained-neighbor-updates", "1000000", Kind::integer},
    Rule{"max-players", "20", Kind::integer},
    Rule{"max-tick-time", "60000", Kind::wide},
    Rule{"max-world-size", "29999984", Kind::range, 1, 29999984},
    Rule{"motd", "A Minecraft Server"},
    Rule{"network-compression-threshold", "256", Kind::integer},
    Rule{"online-mode", "true", Kind::flag},
    Rule{"op-permission-level", "4", Kind::integer},
    Rule{"pause-when-empty-seconds", "60", Kind::integer},
    Rule{"player-idle-timeout", "0", Kind::integer},
    Rule{"prevent-proxy-connections", "false", Kind::flag},
    Rule{"pvp", "true", Kind::flag},
    Rule{"query.port", "25565", Kind::integer},
    Rule{"rate-limit", "0", Kind::integer},
    Rule{"rcon.password", ""},
    Rule{"rcon.port", "25575", Kind::integer},
    Rule{"region-file-compression", "deflate"},
    Rule{"require-resource-pack", "false", Kind::flag},
    Rule{"resource-pack", ""},
    Rule{"resource-pack-id", ""},
    Rule{"resource-pack-prompt", ""},
    Rule{"resource-pack-sha1", ""},
    Rule{"server-ip", ""},
    Rule{"server-port", "25565", Kind::integer},
    Rule{"simulation-distance", "10", Kind::integer},
    Rule{"spawn-monsters", "true", Kind::flag},
    Rule{"spawn-protection", "16", Kind::integer},
    Rule{"sync-chunk-writes", "true", Kind::flag},
    Rule{"text-filtering-config", ""},
    Rule{"text-filtering-version", "0", Kind::integer},
    Rule{"use-native-transport", "true", Kind::flag},
    Rule{"view-distance", "10", Kind::integer},
    Rule{"white-list", "false", Kind::flag},
};
static_assert(std::ranges::is_sorted(rules, {}, &Rule::key));

const Rule* rule(std::string_view key) {
    const auto found = std::ranges::lower_bound(rules, key, {}, &Rule::key);
    return found != rules.end() && found->key == key ? &*found : nullptr;
}

template<class T> std::optional<T> integer(std::string_view text) {
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.starts_with('-')) return {};
    }
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size()) return {};
    return value;
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return out;
}

template<std::size_t N>
std::optional<std::size_t> position(const std::array<std::string_view, N>& names, std::string_view value) {
    const auto it = std::ranges::find(names, value);
    if (it == names.end()) return {};
    return static_cast<std::size_t>(it - names.begin());
}
constexpr std::array<std::string_view, 4> difficulties{"peaceful", "easy", "normal", "hard"};
constexpr std::array<std::string_view, 4> modes{"survival", "creative", "adventure", "spectator"};

std::string normalized(const Rule& r, const std::string& value) {
    switch (r.kind) {
    case Kind::text: return value;
    case Kind::lower: return lower(value);
    // Anything but the word itself is false, even where the default is true.
    case Kind::flag: return lower(value) == "true" ? "true" : "false";
    case Kind::integer:
    case Kind::range: {
        const auto number = integer<std::int32_t>(value);
        if (!number) return std::string(r.fallback);
        return std::to_string(r.kind == Kind::range ? std::clamp(*number, r.low, r.high) : *number);
    }
    case Kind::wide: {
        const auto number = integer<std::int64_t>(value);
        return number ? std::to_string(*number) : std::string(r.fallback);
    }
    case Kind::difficulty: {
        if (position(difficulties, value)) return value;
        const auto number = integer<std::int32_t>(value);
        // Numbers wrap around at four, negative ones as well.
        return std::string(number ? difficulties[static_cast<std::size_t>((*number % 4 + 4) % 4)] : r.fallback);
    }
    case Kind::mode: {
        if (position(modes, value)) return value;
        const auto number = integer<std::int32_t>(value);
        return std::string(number && *number >= 0 && *number < 4 ? modes[static_cast<std::size_t>(*number)] : r.fallback);
    }
    }
    throw std::logic_error("unknown property kind");
}

void append_utf8(std::string& out, std::uint32_t code) {
    if (code < 0x80) out += static_cast<char>(code);
    else if (code < 0x800) {
        out += static_cast<char>(0xc0 | (code >> 6));
        out += static_cast<char>(0x80 | (code & 0x3f));
    } else if (code < 0x10000) {
        out += static_cast<char>(0xe0 | (code >> 12));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (code & 0x3f));
    } else {
        out += static_cast<char>(0xf0 | (code >> 18));
        out += static_cast<char>(0x80 | ((code >> 12) & 0x3f));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (code & 0x3f));
    }
}

bool blank(char c) { return c == ' ' || c == '\t' || c == '\f'; }

// The escapes of one key or value. Two \u units can form one character.
std::string unescape(std::string_view raw) {
    std::string out;
    std::uint32_t high{};
    const auto settle = [&] {
        if (high) append_utf8(out, 0xfffd);
        high = 0;
    };
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != '\\' || ++i == raw.size()) {
            settle();
            if (i < raw.size()) out += raw[i];
            continue;
        }
        if (raw[i] == 'u') {
            std::uint16_t unit{};
            const auto* first = raw.data() + i + 1;
            if (raw.size() - i < 5 || std::from_chars(first, first + 4, unit, 16).ptr != first + 4)
                throw std::invalid_argument("malformed \\u escape in server.properties");
            i += 4;
            if (unit >= 0xdc00 && unit < 0xe000) {
                append_utf8(out, high ? 0x10000 + ((high - 0xd800) << 10) + (unit - 0xdc00) : 0xfffd);
                high = 0;
            } else {
                settle();
                if (unit >= 0xd800 && unit < 0xdc00) high = unit;
                else append_utf8(out, unit);
            }
            continue;
        }
        settle();
        const auto control = std::string_view("tnrf").find(raw[i]);
        out += control == std::string_view::npos ? raw[i] : "\t\n\r\f"[control];
    }
    settle();
    return out;
}

// The next line with its continuations joined. An odd number of backslashes
// at the end continues a line, except in a comment.
std::optional<std::string> logical_line(std::string_view text, std::size_t& at) {
    std::string line;
    bool continued = false;
    while (at < text.size()) {
        while (at < text.size() && blank(text[at])) ++at;
        const auto end = std::min(text.find_first_of("\r\n", at), text.size());
        const auto part = text.substr(at, end - at);
        at = end;
        if (at < text.size()) at += text.substr(at).starts_with("\r\n") ? 2 : 1;
        if (!continued && (part.empty() || part.front() == '#' || part.front() == '!')) continue;
        line += part;
        std::size_t slashes = 0;
        while (slashes < part.size() && part[part.size() - 1 - slashes] == '\\') ++slashes;
        if (slashes % 2 == 0) return line;
        line.pop_back();
        continued = true;
    }
    if (continued) return line;
    return {};
}

void append_escaped(std::string& out, std::string_view text, bool key) {
    bool leading = true;
    for (const char c : text) {
        switch (c) {
        case ' ': out += key || leading ? "\\ " : " "; break;
        case '\t': out += "\\t"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\f': out += "\\f"; break;
        case '\\': case '=': case ':': case '#': case '!': out += '\\'; out += c; break;
        default: out += c;
        }
        leading = false;
    }
}
} // namespace

Properties::Properties() {
    for (const auto& r : rules) values_.emplace(r.key, Value{std::string(r.fallback)});
}

Properties Properties::parse(std::string_view bytes) {
    if (bytes.size() > max_bytes) throw std::invalid_argument("server.properties exceeds 1 MiB");
    Properties result;
    std::string converted;
    if (!protocol::utf16_units(bytes)) {
        result.warnings_.push_back("Failed to load properties as UTF-8 from file server.properties, trying ISO_8859_1");
        for (const char c : bytes) append_utf8(converted, static_cast<unsigned char>(c));
        bytes = converted;
    }
    std::size_t at = 0;
    while (const auto line = logical_line(bytes, at)) {
        const std::string_view text(*line);
        std::size_t end = 0;
        while (end < text.size() && text[end] != '=' && text[end] != ':' && !blank(text[end]))
            end += text[end] == '\\' ? 2 : 1;
        end = std::min(end, text.size());
        auto value = end;
        while (value < text.size() && blank(text[value])) ++value;
        if (value < text.size() && (text[value] == '=' || text[value] == ':')) {
            ++value;
            while (value < text.size() && blank(text[value])) ++value;
        }
        result.set(unescape(text.substr(0, end)), unescape(text.substr(value)));
    }
    return result;
}

const std::string& Properties::text(std::string_view key) const {
    if (!rule(key)) throw std::logic_error("unknown server property " + std::string(key));
    return values_.find(key)->second.text;
}

bool Properties::flag(std::string_view key) const { return text(key) == "true"; }
std::int64_t Properties::number(std::string_view key) const { return integer<std::int64_t>(text(key)).value(); }
bool Properties::is_default(std::string_view key) const { return text(key) == rule(key)->fallback; }

bool Properties::specified(std::string_view key) const {
    const auto it = values_.find(key);
    return it != values_.end() && it->second.specified;
}

void Properties::set(std::string_view key, std::string value) {
    if (const auto* r = rule(key)) value = normalized(*r, value);
    values_.insert_or_assign(std::string(key), Value{std::move(value), true});
}

std::string Properties::write(std::chrono::sys_seconds now) const {
    const std::time_t time = now.time_since_epoch().count();
    std::tm local{};
    char date[64]{};
    if (!::localtime_r(&time, &local) || !std::strftime(date, sizeof(date), "%a %b %d %H:%M:%S %Z %Y", &local))
        throw std::runtime_error("cannot format the local time");
    std::string out = "#Minecraft server properties\n#" + std::string(date) + '\n';
    for (const auto& [key, value] : values_) {
        append_escaped(out, key, true);
        out += '=';
        append_escaped(out, value.text, false);
        out += '\n';
    }
    return out;
}

} // namespace circuit::server
