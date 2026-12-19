// SPDX-License-Identifier: AGPL-3.0-only
#include "command_target.hpp"
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/scoreboard.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>

namespace circuit::server {
std::optional<IntegerRange> IntegerRange::parse(std::string_view text) {
    const auto number = [](std::string_view word, std::int32_t& value) {
        if (word.empty()) return false;
        const auto end = word.data() + word.size();
        const auto [next, error] = std::from_chars(word.data(), end, value);
        return error == std::errc{} && next == end;
    };
    IntegerRange result;
    const auto split = text.find("..");
    if (split == text.npos) {
        if (!number(text, result.low)) return {};
        result.high = result.low;
        return result;
    }
    const auto left = text.substr(0, split), right = text.substr(split + 2);
    if ((left.empty() && right.empty()) || (!left.empty() && !number(left, result.low)) ||
        (!right.empty() && !number(right, result.high)) || result.low > result.high) return {};
    return result;
}

namespace {
template<class T>
bool decimal(std::string_view text, T& value) {
    if (text.empty() || text.find_first_not_of("-.0123456789") != text.npos) return false;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    return ec == std::errc{} && end == text.data() + text.size() && std::isfinite(value);
}

struct Distance {
    double low{}, high{std::numeric_limits<double>::infinity()};

    bool parse(std::string_view range) {
        const auto bound = [](std::string_view text, double& value) {
            return !text.starts_with('-') && decimal(text, value);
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

struct Rotation {
    float low{}, high{};

    static float wrap(float angle) {
        const auto reduced = std::fmod(angle, 360.0f);
        if (reduced >= 180.0f) return reduced - 360.0f;
        if (reduced < -180.0f) return reduced + 360.0f;
        return reduced;
    }

    bool parse(std::string_view text) {
        const auto dots = text.find("..");
        if (dots == text.npos) {
            if (!decimal(text, low)) return false;
            high = low = wrap(low);
            return true;
        }
        if (text == ".." || text.contains("...")) return false;
        const auto from = text.substr(0, dots), to = text.substr(dots + 2);
        // Both versions use circular endpoints for open pitch and yaw
        // ranges. In particular 0.. excludes angles strictly between -1 and 0.
        low = 0;
        high = -1;
        if ((!from.empty() && !decimal(from, low)) || (!to.empty() && !decimal(to, high))) return false;
        low = wrap(low);
        high = wrap(high);
        return true;
    }

    bool contains(float angle) const {
        const auto value = wrap(angle);
        if (low > high) return value >= low || value <= high;
        return value >= low && value <= high;
    }
};

enum class Sort { arbitrary, nearest, furthest };

bool valid_player_name(std::string_view name) {
    constexpr auto letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
    return !name.empty() && name.size() <= 16 && name.find_first_not_of(letters) == name.npos;
}

struct ScoreFilter {
    std::string_view objective;
    IntegerRange range;
};

bool parse_scores(std::string_view value, std::vector<ScoreFilter>& result) {
    if (!value.starts_with('{') || !value.ends_with('}')) return false;
    value.remove_prefix(1);
    value.remove_suffix(1);
    for (;;) {
        const auto comma = value.find(',');
        const auto entry = value.substr(0, comma);
        const auto equal = entry.find('=');
        const auto name = entry.substr(0, equal);
        if (equal == entry.npos || !contracts::valid_score_objective(name) ||
            std::ranges::find(result, name, &ScoreFilter::objective) != result.end()) return false;
        auto range = IntegerRange::parse(entry.substr(equal + 1));
        if (!range) return false;
        result.push_back({name, *range});
        if (comma == value.npos) return true;
        value.remove_prefix(comma + 1);
    }
}

struct Selector {
    Sort sort{Sort::arbitrary};
    std::string_view name;
    std::optional<std::int32_t> mode;
    std::optional<IntegerRange> level;
    std::optional<Distance> distance;
    std::vector<ScoreFilter> scores;
    std::optional<double> x, y, z, dx, dy, dz;
    std::optional<Rotation> pitch, yaw;
    std::optional<std::int32_t> limit;
    std::vector<std::string_view> excluded_names;
    std::vector<std::int32_t> excluded_modes;
    bool self{};

    bool boxed() const { return dx || dy || dz; }
    bool shifted() const { return x || y || z || boxed(); }
    bool spatial() const { return shifted() || distance || sort != Sort::arbitrary; }

    bool parse(std::string_view token, bool multiple, PlayerTargetError* issue = nullptr) {
        const auto input = token.data();
        if (!token.starts_with('@') || token.size() < 2 || token.size() > 1024) return false;
        self = token[1] == 's';
        const bool typed = token[1] == 'n' || token[1] == 'e';
        const bool nearest = token[1] == 'p' || token[1] == 'n';
        if (!self && !nearest && !typed && token[1] != 'a') return false;
        if (nearest) sort = Sort::nearest;
        if (token.size() == 2) return !typed && (multiple || self || nearest);
        if (token.size() < 5 || token[2] != '[' || token.back() != ']') return false;
        bool ordered{}, player_type{};
        token.remove_prefix(3);
        token.remove_suffix(1);
        for (;;) {
            // A score map is one option even when it has several tests.
            std::size_t start{};
            if (token.starts_with("scores={")) {
                const auto close = token.find('}');
                if (close == token.npos) return false;
                start = close + 1;
            }
            const auto comma = token.find(',', start);
            const auto field = token.substr(0, comma);
            const auto equal = field.find('=');
            if (!equal || equal == field.npos || equal + 1 == field.size()) return false;
            const auto key = field.substr(0, equal);
            auto value = field.substr(equal + 1);
            if (key == "limit" && !self && !limit) {
                const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), limit.emplace());
                if (ec != std::errc{} || end != value.data() + value.size()) return false;
                if (*limit <= 0) {
                    if (issue) *issue = {static_cast<std::size_t>(value.data() - input), "argument.entity.options.limit.toosmall"};
                    return false;
                }
            } else if (key == "sort" && !self && !ordered) {
                ordered = true;
                if (value == "nearest") sort = Sort::nearest;
                else if (value == "furthest") sort = Sort::furthest;
                else if (value == "arbitrary") sort = Sort::arbitrary;
                else return false;
            } else if (key == "name" && name.empty()) {
                const bool exclude = value.starts_with('!');
                if (exclude) value.remove_prefix(1);
                if (!valid_player_name(value)) return false;
                if (exclude) {
                    excluded_names.push_back(value);
                } else if (excluded_names.empty()) name = value;
                else return false;
            } else if (key == "gamemode" && !mode) {
                const bool exclude = value.starts_with('!');
                if (exclude) value.remove_prefix(1);
                std::int32_t selected{};
                if (value == "creative") selected = 1;
                else if (value == "adventure") selected = 2;
                else if (value == "spectator") selected = 3;
                else if (value != "survival") return false;
                if (exclude) {
                    excluded_modes.push_back(selected);
                } else if (excluded_modes.empty()) mode = selected;
                else return false;
            } else if (key == "scores" && scores.empty()) {
                if (!parse_scores(value, scores)) return false;
            } else if (key == "level" && !level) {
                level = IntegerRange::parse(value);
                if (!level || level->high < 0 || (level->low < 0 && !value.starts_with(".."))) return false;
            } else if (key == "distance" && !distance) {
                if (!distance.emplace().parse(value)) return false;
            } else if (key == "type" && typed && !player_type) {
                if (value != "player" && value != "minecraft:player") return false;
                player_type = true;
            } else if (key == "x" || key == "y" || key == "z") {
                auto& axis = key == "x" ? x : key == "y" ? y : z;
                if (axis || !decimal(value, axis.emplace())) return false;
            } else if (key == "dx" || key == "dy" || key == "dz") {
                auto& axis = key == "dx" ? dx : key == "dy" ? dy : dz;
                if (axis || !decimal(value, axis.emplace())) return false;
            } else if (key == "x_rotation" || key == "y_rotation") {
                auto& angle = key == "x_rotation" ? pitch : yaw;
                if (angle || !angle.emplace().parse(value)) return false;
            } else return false;
            if (comma == token.npos) break;
            token.remove_prefix(comma + 1);
        }
        if (typed && !player_type) return false;
        if (!limit && nearest) limit = 1;
        return multiple || self || limit == 1;
    }
};

std::optional<Selector> selector_for(std::string_view token, bool multiple) {
    Selector selector;
    if (!selector.parse(token, multiple)) return {};
    if (token == "@s" || token == "@p") selector.limit = 1;
    return selector;
}

struct BestPlayer {
    const CommandPlayer* match{};
    double rank{};

    void operator()(const CommandPlayer& player, double value) {
        // Use stable UUIDs for arbitrary order and equal-distance ties.
        if (!match || value < rank || (value == rank && player.key < match->key)) {
            match = &player;
            rank = value;
        }
    }
};

gameplay::physics::Aabb selection_body(const CommandPlayer& player) {
    // Selector contact is sensitive to the precision of the relative
    // dimensions. Round those offsets before adding world coordinates.
    const auto body = gameplay::player::body({}, *player.pose);
    const gameplay::physics::Aabb offsets{
        static_cast<float>(body.min_x), static_cast<float>(body.min_y), static_cast<float>(body.min_z),
        static_cast<float>(body.max_x), static_cast<float>(body.max_y), static_cast<float>(body.max_z)};
    return offsets.move(player.position);
}

// Return false on invalid input even if an earlier match was usable.
// A failed selection cannot be published to a partial audience.
template<class Emit>
bool each_candidate(const Selector& selector, const CommandPlayer* source,
                    std::span<const CommandPlayer> players, const gameplay::Scoreboard* scores,
                    Emit&& emit, bool settled = false) {
    if (!selector.scores.empty() && !scores) return false;
    // Reject both forms before visiting the roster. In particular, an
    // unsupported negative filter must not admit every connected player.
    if ((!source || !source->adventure) &&
        (selector.mode == 2 || std::ranges::find(selector.excluded_modes, 2) != selector.excluded_modes.end()))
        return false;
    auto origin = source ? source->position : contracts::Vec3{};
    if (selector.x) origin.x = *selector.x;
    if (selector.y) origin.y = *selector.y;
    if (selector.z) origin.z = *selector.z;
    std::optional<gameplay::physics::Aabb> region;
    if (selector.boxed()) {
        const auto dx = selector.dx.value_or(0), dy = selector.dy.value_or(0), dz = selector.dz.value_or(0);
        const contracts::Vec3 low{origin.x + std::min(0., dx), origin.y + std::min(0., dy), origin.z + std::min(0., dz)};
        const contracts::Vec3 high{origin.x + std::max(0., dx) + 1, origin.y + std::max(0., dy) + 1,
                                   origin.z + std::max(0., dz) + 1};
        if (!contracts::finite(low) || !contracts::finite(high) || high.x <= low.x ||
            high.y <= low.y || high.z <= low.z) return false;
        region.emplace(low.x, low.y, low.z, high.x, high.y, high.z);
    }
    for (const auto& player : players) {
        if (selector.self && (!source || player.key != source->key)) continue;
        // Explicit coordinates, boxes and distance restrict the search
        // to the execution world. A plain name or @a stays global.
        if (source && (selector.shifted() || selector.distance) && player.dimension != source->dimension) continue;
        if (!selector.name.empty() && player.name != selector.name) continue;
        if (selector.mode && player.game_mode != *selector.mode) continue;
        if (std::ranges::find(selector.excluded_names, player.name) != selector.excluded_names.end() ||
            std::ranges::find(selector.excluded_modes, player.game_mode) != selector.excluded_modes.end()) continue;
        if (selector.level) {
            if (!player.xp_level || *player.xp_level < 0) return false;
            if (!selector.level->contains(*player.xp_level)) continue;
        }
        if (!std::ranges::all_of(selector.scores, [&](const ScoreFilter& condition) {
                const auto value = scores->get({player.name, condition.objective});
                return value && condition.range.contains(*value);
            })) continue;
        if (!player.positioned && (selector.pitch || selector.yaw || selector.shifted() ||
                                   (settled && selector.spatial()))) return false;
        if ((selector.pitch && !std::isfinite(player.pitch)) || (selector.yaw && !std::isfinite(player.yaw))) return false;
        if ((selector.pitch && !selector.pitch->contains(player.pitch)) ||
            (selector.yaw && !selector.yaw->contains(player.yaw))) continue;
        const auto dx = source ? origin.x - player.position.x : 0.;
        const auto dy = source ? origin.y - player.position.y : 0.;
        const auto dz = source ? origin.z - player.position.z : 0.;
        const auto distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!std::isfinite(distance)) return false;
        if (region) {
            if (!player.pose) return false;
            if (!selection_body(player).intersects(*region)) continue;
        }
        if (selector.distance && (distance < selector.distance->low || distance > selector.distance->high)) continue;
        emit(player, selector.sort == Sort::nearest ? distance : (selector.sort == Sort::furthest ? -distance : 0.));
    }
    return true;
}
} // namespace

std::optional<PlayerTargetError> player_selector_error(std::string_view token) {
    Selector selector;
    PlayerTargetError issue{};
    if (!selector.parse(token, true, &issue) && !issue.reason.empty()) return issue;
    return {};
}

PlayerTargetHints player_target_hints(std::string_view token) {
    PlayerTargetHints result;
    if (token.size() > 1024) return result;
    constexpr std::string_view heads = "aenprs";
    if (token.empty() || !token.starts_with('@')) {
        result.names = token.empty() || valid_player_name(token);
        if (!token.empty()) return result;
    }
    if (token.size() < 2 || !heads.contains(token[1])) {
        if (token.size() <= 2) result.options = {"@a", "@e", "@n", "@p", "@r", "@s"};
        return result;
    }
    if (token.size() == 2) {
        result.start = 2;
        result.options = {"["};
        return result;
    }
    if (token[2] != '[' || token.contains(']')) return result;

    // Suggestions describe the argument grammar. They grant no access to a
    // selector and do not resolve a roster, a scoreboard or a position.
    constexpr std::string_view fields[]{
        "advancements=", "distance=", "dx=", "dy=", "dz=", "gamemode=", "level=", "limit=", "name=", "nbt=",
        "predicate=", "scores=", "sort=", "tag=", "team=", "type=", "x=", "x_rotation=", "y=", "y_rotation=", "z="};
    constexpr auto count = std::size(fields);
    std::array<bool, count> used{};
    auto remaining = token.substr(3);
    while (true) {
        // A comma in a score map does not start another selector option.
        std::size_t from{};
        if (remaining.starts_with("scores={")) {
            const auto end = remaining.find('}');
            if (end == remaining.npos) return result;
            from = end + 1;
        }
        const auto comma = remaining.find(',', from);
        if (comma == remaining.npos) break;
        const auto field = remaining.substr(0, comma);
        const auto it = std::ranges::find_if(fields, [&](auto key) { return field.starts_with(key); });
        if (it == std::end(fields) || field.size() == it->size()) return result;
        const auto key = *it;
        const bool repeatable = key == "tag=" || key == "nbt=" || key == "predicate=" ||
            ((key == "name=" || key == "gamemode=" || key == "type=" || key == "team=") && field[key.size()] == '!');
        if (!repeatable) used[it - std::begin(fields)] = true;
        remaining.remove_prefix(comma + 1);
    }
    if (remaining.starts_with("name=")) {
        auto name = remaining.substr(5);
        if (name.starts_with('!')) name.remove_prefix(1);
        if (name.empty() || valid_player_name(name)) {
            result.start = token.size();
            result.options = {",", "]"};
        }
        return result;
    }
    result.start = token.size() - remaining.size();
    for (std::size_t i = 0; i < count; ++i) {
        const auto field = fields[i];
        if (used[i] || !field.starts_with(remaining) || field == remaining) continue;
        if (token[1] == 's' && (field == "limit=" || field == "sort=")) continue;
        if (field == "type=" && token[1] != 'e' && token[1] != 'n') continue;
        result.options.push_back(field);
    }
    return result;
}

std::expected<std::vector<const CommandPlayer*>, std::string_view> match_player_selector(
    std::string_view token, std::optional<contracts::PlayerKey> actor, std::span<const CommandPlayer> players,
    bool multiple, bool allow_position, std::optional<contracts::Vec3> origin,
    const gameplay::Scoreboard* scores, SelectorReadiness readiness, std::optional<contracts::DimensionId> dimension) {
    const auto selector = selector_for(token, multiple);
    if (!selector) return std::unexpected("Invalid player selector.");
    std::optional<CommandPlayer> source;
    if (actor) {
        const auto it = std::ranges::find(players, *actor, &CommandPlayer::key);
        if (it == players.end() || !contracts::finite(it->position))
            return std::unexpected("Unknown selector source.");
        if (token == "@p" && !origin && allow_position) return std::vector{&*it};
        source = *it;
        if (origin) source->position = *origin;
        if (dimension) source->dimension = *dimension;
    }
    if (selector->self && !source) return std::unexpected("Missing selector actor.");
    const bool settled = origin.has_value() || readiness == SelectorReadiness::settled;
    if (selector->spatial() && (!allow_position || !source || !contracts::finite(source->position) ||
                                ((selector->shifted() || settled) && !origin && !source->positioned)))
        return std::unexpected("Missing selector position.");

    // The requested limit is never an allocation size. Visit the full
    // roster before emitting any matches, including on a single hit.
    std::vector<const CommandPlayer*> matches;
    const auto* ref = source ? &*source : nullptr;
    if (selector->self || selector->limit == 1) {
        BestPlayer best;
        if (!each_candidate(*selector, ref, players, scores, best, settled))
            return std::unexpected("Invalid selector target.");
        if (best.match) matches.push_back(best.match);
        return matches;
    }
    if (selector->sort == Sort::arbitrary && !selector->limit) {
        const auto append = [&](const auto& player, double) { matches.push_back(&player); };
        if (!each_candidate(*selector, ref, players, scores, append, settled))
            return std::unexpected("Invalid selector target.");
        return matches;
    }
    std::vector<BestPlayer> ranked;
    const auto add = [&](const auto& player, double rank) { ranked.push_back({&player, rank}); };
    if (!each_candidate(*selector, ref, players, scores, add, settled))
        return std::unexpected("Invalid selector target.");
    auto count = ranked.size();
    if (selector->limit) count = std::min(count, static_cast<std::size_t>(*selector->limit));
    std::partial_sort(ranked.begin(), ranked.begin() + count, ranked.end(), [](const auto& a, const auto& b) {
        return a.rank < b.rank || (a.rank == b.rank && a.match->key < b.match->key);
    });
    matches.reserve(count);
    for (std::size_t i = 0; i < count; ++i) matches.push_back(ranked[i].match);
    return matches;
}

const CommandPlayer* command_player_named(std::string_view name, std::span<const CommandPlayer> players) {
    if (name.empty() || name.size() > 16) return nullptr;
    const auto lower = [](unsigned char ch) { return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch; };
    const auto equal = [lower](char a, char b) { return lower(a) == lower(b); };
    for (const auto& player : players)
        if (std::ranges::equal(player.name, name, equal)) return &player;
    return nullptr;
}

std::optional<contracts::PlayerKey> select_command_player(
    std::string_view token, contracts::PlayerKey sender, std::span<const CommandPlayer> players,
    const gameplay::Scoreboard* scores) {
    if (token.empty() || token.size() > 1024) return {};
    const auto source = std::ranges::find(players, sender, &CommandPlayer::key);
    if (source == players.end() || !contracts::finite(source->position)) return {};
    if (token == "@s" || token == "@p") return sender;
    if (!token.starts_with('@')) {
        if (const auto* match = command_player_named(token, players)) return match->key;
        return {};
    }
    Selector selector;
    if (!selector.parse(token, false) || (selector.shifted() && !source->positioned)) return {};
    BestPlayer best;
    if (!each_candidate(selector, &*source, players, scores, best) || !best.match) return {};
    return best.match->key;
}

std::vector<contracts::PlayerKey> select_command_audience(
    std::string_view token, contracts::PlayerKey sender, std::span<const CommandPlayer> players,
    const gameplay::Scoreboard* scores) {
    if (!token.starts_with('@')) {
        if (auto single = select_command_player(token, sender, players, scores)) return {*single};
        return {};
    }
    const auto matches = match_player_selector(token, sender, players, true, true, {}, scores);
    if (!matches) return {};
    std::vector<contracts::PlayerKey> result;
    result.reserve(matches->size());
    for (const auto* match : *matches) result.push_back(match->key);
    return result;
}

bool valid_player_selector(std::string_view token, bool multiple) {
    return selector_for(token, multiple).has_value();
}

std::vector<std::string_view> select_player_names(
    std::string_view token, std::string_view sender, std::span<const CommandPlayer> players,
    bool multiple, bool allow_position, std::optional<contracts::Vec3> origin,
    const gameplay::Scoreboard* scores, std::optional<contracts::DimensionId> dimension) {
    // Preserve the authenticated spelling even when another player
    // connected earlier under a different capitalization.
    std::optional<contracts::PlayerKey> actor;
    if (!sender.empty()) {
        const auto it = std::ranges::find(players, sender, &CommandPlayer::name);
        if (it == players.end()) return {};
        actor = it->key;
    }
    const auto matches = match_player_selector(token, actor, players, multiple, allow_position, origin, scores,
                                               SelectorReadiness::current, dimension);
    if (!matches) return {};
    std::vector<std::string_view> names;
    names.reserve(matches->size());
    for (const auto* match : *matches) names.push_back(match->name);
    return names;
}

bool valid_execution_target(std::string_view token, bool existence) {
    if (token.starts_with('@')) return valid_player_selector(token, existence);
    return valid_player_name(token);
}

std::expected<const CommandPlayer*, std::string_view> execution_player(
    std::string_view token, std::string_view actor, std::span<const CommandPlayer> players,
    bool existence, bool allow_position, std::optional<contracts::Vec3> origin,
    const gameplay::Scoreboard* scores, std::optional<contracts::DimensionId> dimension) {
    const auto current = std::ranges::find(players, actor, &CommandPlayer::name);
    if (actor.empty() || current == players.end()) return std::unexpected("Execution requires an online player.");
    if (!token.starts_with('@')) {
        if (valid_player_name(token)) {
            if (const auto* player = command_player_named(token, players)) return player;
        }
        return std::unexpected("Unknown execution player.");
    }
    const auto selector = selector_for(token, existence);
    if (!selector) return std::unexpected("Invalid player selector.");
    if (!selector->scores.empty() && !scores) return std::unexpected("A settled scoreboard is required.");
    CommandPlayer source = *current;
    if (origin) source.position = *origin;
    if (dimension) source.dimension = *dimension;
    if (!contracts::finite(source.position)) return std::unexpected("Invalid execution position.");
    if (selector->spatial() && (!allow_position || (!origin && !current->positioned)))
        return std::unexpected("Wait for a settled selector origin.");
    if (token == "@p" && !origin) return &*current;
    BestPlayer best;
    if (!each_candidate(*selector, &source, players, scores, best, true))
        return std::unexpected("Wait for a settled target position.");
    return best.match;
}

} // namespace circuit::server
