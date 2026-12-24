// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/actor_action.hpp>
#include "command_target.hpp"
#include "cart_data.hpp"
#include "recipe_book.hpp"
#include <map>
#include "entity_target.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/runtime/engine.hpp>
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

// Return the first position after the option's outer map. Criterion
// maps inside advancement selectors can themselves contain commas.
std::size_t option_end(std::string_view text) {
    if (!text.starts_with("scores={") && !text.starts_with("advancements={")) return 0;
    unsigned depth = 0;
    for (std::size_t i = text.find('{'); i < text.size(); ++i) {
        if (text[i] == '{') {
            if (++depth > 2) return text.npos;
        } else if (text[i] == '}' && !--depth) return i + 1;
    }
    return text.npos;
}

struct AdvancementFilter {
    std::string id;
    std::optional<bool> done;
    std::map<std::string_view, bool> criteria;

    bool matches(const CommandPlayer& target) const {
        const auto& book = *target.advancement_data;
        const auto it = book.advancement_ids.find(id);
        if (it == book.advancement_ids.end()) return false;
        const auto& player = *target.advancements;
        const auto a = it->second;
        if (done) return player.done.contains(a) == *done;
        const auto& keys = book.advancements[a].criteria;
        for (const auto& [name, expected] : criteria) {
            const auto k = std::ranges::find(keys, name, &BookCriterion::name);
            if (k == keys.end() ||
                player.acquired.contains({a, static_cast<std::size_t>(k - keys.begin())}) != expected) return false;
        }
        return true;
    }
};

bool parse_advancements(std::string_view value, std::vector<AdvancementFilter>& result) {
    const auto entries = [](std::string_view text, const auto& field) {
        if (!text.starts_with('{') || !text.ends_with('}')) return false;
        text.remove_prefix(1);
        text.remove_suffix(1);
        while (!text.empty()) {
            const auto equals = text.find_first_of("=,{}");
            if (!equals || equals == text.npos || text[equals] != '=') return false;
            const auto key = text.substr(0, equals);
            text.remove_prefix(equals + 1);
            std::size_t from{};
            if (text.starts_with('{')) {
                const auto close = text.find('}');
                if (close == text.npos) return false;
                from = close + 1;
            }
            const auto comma = text.find(',', from);
            if (!field(key, text.substr(0, comma))) return false;
            if (comma == text.npos) break;
            text.remove_prefix(comma + 1);
        }
        return true;
    };
    return entries(value, [&](std::string_view name, std::string_view condition) {
        if (!protocol::valid_identifier(name)) return false;
        if (name.starts_with(':')) name.remove_prefix(1);
        auto id = (name.contains(':') ? "" : "minecraft:") + std::string(name);
        if (std::ranges::find(result, id, &AdvancementFilter::id) != result.end()) return false;
        auto& filter = result.emplace_back();
        filter.id = std::move(id);
        if (condition == "true" || condition == "false") {
            filter.done = condition == "true";
            return true;
        }
        return entries(condition, [&](std::string_view criterion, std::string_view expected) {
            if (expected != "true" && expected != "false") return false;
            return filter.criteria.emplace(criterion, expected == "true").second;
        });
    });
}

struct EntityTerms {
    std::string_view type;
    std::vector<std::pair<std::string_view, bool>> tags;
    bool exclude{};
};

struct Selector {
    Sort sort{Sort::arbitrary};
    std::string_view name;
    std::optional<std::int32_t> mode;
    std::optional<IntegerRange> level;
    std::optional<Distance> distance;
    std::vector<ScoreFilter> scores;
    std::vector<std::pair<std::string_view, bool>> teams;

    bool needs_board() const { return !teams.empty() || !scores.empty(); }

    bool matches_team(std::string_view team) const {
        for (const auto& [name, exclude] : teams)
            if ((name == team) == exclude) return false;
        return true;
    }

    std::optional<std::vector<AdvancementFilter>> advancements;
    std::optional<double> x, y, z, dx, dy, dz;
    std::optional<Rotation> pitch, yaw;
    std::optional<std::int32_t> limit;
    std::vector<std::string_view> excluded_names;
    std::vector<std::int32_t> excluded_modes;
    bool self{};

    bool boxed() const { return dx || dy || dz; }
    bool shifted() const { return x || y || z || boxed(); }
    bool spatial() const { return shifted() || distance || sort != Sort::arbitrary; }

    bool parse(std::string_view token, bool multiple, PlayerTargetError* issue = nullptr,
               EntityTerms* entities = nullptr, bool combined = false) {
        const auto input = token.data();
        if (!token.starts_with('@') || token.size() < 2 || token.size() > 1024) return false;
        self = token[1] == 's';
        const bool typed = token[1] == 'n' || token[1] == 'e';
        const bool nearest = token[1] == 'p' || token[1] == 'n';
        if (!self && !nearest && !typed && token[1] != 'a') return false;
        if (nearest) sort = Sort::nearest;
        if (token.size() == 2) {
            if (combined && nearest) limit = 1;
            return (combined || !typed) && (multiple || self || nearest);
        }
        if (token.size() < 5 || token[2] != '[' || token.back() != ']') return false;
        bool ordered{}, has_type{};
        token.remove_prefix(3);
        token.remove_suffix(1);
        for (;;) {
            const auto start = option_end(token);
            if (start == token.npos) return false;
            const auto comma = token.find(',', start);
            const auto field = token.substr(0, comma);
            const auto equal = field.find('=');
            if (!equal || equal == field.npos) return false;
            const auto key = field.substr(0, equal);
            auto value = field.substr(equal + 1);
            if (key == "team") {
                if (!teams.empty() && !teams.back().second) return false;
                const bool exclude = value.starts_with('!');
                if (exclude) value.remove_prefix(1);
                if (!value.empty() && !contracts::valid_score_objective(value)) return false;
                teams.emplace_back(value, exclude);
            } else if (entities && key == "tag") {
                const bool exclude = value.starts_with('!');
                if (exclude) value.remove_prefix(1);
                for (const auto c : value)
                    if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
                        !(c >= '0' && c <= '9') && c != '-' && c != '_' && c != '+' && c != '.') return false;
                entities->tags.emplace_back(value, exclude);
            } else if (value.empty()) return false;
            else if (key == "limit" && !self && !limit) {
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
            } else if (key == "advancements" && !advancements) {
                if (!parse_advancements(value, advancements.emplace())) return false;
            } else if (key == "scores" && scores.empty()) {
                if (!parse_scores(value, scores)) return false;
            } else if (key == "level" && !level) {
                level = IntegerRange::parse(value);
                if (!level || level->high < 0 || (level->low < 0 && !value.starts_with(".."))) return false;
            } else if (key == "distance" && !distance) {
                if (!distance.emplace().parse(value)) return false;
            } else if (key == "type" && (typed || (self && entities)) && !has_type) {
                if ((self || combined) && entities && value.starts_with('!')) {
                    entities->exclude = true;
                    value.remove_prefix(1);
                    if (value.empty()) return false;
                }
                if (entities) entities->type = value;
                else if (value != "player" && value != "minecraft:player") return false;
                has_type = true;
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
        if (typed && !has_type && !combined) return false;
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

bool locate(const Selector& selector, contracts::Vec3& origin, std::optional<gameplay::physics::Aabb>& region) {
    if (selector.x) origin.x = *selector.x;
    if (selector.y) origin.y = *selector.y;
    if (selector.z) origin.z = *selector.z;
    if (selector.boxed()) {
        const auto dx = selector.dx.value_or(0), dy = selector.dy.value_or(0), dz = selector.dz.value_or(0);
        const contracts::Vec3 low{origin.x + std::min(0., dx), origin.y + std::min(0., dy), origin.z + std::min(0., dz)};
        const contracts::Vec3 high{origin.x + std::max(0., dx) + 1, origin.y + std::max(0., dy) + 1,
                                   origin.z + std::max(0., dz) + 1};
        if (!contracts::finite(low) || !contracts::finite(high) || high.x <= low.x ||
            high.y <= low.y || high.z <= low.z) return false;
        region.emplace(low.x, low.y, low.z, high.x, high.y, high.z);
    }
    return true;
}

// Return false on invalid input even if an earlier match was usable.
// A failed selection cannot be published to a partial audience.
template<class Emit>
bool each_candidate(const Selector& selector, const CommandPlayer* source,
                    std::span<const CommandPlayer> players, const gameplay::Scoreboard* scores,
                    Emit&& emit, bool settled = false) {
    if (selector.needs_board() && !scores) return false;
    // Reject both forms before visiting the roster. In particular, an
    // unsupported negative filter must not admit every connected player.
    if ((!source || !source->adventure) &&
        (selector.mode == 2 || std::ranges::find(selector.excluded_modes, 2) != selector.excluded_modes.end()))
        return false;
    auto origin = source ? source->position : contracts::Vec3{};
    std::optional<gameplay::physics::Aabb> region;
    if (!locate(selector, origin, region)) return false;
    for (const auto& player : players) {
        if (selector.self && (!source || player.key != source->key)) continue;
        // Explicit coordinates, boxes and distance restrict the search
        // to the execution world. A plain name or @a stays global.
        if (source && (selector.shifted() || selector.distance) && player.dimension != source->dimension) continue;
        if (!selector.name.empty() && player.name != selector.name) continue;
        if (selector.mode && player.game_mode != *selector.mode) continue;
        if (std::ranges::find(selector.excluded_names, player.name) != selector.excluded_names.end() ||
            std::ranges::find(selector.excluded_modes, player.game_mode) != selector.excluded_modes.end()) continue;
        if (selector.advancements && !selector.advancements->empty()) {
            if (!player.advancement_data || !player.advancements) return false;
            if (!std::ranges::all_of(*selector.advancements,
                [&](const auto& filter) { return filter.matches(player); })) continue;
        }
        if (selector.level) {
            if (!player.xp_level || *player.xp_level < 0) return false;
            if (!selector.level->contains(*player.xp_level)) continue;
        }
        if (!selector.teams.empty() && !selector.matches_team(scores->membership(player.name))) continue;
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

std::string_view command_entity_type(const gameplay::Entity& e, int protocol) {
    using enum gameplay::EntityKind;
    if (e.kind == arrow && e.arrow().shot && e.arrow().shot->projectile.item == gameplay::items::spectral_arrow)
        return "minecraft:spectral_arrow";
    if (e.kind == splash && protocol == 769) return "minecraft:potion";
    if (e.kind == splash && e.splash().lingering) return "minecraft:lingering_potion";
    if (e.kind == minecart) return cart_data::id(e.minecart().load.type());
    return gameplay::entity_type_name(e.kind, gameplay::entity_payload(e));
}

std::optional<entity::Uuid> command_uuid(std::string_view text) {
    if (text.size() != 36) return {};
    entity::Uuid out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return {};
            continue;
        }
        std::uint64_t digit{};
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = 10 + c - 'a';
        else if (c >= 'A' && c <= 'F') digit = 10 + c - 'A';
        else return {};
        auto& word = i < 18 ? out.high : out.low;
        word = (word << 4) | digit;
    }
    return out;
}

std::optional<gameplay::ItemRotation> command_rotation(const gameplay::Entity& e) {
    const auto read = [](const auto& data) -> std::optional<gameplay::ItemRotation> {
        if (!data) return {};
        return gameplay::ItemRotation{data->yaw, data->pitch};
    };
    using enum gameplay::EntityKind;
    if (e.has_ground_body()) return gameplay::ItemRotation{e.hostile_mob().yaw, e.hostile_mob().pitch};
    if (e.fish_family()) return gameplay::ItemRotation{e.fish().yaw, e.fish().pitch};
    if (gameplay::animal_species(e.kind)) {
        const auto traits = e.animal_traits();
        return gameplay::ItemRotation{traits.body_yaw(e.animal().activity.yaw), traits.pitch};
    }
    if (e.undead_family()) return gameplay::ItemRotation{e.undead().yaw, e.undead().pitch};
    switch (e.kind) {
    case item: return e.item().rotation;
    case endermite: return gameplay::ItemRotation{e.endermite().yaw, e.endermite().pitch};
    case trident: return gameplay::ItemRotation{e.trident().yaw, e.trident().pitch};
    case firework_rocket: return gameplay::ItemRotation{e.rocket().yaw, e.rocket().pitch};
    case eye_of_ender: return gameplay::ItemRotation{e.eye().yaw, e.eye().pitch};
    case ominous_item_spawner: return gameplay::ItemRotation{e.ominous_item().yaw, e.ominous_item().pitch};
    case evoker_fangs: return gameplay::ItemRotation{e.fangs().yaw, e.fangs().pitch};
    case marker: case interaction: case block_display: case item_display: case text_display:
        return gameplay::ItemRotation{e.exhibit().object.yaw,e.exhibit().object.pitch};
    case item_frame: case glow_item_frame: case painting:
        return gameplay::ItemRotation{e.wall().object.yaw(),e.wall().object.pitch()};
    case arrow: return read(e.arrow().shot);
    case snowball: return read(e.snowball().thrown);
    case egg: return read(e.egg().thrown);
    case ender_pearl: return read(e.ender_pearl().thrown);
    case splash: return read(e.splash().thrown);
    case experience_bottle: return read(e.experience_bottle().thrown);
    default: return {};
    }
}

namespace {
struct EntitySelector {
    std::optional<entity::Uuid> uuid;
    Selector selector;
    EntityTerms terms;
    std::string type;
};

std::expected<EntitySelector, EntityTargetError> parse_entity_target(
        std::string_view token, const protocol::ContentTables& tables, bool multiple, bool execution = false, bool combined = false) {
    using Error = EntityTargetError;
    EntitySelector result;
    auto& [uuid, selector, terms, type] = result;
    uuid = command_uuid(token);
    if (uuid) selector.limit = 1;
    else {
        const bool self = execution && self_selector(token);
        if (!self && !(combined && (token == "@e" || token == "@n")) && !token.starts_with("@e[") && !token.starts_with("@n[")) return std::unexpected(Error::not_applicable);
        const bool parsed = selector.parse(token, true, nullptr, &terms, combined);
        if (!self && !combined && (terms.type.empty() || terms.type == "player" || terms.type == "minecraft:player"))
            return std::unexpected(Error::not_applicable);
        if (!parsed || (!terms.type.empty() && !tables.entity_type(terms.type))) return std::unexpected(Error::invalid);
        if (!self && !combined && (selector.mode || selector.level || !selector.excluded_modes.empty()))
            return std::unexpected(Error::invalid);
        if (!execution && (!selector.name.empty() || selector.needs_board() || !selector.excluded_names.empty()))
            return std::unexpected(Error::invalid);
        if (self) selector.limit = 1;
        if (!multiple && selector.limit != 1) return std::unexpected(Error::too_many);
        if (!terms.type.empty() && !terms.type.contains(':')) type = "minecraft:";
        type += terms.type;
    }
    return result;
}
} // namespace

std::expected<void, EntityTargetError> validate_entity_target(
        std::string_view token, const protocol::ContentTables& tables, bool multiple, bool execution, bool combined) {
    if (auto parsed = parse_entity_target(token, tables, multiple, execution, combined); !parsed) return std::unexpected(parsed.error());
    return {};
}

std::expected<bool, EntityTargetError> match_player_self(
        std::string_view token, const protocol::ContentTables& tables, const CommandPlayer& player,
        contracts::DimensionId source, contracts::Vec3 origin, const gameplay::Scoreboard* scores) {
    const auto parsed = parse_entity_target(token, tables, false, true);
    if (!parsed || !parsed->selector.self || !parsed->terms.tags.empty())
        return std::unexpected(EntityTargetError::invalid);
    if (!parsed->type.empty() && (parsed->type == "minecraft:player") == parsed->terms.exclude) return false;
    auto at = player;
    at.position = origin;
    at.dimension = source;
    BestPlayer best;
    if (!each_candidate(parsed->selector, &at, {&player, 1}, scores, best, true))
        return std::unexpected(EntityTargetError::unavailable);
    return best.match != nullptr;
}

std::optional<std::string> actor_name(const gameplay::Entity& actor) {
    // A literal name may be styled. Composite or translated names need a
    // complete component resolver, so never treat one as a name mismatch.
    if (!actor.animal_name().empty()) {
        const auto added = actor.animal_name().added();
        if (added.size() != 1) return {};
        protocol::Reader reader(added.front().value);
        auto name = protocol::nbt::read_network(reader, {.reject_duplicate_keys = true});
        using enum protocol::nbt::TagType;
        if (!name || reader.remaining()) return {};
        if (name->type() == string) return name->text();
        const auto* text = name->type() == compound ? name->find("text") : nullptr;
        if (text && text->type() == string && !name->find("extra")) return text->text();
        return {};
    }
    using enum gameplay::EntityKind;
    switch (actor.kind) {
    case cow: return "Cow";
    case pig: return "Pig";
    case sheep: return "Sheep";
    case chicken: return "Chicken";
    case cod: return "Cod";
    case salmon: return "Salmon";
    case pufferfish: return "Pufferfish";
    case spider: return "Spider";
    case cave_spider: return "Cave Spider";
    case silverfish: return "Silverfish";
    case iron_golem: return "Iron Golem";
    case creeper: return "Creeper";
    case zombie: return "Zombie";
    case horse: return "Horse";
    case armor_stand: return "Armor Stand";
    case camel: return "Camel";
    case allay: return "Allay";
    case hoglin: return "Hoglin";
    case piglin: return "Piglin";
    case piglin_brute: return "Piglin Brute";
    case zoglin: return "Zoglin";
    case strider: return "Strider";
    case donkey: return "Donkey";
    case mule: return "Mule";
    case skeleton_horse: return "Skeleton Horse";
    case zombie_horse: return "Zombie Horse";
    case llama: return "Llama";
    case trader_llama: return "Trader Llama";
    case happy_ghast: return "Happy Ghast";
    case zombie_villager: return "Zombie Villager";
    case villager: {
        const auto job = actor.resident().profile.data.job;
        if (job == contracts::Profession::none) return "Villager";
        const auto index = static_cast<std::size_t>(job);
        if (index >= std::size(contracts::professions)) return {};
        std::string name{contracts::professions[index]};
        name[0] = static_cast<char>(name[0] - 'a' + 'A');
        return name;
    }
    case drowned: return "Drowned";
    case skeleton: return "Skeleton";
    case stray: return "Stray";
    case bogged: return "Bogged";
    case endermite: return "Endermite";
    case trident: return "Trident";
    default: return {};
    }
}

namespace {
template<class Visit>
std::expected<void, EntityTargetError> visit_entity_targets(
        const EntitySelector& parsed, const protocol::ContentTables& tables, const runtime::Engine* engine,
        contracts::DimensionId source, contracts::Vec3 origin, std::size_t* remaining, Visit& visit_match,
        const ActorSelection* execution = nullptr) {
    using Error = EntityTargetError;
    const auto& [uuid, selector, terms, type] = parsed;
    std::optional<gameplay::physics::Aabb> region;
    if (!engine || !contracts::valid_dimension(static_cast<std::uint8_t>(source)))
        return std::unexpected(Error::unavailable);
    if (!contracts::finite(origin) || !locate(selector, origin, region)) return std::unexpected(Error::invalid);
    if (selector.self && (!execution || !execution->self)) return std::unexpected(Error::unavailable);
    if (selector.needs_board() && (!execution || !execution->scores)) return std::unexpected(Error::unavailable);
    for (const auto level : contracts::level_order) {
        if (selector.self && level != execution->self->dimension) continue;
        if ((selector.shifted() || selector.distance) && level != source) continue;
        bool missing{};
        const auto visit = [&](const gameplay::Entity& e) {
            if (remaining) {
                if (!*remaining) { missing = true; return; }
                --*remaining;
            }
            if (!uuid && !selector.self && gameplay::dying_actor(e)) return;
            if (uuid && (*uuid == entity::Uuid{} || e.uuid != *uuid)) return;
            if (!type.empty() && (command_entity_type(e, tables.protocol()) == type) == terms.exclude) return;
            if (selector.level || selector.mode || !selector.excluded_modes.empty() ||
                (selector.advancements && !selector.advancements->empty())) return;
            if (!selector.name.empty() || !selector.excluded_names.empty()) {
                const auto name = actor_name(e);
                if (!name) { missing = true; return; }
                if ((!selector.name.empty() && selector.name != *name) ||
                    std::ranges::find(selector.excluded_names, *name) != selector.excluded_names.end()) return;
            }
            if (selector.needs_board()) {
                if (e.uuid == entity::Uuid{}) { missing = true; return; }
                if (!selector.teams.empty() && !gameplay::animal_species(e.kind) &&
                    !e.ground_hunter() && !e.fish_family()) return;
                const auto holder = e.uuid.text();
                if (!selector.teams.empty() && !selector.matches_team(execution->scores->membership(holder))) return;
                for (const auto& condition : selector.scores) {
                    const auto value = execution->scores->get({holder, condition.objective});
                    if (!value || !condition.range.contains(*value)) return;
                }
            }
            const auto tags = e.has_ground_body() ? e.hostile_mob().tags.values() :
                              e.kind == gameplay::EntityKind::eye_of_ender ? e.eye().tags.values() :
                              e.kind == gameplay::EntityKind::ominous_item_spawner ? e.ominous_item().tags.values() :
                              e.kind == gameplay::EntityKind::evoker_fangs ? e.fangs().tags.values() :
                              e.hanging() ? e.wall().tags.values() :
                              e.exhibition() ? e.exhibit().tags.values() :
                              e.fish_family() ? e.fish().tags.values() : e.projectile_tags().values();
            for (const auto& [tag, exclude] : terms.tags) {
                const bool found = tag.empty() ? tags.empty() : std::ranges::find(tags, tag) != tags.end();
                if (found == exclude) return;
            }
            if (region && !gameplay::entity_bounds(e).intersects(*region)) return;
            if (selector.yaw || selector.pitch) {
                const auto rotation = command_rotation(e);
                if (!rotation || !rotation->finite()) { missing = true; return; }
                if ((selector.yaw && !selector.yaw->contains(rotation->yaw)) ||
                    (selector.pitch && !selector.pitch->contains(rotation->pitch))) return;
            }
            const auto dx = origin.x - e.position.x, dy = origin.y - e.position.y, dz = origin.z - e.position.z;
            const auto distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!std::isfinite(distance)) { missing = true; return; }
            if (selector.distance && (distance < selector.distance->low || distance > selector.distance->high)) return;
            visit_match(EntityTarget{level, e.id, e.uuid},
                        selector.sort == Sort::nearest ? distance : (selector.sort == Sort::furthest ? -distance : 0.));
        };
        if (selector.self) {
            const auto self = engine->entity(level, execution->self->id);
            if (!self || self->uuid != execution->self->uuid) return std::unexpected(Error::unavailable);
            visit(*self);
        } else if (!engine->visit_loaded_entities(level, visit)) return std::unexpected(Error::unavailable);
        if (missing) return std::unexpected(Error::unavailable);
    }
    return {};
}
} // namespace

std::expected<std::vector<EntityTarget>, EntityTargetError> match_actor_group(
    std::string_view token, const protocol::ContentTables& tables, const runtime::Engine& engine,
    contracts::DimensionId source, contracts::Vec3 origin, std::span<const CommandPlayer> players,
    const ActorSelection& execution) {
    using Error = EntityTargetError;
    auto parsed = parse_entity_target(token, tables, true, true, true);
    if (!parsed) return std::unexpected(parsed.error());
    const auto& [uuid, selector, terms, type] = *parsed;
    if (selector.self || !execution.remaining) return std::unexpected(Error::invalid);
    struct Hit { double rank; EntityTarget ref; };
    std::vector<Hit> hits;
    const auto better = [](const Hit& left, const Hit& right) {
        if (left.rank != right.rank) return left.rank < right.rank;
        if (left.ref.dimension != right.ref.dimension) return left.ref.dimension < right.ref.dimension;
        if (left.ref.id != right.ref.id) return left.ref.id < right.ref.id;
        return std::pair{left.ref.uuid.high, left.ref.uuid.low} < std::pair{right.ref.uuid.high, right.ref.uuid.low};
    };
    const auto collect = [&](EntityTarget target, double rank) {
        Hit hit{rank, target};
        if (selector.limit != 1 || hits.empty()) hits.push_back(hit);
        else if (better(hit, hits.front())) hits.front() = hit;
    };
    bool users = type.empty() || (type == "minecraft:player") != terms.exclude;
    // Until player tags are available the roster represents an empty set.
    for (const auto& [tag, exclude] : terms.tags)
        if (tag.empty() == exclude) users = false;
    if (users) {
        auto& remaining = *execution.remaining;
        if (players.size() > remaining) return std::unexpected(Error::unavailable);
        remaining -= players.size();
        CommandPlayer context{};
        context.dimension = source;
        context.position = origin;
        context.adventure = true;
        const auto player = [&](const CommandPlayer& p, double rank) {
            const entity::Uuid key{p.key.hi, p.key.lo};
            if (!uuid || *uuid == key) collect({p.dimension, {}, key}, rank);
        };
        if (!each_candidate(selector, &context, players, execution.scores, player, true))
            return std::unexpected(Error::unavailable);
    }
    if ((!uuid || hits.empty()) && (type != "minecraft:player" || terms.exclude)) {
        if (const auto ok = visit_entity_targets(*parsed, tables, &engine, source, origin, execution.remaining,
                                                  collect, &execution); !ok) return std::unexpected(ok.error());
    }
    std::ranges::sort(hits, better);
    if (selector.limit && hits.size() > static_cast<std::size_t>(*selector.limit)) hits.resize(*selector.limit);
    std::vector<EntityTarget> result;
    result.reserve(hits.size());
    for (const auto& hit : hits) result.push_back(hit.ref);
    return result;
}

std::expected<std::size_t, EntityTargetError> count_entity_targets(
        std::string_view token, const protocol::ContentTables& tables, const runtime::Engine& engine,
        contracts::DimensionId source, contracts::Vec3 origin, std::span<const CommandPlayer> players,
        std::size_t& remaining) {
    auto parsed = parse_entity_target(token, tables, true);
    if (!parsed) return std::unexpected(parsed.error());
    if (parsed->uuid && *parsed->uuid != entity::Uuid{}) {
        if (players.size() > remaining) return std::unexpected(EntityTargetError::unavailable);
        remaining -= players.size();
        for (const auto& p : players)
            if (p.key.hi == parsed->uuid->high && p.key.lo == parsed->uuid->low) return 1;
    }
    std::size_t count{};
    const auto increment = [&](const EntityTarget&, double) { ++count; };
    const auto ok = visit_entity_targets(*parsed, tables, &engine, source, origin, &remaining, increment);
    if (!ok) return std::unexpected(ok.error());
    if (parsed->selector.limit) count = std::min(count, static_cast<std::size_t>(*parsed->selector.limit));
    return count;
}

std::expected<std::vector<EntityTarget>, EntityTargetError> match_entity_targets(
    std::string_view token, const protocol::ContentTables& tables, const runtime::Engine* engine,
    contracts::DimensionId source, contracts::Vec3 origin, bool multiple, const ActorSelection* execution) {
    auto parsed = parse_entity_target(token, tables, multiple, execution != nullptr);
    if (!parsed) return std::unexpected(parsed.error());
    const auto& selector = parsed->selector;
    struct Hit {
        double rank;
        EntityTarget target;
    };
    const auto better = [](const Hit& a, const Hit& b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        if (a.target.dimension != b.target.dimension) return a.target.dimension < b.target.dimension;
        return a.target.id < b.target.id;
    };
    // Keep one hit for a single selector, even with a large loaded world.
    // Never allocate from the supplied limit or depend on visitation order.
    std::vector<Hit> hits;
    const auto collect = [&](const EntityTarget& target, double rank) {
        const Hit hit{rank, target};
        if (selector.limit != 1 || hits.empty()) hits.push_back(hit);
        else if (better(hit, hits.front())) hits.front() = hit;
    };
    const auto ok = visit_entity_targets(*parsed, tables, engine, source, origin,
                                         execution ? execution->remaining : nullptr, collect, execution);
    if (!ok) return std::unexpected(ok.error());
    std::ranges::sort(hits, better);
    if (selector.limit && hits.size() > static_cast<std::size_t>(*selector.limit)) hits.resize(*selector.limit);
    std::vector<EntityTarget> result;
    result.reserve(hits.size());
    for (const auto& hit : hits) result.push_back(hit.target);
    return result;
}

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
        const auto from = option_end(remaining);
        if (from == remaining.npos) return result;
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
    // A positioned command block can measure distance and select
    // players without acquiring a player identity, including UUID zero.
    if (!source && origin && dimension && allow_position) {
        source.emplace();
        source->position = *origin;
        source->dimension = *dimension;
        source->adventure = true;
    }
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

std::size_t player_target_size(std::string_view text) {
    if (!text.starts_with('@') || text.size() < 3 || text[2] != '[') return std::min(text.find(' '), text.size());
    unsigned depth = 0;
    char quote = 0;
    for (std::size_t i = 2; i < text.size(); ++i) {
        const char c = text[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') quote = c;
        else if (c == '[' || c == '{') ++depth;
        else if ((c == ']' || c == '}') && !--depth) return i + 1;
    }
    return text.npos;
}

std::string compact_player_target(std::string_view token) {
    std::string out;
    out.reserve(token.size());
    char quote = 0;
    for (std::size_t i = 0; i < token.size(); ++i) {
        const char c = token[i];
        if (quote) {
            if (c == '\\' && i + 1 < token.size()) out += token[i++];
            else if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') quote = c;
        else if (c == ' ') {
            // A space inside an unquoted word is an error for the parser.
            constexpr std::string_view marks = "[]{},=";
            const auto next = token.find_first_not_of(' ', i);
            if (next == token.npos || marks.contains(token[next]) || (!out.empty() && marks.contains(out.back()))) continue;
        }
        out += token[i];
    }
    return out;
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
    if (selector->needs_board() && !scores) return std::unexpected("A settled scoreboard is required.");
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
