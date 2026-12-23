// SPDX-License-Identifier: AGPL-3.0-only
#include "query.hpp"
#include <circuit/auth/crypto.hpp>
#include <algorithm>
#include <string_view>

namespace circuit::net {
namespace {
using namespace std::chrono_literals;
using Bytes = std::vector<std::byte>;

std::uint32_t word(std::span<const std::byte> bytes) {
    std::uint32_t n{};
    for (auto b : bytes.first(4)) n = (n << 8) | std::to_integer<unsigned>(b);
    return n;
}

void field(Bytes& bytes, std::string_view text) {
    for (unsigned char c : text) bytes.push_back(c ? std::byte(c) : std::byte{' '});
    bytes.push_back(std::byte{});
}

Bytes status(bool full, const QueryInfo& info, const PlayerListing& listing, std::span<const std::byte> id) {
    Bytes out{std::byte{}};
    out.insert(out.end(), id.begin(), id.end());
    if (!full) {
        field(out, info.motd);
        field(out, "SMP");
        field(out, info.map);
        field(out, std::to_string(listing.online));
        field(out, std::to_string(info.maximum));
        out.push_back(std::byte(info.port & 255));
        out.push_back(std::byte(info.port >> 8));
        field(out, info.address);
    } else {
        field(out, "splitnum");
        out.push_back(std::byte{0x80});
        out.push_back(std::byte{});
        auto pair = [&](std::string_view key, std::string_view value) {
            field(out, key);
            field(out, value);
        };
        pair("hostname", info.motd);
        pair("gametype", "SMP");
        pair("game_id", "MINECRAFT");
        pair("version", info.version);
        pair("plugins", "");
        pair("map", info.map);
        pair("numplayers", std::to_string(listing.online));
        pair("maxplayers", std::to_string(info.maximum));
        pair("hostport", std::to_string(info.port));
        pair("hostip", info.address);
        out.push_back(std::byte{});
        field(out, "\x01player_");
        out.push_back(std::byte{});
        for (const auto& name : listing.query_names) {
            if (out.size() + name.size() + 2 > 65507) break;
            if (!name.empty()) field(out, name);
        }
        out.push_back(std::byte{});
    }
    if (out.size() > 65507) return {};
    return out;
}
} // namespace

std::vector<std::byte> QueryResponder::reply(Time now, const Endpoint& source,
        std::span<const std::byte> request, const PlayerListing& listing) {
    if (request.size() < 7 || request[0] != std::byte{0xfe} || request[1] != std::byte{0xfd}) return {};
    if (now >= reset_) {
        reset_ = now + 1s;
        issued_ = answered_ = 0;
    }
    while (!deadlines_.empty() && deadlines_.front().first <= now) {
        const auto& [expiry, key] = deadlines_.front();
        auto entry = challenges_.find(key);
        if (entry != challenges_.end() && entry->second.until == expiry) challenges_.erase(entry);
        deadlines_.pop_front();
    }
    const auto id = request.subspan(3, 4);
    if (request[2] == std::byte{9} && request.size() == 7) {
        if (issued_ >= 128 || deadlines_.size() >= 4096) return {};
        ++issued_;
        Challenge next{now + 30s, word(auth::random_bytes(4)) & 0x00ffffffu, {}};
        std::ranges::copy(id, next.id.begin());
        challenges_.insert_or_assign(source, next);
        deadlines_.emplace_back(next.until, source);
        Bytes out{std::byte{9}};
        out.insert(out.end(), id.begin(), id.end());
        field(out, std::to_string(next.value));
        return out;
    }
    if (request[2] != std::byte{} || (request.size() != 11 && request.size() != 15) || answered_ >= 256) return {};
    const auto match = challenges_.find(source);
    if (match == challenges_.end() || match->second.value != word(request.subspan(7)) ||
        !std::ranges::equal(id, match->second.id)) return {};
    ++answered_;
    return status(request.size() == 15, info_, listing, id);
}
} // namespace circuit::net
