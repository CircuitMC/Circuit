// SPDX-License-Identifier: AGPL-3.0-only
#include "session_response.hpp"
#include <circuit/auth/json.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <optional>
#include <string_view>
#include <utility>

namespace circuit::net::session {
namespace {
using auth::Json;
constexpr auto invalid = std::unexpected(auth::error::upstream_failure);
constexpr std::size_t max_response = 1 << 20, max_head = 16 << 10;

template<class T>
bool number(std::string_view text, T& result, int base = 10) {
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, result, base);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

bool repeated(const Json& object, std::string_view key) {
    return std::ranges::count_if(object.members(), [key](const auto& member) { return member.first == key; }) > 1;
}

Result profile(std::string_view body) {
    if (!protocol::utf16_units(body)) return invalid;
    const auto json = Json::parse(body);
    if (!json || repeated(*json, "id") || repeated(*json, "name") || repeated(*json, "properties")) return invalid;
    const auto* id = json->string("id");
    const auto* name = json->string("name");
    protocol::Uuid uuid;
    if (!id || id->size() != 32 || !number(std::string_view(*id).substr(0, 16), uuid.high, 16) ||
        !number(std::string_view(*id).substr(16), uuid.low, 16) || uuid == protocol::Uuid{} ||
        !name || !auth::valid_player_name(*name)) return invalid;
    Identity result{uuid.text(), *name, true, {}};
    const auto* properties = json->find("properties");
    if (!properties) return result;
    if (properties->kind() != Json::Kind::array) return invalid;
    for (const auto& p : properties->items()) {
        const auto* key = p.string("name");
        const auto* value = p.string("value");
        const auto* signature = p.string("signature");
        if (!key || !value || (!signature && p.find("signature")) ||
            repeated(p, "name") || repeated(p, "value") || repeated(p, "signature")) return invalid;
        ProfileProperty property{*key, *value, std::nullopt};
        if (signature) property.signature = *signature;
        result.properties.push_back(std::move(property));
    }
    return result;
}

bool equal_ascii(std::string_view text, std::string_view other) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
    return std::ranges::equal(text, other, {}, lower, lower);
}

bool valid_text(std::string_view text) {
    return std::ranges::all_of(text, [](unsigned char c) { return c == '\t' || (c >= ' ' && c != 127); });
}

struct Head {
    unsigned status{};
    bool chunked{};
    std::optional<std::size_t> length;
};

std::optional<Head> parse_head(std::string_view head) {
    Head result;
    const auto status = head.substr(0, head.find("\r\n"));
    if ((!status.starts_with("HTTP/1.1 ") && !status.starts_with("HTTP/1.0 ")) ||
        status.size() < 12 || (status.size() > 12 && status[12] != ' ') ||
        !number(status.substr(9, 3), result.status) || !valid_text(status)) return std::nullopt;
    head.remove_prefix(status.size() + 2);
    while (!head.empty()) {
        const auto field = head.substr(0, head.find("\r\n"));
        const auto colon = field.find(':');
        if (colon == 0 || colon == field.npos || !valid_text(field)) return std::nullopt;
        const auto name = field.substr(0, colon);
        constexpr std::string_view tokens = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ!#$%&'*+-.^_`|~";
        if (name.find_first_not_of(tokens) != name.npos) return std::nullopt;
        auto value = field.substr(colon + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
        if (equal_ascii(name, "content-length")) {
            std::size_t size{};
            if (result.length || result.chunked || !number(value, size) || size > max_response) return std::nullopt;
            result.length = size;
        } else if (equal_ascii(name, "transfer-encoding")) {
            if (result.length || result.chunked || !equal_ascii(value, "chunked")) return std::nullopt;
            result.chunked = true;
        }
        head.remove_prefix(field.size() + 2);
    }
    return result;
}

// One response on a fresh connection. Finish a framed answer without
// waiting for the server to close. An unframed body needs a clean TLS EOF.
struct Response {
    std::string raw, decoded;
    std::size_t cursor{};
    std::optional<Head> head;

    std::optional<Body> advance(bool eof) {
        if (raw.size() > max_response) return invalid;
        if (!head) {
            const auto end = raw.find("\r\n\r\n", cursor);
            if (end == raw.npos) {
                if (eof || raw.size() >= max_head) return invalid;
                cursor = raw.size() > 3 ? raw.size() - 3 : 0;
                return std::nullopt;
            }
            cursor = end + 4;
            if (cursor > max_head) return invalid;
            head = parse_head(std::string_view(raw).substr(0, end + 2));
            if (!head) return invalid;
            if (head->status == 204) return std::unexpected(auth::error::rejected);
            if (head->status != 200) return std::unexpected(auth::error::unavailable);
        }
        if (!head->chunked) {
            const auto body = std::string_view(raw).substr(cursor);
            if (head->length && body.size() > *head->length) return invalid;
            if (head->length == body.size() || (eof && !head->length)) return std::string(body);
        } else {
            // Accept plain hex chunks. Reject extensions, trailers and
            // ambiguous framing rather than guessing the end of a profile.
            while (cursor < raw.size()) {
                const auto line = raw.find("\r\n", cursor);
                if (line == raw.npos) {
                    if (raw.size() - cursor > 17) return invalid;
                    break;
                }
                std::size_t size{};
                if (line - cursor > 16 || !number(std::string_view(raw).substr(cursor, line - cursor), size, 16) ||
                    size > max_response) return invalid;
                if (raw.size() - line < size + 4) break;
                if (raw.compare(line + 2 + size, 2, "\r\n") != 0) return invalid;
                decoded.append(raw, line + 2, size);
                cursor = line + 4 + size;
                if (!size) {
                    if (cursor != raw.size()) return invalid;
                    return std::move(decoded);
                }
            }
        }
        if (eof) return invalid;
        return std::nullopt;
    }
};
} // namespace

Result session_profile(std::string_view body, std::string_view name) {
    auto result = profile(body);
    if (result && !equal_ascii(result->name, name)) return invalid;
    return result;
}

pace::task<Body> read_body(pace::tls::stream& stream) {
    Response response;
    std::array<char, 8192> buffer{};
    for (std::size_t i = 0; i <= max_response; ++i) {
        if (i && i % 16 == 0) co_await stream.context().yield();
        const auto count = co_await stream.read_some(pace::as_writable_bytes(buffer));
        response.raw.append(buffer.data(), count);
        if (auto result = response.advance(!count)) co_return std::move(*result);
    }
    co_return invalid;
}

} // namespace circuit::net::session
