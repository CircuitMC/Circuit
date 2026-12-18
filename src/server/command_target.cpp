// SPDX-License-Identifier: AGPL-3.0-only
#include "command_target.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

namespace circuit::server {
namespace {
struct Distance {
    double low{}, high{std::numeric_limits<double>::infinity()};

    bool parse(std::string_view range) {
        const auto bound = [](std::string_view s, double& value) {
            if (s.empty() || s.find_first_not_of(".0123456789") != s.npos) return false;
            const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
            return ec == std::errc{} && end == s.data() + s.size() && std::isfinite(value);
        };
        const auto dots = range.find("..");
        if (dots == range.npos) {
            if (!bound(range, low)) return false;
            high = low;
            return true;
        }
        if (range == ".." || range.contains("...")) return false;
        const auto from = range.substr(0, dots), to = range.substr(dots + 2);
        return (from.empty() || bound(from, low)) && (to.empty() || bound(to, high)) && low <= high;
    }
};

enum class Sort { arbitrary, nearest, furthest };

struct Selector {
    Sort sort{Sort::arbitrary};
    std::string_view name;
    std::optional<std::int32_t> mode;
    std::optional<Distance> distance;
    bool invert_name{}, invert_mode{}, self{}, limited{};

    bool parse(std::string_view token, bool allow_group = false) {
        if (token.size() < 5 || token[2] != '[' || token.back() != ']') return false;
        self = token[1] == 's';
        const bool nearest_player = token[1] == 'p';
        if (nearest_player) sort = Sort::nearest;
        else if (!self && token[1] != 'a') return false;
        bool ordered = false;
        token.remove_prefix(3);
        token.remove_suffix(1);
        for (;;) {
            const auto comma = token.find(',');
            const auto field = token.substr(0, comma);
            const auto equal = field.find('=');
            if (!equal || equal == field.npos || equal + 1 == field.size()) return false;
            const auto key = field.substr(0, equal);
            auto value = field.substr(equal + 1);
            if (key == "limit" && !self && !limited && value == "1") {
                limited = true;
            } else if (key == "sort" && !self && !ordered) {
                ordered = true;
                if (value == "nearest") sort = Sort::nearest;
                else if (value == "furthest") sort = Sort::furthest;
                else if (value == "arbitrary") sort = Sort::arbitrary;
                else return false;
            } else if (key == "name" && name.empty()) {
                invert_name = value.starts_with('!');
                if (invert_name) value.remove_prefix(1);
                constexpr auto letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
                if (value.empty() || value.size() > 16 || value.find_first_not_of(letters) != value.npos) return false;
                name = value;
            } else if (key == "gamemode" && !mode) {
                invert_mode = value.starts_with('!');
                if (invert_mode) value.remove_prefix(1);
                if (value == "survival") mode = 0;
                else if (value == "creative") mode = 1;
                else if (value == "spectator") mode = 3;
                else return false;
            } else if (key == "distance" && !distance) {
                if (!distance.emplace().parse(value)) return false;
            } else return false;
            if (comma == token.npos) break;
            token.remove_prefix(comma + 1);
        }
        return self || limited || nearest_player || allow_group;
    }
};

// Return false on an invalid distance even if an earlier match was usable.
// A failed selection cannot be published to a partial audience.
template<class Emit>
bool each_candidate(const Selector& selector, const CommandPlayer& source,
                    std::span<const CommandPlayer> players, Emit emit) {
    for (const auto& player : players) {
        if (selector.self && player.key != source.key) continue;
        if (!selector.name.empty() && (player.name == selector.name) == selector.invert_name) continue;
        if (selector.mode && (player.game_mode == *selector.mode) == selector.invert_mode) continue;
        const auto dx = source.position.x - player.position.x;
        const auto dy = source.position.y - player.position.y;
        const auto dz = source.position.z - player.position.z;
        const auto distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!std::isfinite(distance)) return false;
        if (selector.distance && (distance < selector.distance->low || distance > selector.distance->high)) continue;
        emit(player.key, selector.sort == Sort::nearest ? distance : (selector.sort == Sort::furthest ? -distance : 0.));
    }
    return true;
}
} // namespace

const CommandPlayer* command_player_named(std::string_view name, std::span<const CommandPlayer> players) {
    if (name.empty() || name.size() > 16) return nullptr;
    const auto lower = [](unsigned char ch) { return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch; };
    const auto equal = [lower](char a, char b) { return lower(a) == lower(b); };
    for (const auto& player : players)
        if (std::ranges::equal(player.name, name, equal)) return &player;
    return nullptr;
}

std::optional<contracts::PlayerKey> select_command_player(
    std::string_view token, contracts::PlayerKey sender, std::span<const CommandPlayer> players) {
    if (token.empty() || token.size() > 1024) return {};
    const auto source = std::ranges::find(players, sender, &CommandPlayer::key);
    if (source == players.end() || !contracts::finite(source->position)) return {};
    if (token == "@s" || token == "@p") return sender;
    if (!token.starts_with('@')) {
        if (const auto* match = command_player_named(token, players)) return match->key;
        return {};
    }
    Selector selector;
    if (!selector.parse(token)) return {};
    std::optional<contracts::PlayerKey> best;
    double score{};
    const auto consider = [&](contracts::PlayerKey key, double rank) {
        // Arbitrary order and equal-distance ties use stable player UUIDs.
        // A connection slot or a reconnect must never decide the result.
        if (!best || rank < score || (rank == score && key < *best)) {
            best = key;
            score = rank;
        }
    };
    if (!each_candidate(selector, *source, players, consider)) return {};
    return best;
}

std::vector<contracts::PlayerKey> select_command_audience(
    std::string_view token, contracts::PlayerKey sender, std::span<const CommandPlayer> players) {
    if (token.empty() || token.size() > 1024) return {};
    Selector selector;
    if (token.starts_with("@a[") && !selector.parse(token, true)) return {};
    if (token != "@a" && (!token.starts_with("@a[") || selector.limited)) {
        if (auto single = select_command_player(token, sender, players)) return {*single};
        return {};
    }
    const auto source = std::ranges::find(players, sender, &CommandPlayer::key);
    if (source == players.end() || !contracts::finite(source->position)) return {};
    std::vector<contracts::PlayerKey> result;
    result.reserve(players.size());
    if (!each_candidate(selector, *source, players, [&](auto key, double) { result.push_back(key); })) return {};
    return result;
}

} // namespace circuit::server
