// SPDX-License-Identifier: AGPL-3.0-only
#include "suggestions.hpp"
#include "suggestion_names.hpp"
#include "../data/structure_archive.hpp"
#include "../protocol/sound_tables.hpp"
#include "../server/item_predicate.hpp"
#include "../server/snbt_suggestions.hpp"
#include <circuit/contracts/statistic_names.hpp>
#include <circuit/auth/json.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/protocol/components.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <optional>
#include <set>

namespace circuit::view {
namespace {
using menu_detail::Node;
using View = std::string_view;
constexpr auto npos = View::npos;

// Parser ids of protocol 772. Those of 769 are one lower from `component` on
// and two lower from `mirror` on.
enum Kind : std::int32_t {
    literal = -1, boolean = 0, decimal = 1, scale = 2, integer = 3, string = 5, entity = 6, profile = 7, block_pos = 8, column_pos = 9,
    vec3 = 10, vec2 = 11, block_state = 12, block_predicate = 13, item_stack = 14, item_predicate = 15, color = 16, hex_color = 17,
    component = 18, style = 19, message = 20, compound = 21, nbt = 22, nbt_path = 23, objective = 24, criteria = 25, operation = 26,
    particle = 27, angle = 28, rotation = 29, scoreboard_slot = 30, score_holder = 31, swizzle = 32, team = 33, item_slot = 34,
    item_slots = 35, resource_location = 36, function = 37, anchor = 38, int_range = 39, float_range = 40, dimension = 41, gamemode = 42,
    time = 43, resource_or_tag = 44, resource_or_tag_key = 45, resource = 46, resource_key = 47, mirror = 49, turn = 50,
    heightmap = 51, loot_table = 52, predicate = 53, item_modifier = 54, dialog = 55,
};

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }
std::string lower(View text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](char c) { return lower(c); });
    return out;
}
bool id_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-' || c == '/' || c == ':';
}
bool bare_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-' || c == '+';
}
std::string qualified(View id) { return id.contains(':') ? std::string(id) : "minecraft:" + std::string(id); }

// Whether `text` or one of its words starts with `prefix`.
bool matches(View prefix, View text) {
    const auto whole = lower(text), start = lower(prefix);
    View rest = whole;
    while (!rest.starts_with(start)) {
        const auto split = rest.find_first_of("_./");
        if (split == npos) return false;
        rest.remove_prefix(split + 1);
    }
    return true;
}
// Resource ids also match by their path in the default namespace.
bool matches_id(View prefix, View id) {
    if (prefix.contains(':')) return matches(prefix, id);
    const auto colon = id.find(':');
    return matches(prefix, id.substr(0, colon)) || (id.starts_with("minecraft:") && matches(prefix, id.substr(colon + 1)));
}

// The end of a quoted string, or npos while it is open.
std::size_t quoted(View s) {
    for (std::size_t i = 1; i < s.size(); ++i) {
        if (s[i] == '\\') ++i;
        else if (s[i] == s[0]) return i + 1;
    }
    return npos;
}
// The end of a bracketed value with nested brackets and strings.
std::size_t balanced(View s) {
    std::string open;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"' || c == '\'') {
            const auto end = quoted(s.substr(i));
            if (end == npos) return npos;
            i += end - 1;
            continue;
        }
        if (c == '{' || c == '[') open += c == '{' ? '}' : ']';
        else if (c == '}' || c == ']') {
            if (open.empty() || open.back() != c) return npos;
            open.pop_back();
        }
        if (open.empty()) return i + 1;
    }
    return npos;
}
std::size_t value_end(View s, View stops) {
    if (s.empty()) return npos;
    if (s[0] == '{' || s[0] == '[') return balanced(s);
    if (s[0] == '"' || s[0] == '\'') return quoted(s);
    const auto end = std::min(s.find_first_of(stops), s.size());
    return end ? end : npos;
}
std::size_t word_end(View s) { return std::min(s.find(' '), s.size()); }
std::size_t run(View s, bool (*accept)(char)) {
    std::size_t n{};
    while (n < s.size() && accept(s[n])) ++n;
    return n;
}

struct Selector {
    std::size_t end{npos};  // complete up to here
    std::size_t start{};    // where the hints below apply
    std::vector<Suggestion> hints{};
    bool names{};           // names of online players fit too
};

constexpr View heads[]{"@a", "@e", "@n", "@p", "@r", "@s"};
View head_tooltip(char head) {
    switch (head) {
    case 'a': return "argument.entity.selector.allPlayers";
    case 'e': return "argument.entity.selector.allEntities";
    case 'n': return "argument.entity.selector.nearestEntity";
    case 'p': return "argument.entity.selector.nearestPlayer";
    case 'r': return "argument.entity.selector.randomPlayer";
    default: return "argument.entity.selector.self";
    }
}

class Engine {
public:
    Engine(std::span<const Node> tree, View text, const SuggestionSource& source)
        : tree_(tree), text_(text), source_(source), modern_(source.bundle.protocol == 772) {}

    Suggestions run() {
        const std::size_t begin = text_.starts_with('/') ? 1 : 0;
        const auto place = walk(0, begin, source_.permitted.empty() ? nowhere : 0);
        if (cut_) return {};
        std::vector<std::pair<std::size_t, Suggestion>> found;
        const auto rest = text_.substr(place.start);
        const auto exact = [&](std::size_t start, std::vector<Suggestion> options) {
            for (auto& option : options)
                if (option.text != text_.substr(start)) found.emplace_back(start, std::move(option));
        };
        const auto folded = lower(rest);
        bool suffixes{};
        for (const auto child : tree_[place.node].children) {
            const auto& node = tree_[child];
            if (kind(node) == literal) {
                if (lower(node.name).starts_with(folded)) exact(place.start, {{node.name}});
                continue;
            }
            auto [offset, options] = list(node, rest, place.path);
            if (!options.empty() && (kind(node) == component || kind(node) == nbt)) suffixes = true;
            exact(place.start + offset, std::move(options));
        }
        if (found.empty()) return {};
        // One range covers them all; a later start keeps what precedes it.
        const auto start = std::ranges::min(found, {}, [](const auto& entry) { return entry.first; }).first;
        std::set<Suggestion> unique;
        for (auto& [from, option] : found) {
            option.text.insert(0, text_.substr(start, from - start));
            unique.insert(std::move(option));
        }
        Suggestions result;
        result.matches.assign(unique.begin(), unique.end());
        std::ranges::stable_sort(result.matches, [suffixes](const Suggestion& a, const Suggestion& b) {
            // The two spellings of each SNBT suffix come lower case first.
            if (suffixes && a.text.size() == 1 && b.text.size() == 1 && lower(a.text[0]) == lower(b.text[0]))
                return a.text > b.text;
            return lower(a.text) < lower(b.text);
        });
        if (result.matches.size() > max_suggestions) result.matches.resize(max_suggestions);
        result.start = static_cast<std::int32_t>(units(text_.substr(0, start)));
        result.length = static_cast<std::int32_t>(units(text_.substr(start)));
        return result;
    }

private:
    using Path = std::vector<std::pair<std::int32_t, View>>;
    struct Place {
        std::int32_t node{};
        std::size_t start{};
        bool complete{}, failed{};
        Path path{};
    };
    using Hints = std::pair<std::size_t, std::vector<Suggestion>>; // offset in the argument

    // A request can hold thousands of nested `execute` parts. Nobody completes
    // a command this deep, and following one costs time and stack.
    static constexpr std::size_t max_depth = 512, max_visits = 4096;
    // No position in the caller's own tree: the whole tree is theirs.
    static constexpr std::int32_t nowhere = -1;

    std::span<const Node> tree_;
    View text_;
    const SuggestionSource& source_;
    bool modern_;
    Path path_{};             // the arguments before the place being read
    std::size_t visits_{};
    bool cut_{};              // the request nests too deeply
    mutable std::vector<std::string> entity_types_{};

    static std::size_t units(View text) {
        std::size_t n{};
        for (const unsigned char c : text) n += (c & 0xc0) != 0x80 ? 1 + (c >= 0xf0) : 0;
        return n;
    }
    std::int32_t kind(const Node& node) const {
        // The minecart experiment adds an integer argument to the
        // recorded tree. Its name is a placeholder on the wire.
        if (!node.recorded) return node.parser == menu_detail::Parser::integer ? integer : literal;
        const auto id = node.recorded->id;
        return modern_ || id < 17 ? id : id < 47 ? id + 1 : id + 2;
    }
    static std::uint8_t property(const Node& node) {
        const auto& bytes = node.recorded->properties;
        return bytes.empty() ? 0 : std::to_integer<std::uint8_t>(bytes.front());
    }
    static View registry(const Node& node) {
        const auto& bytes = node.recorded->properties;
        const View text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return text.empty() ? text : text.substr(1 + sizeof("minecraft:") - 1);
    }

    // The deepest place the request reaches, chosen as the servers do: a
    // branch that reads everything, else one without an error, else the first.
    // `own` is the same node in the caller's own tree, or `nowhere`.
    Place walk(std::int32_t id, std::size_t pos, std::int32_t own) {
        const auto& children = tree_[id].children;
        if (path_.size() >= max_depth || ++visits_ > max_visits) {
            cut_ = true;
            return {id, pos, false, true, {}};
        }
        const auto rest = text_.substr(pos);
        const auto word = rest.substr(0, word_end(rest));
        std::vector<std::int32_t> candidates;
        for (const auto child : children)
            if (kind(tree_[child]) == literal && tree_[child].name == word) candidates = {child};
        if (candidates.empty())
            for (const auto child : children)
                if (kind(tree_[child]) != literal) candidates.push_back(child);
        std::optional<Place> best;
        bool failed{};
        for (const auto child : candidates) {
            const auto& node = tree_[child];
            const auto permitted = own == nowhere ? std::optional(nowhere) : allowed(own, node);
            if (!permitted) {
                failed = true;
                continue;
            }
            const auto length = kind(node) == literal ? word.size() : measure(node, rest);
            if (length == npos || (length < rest.size() && rest[length] != ' ')) {
                failed = true;
                continue;
            }
            Place place{id, pos, true, false, {}};
            if (length < rest.size()) {
                path_.emplace_back(child, rest.substr(0, length));
                const auto target = node.redirect >= 0 ? node.redirect : child;
                place = walk(target, pos + length + 1, *permitted);
                path_.pop_back();
            } else place.path = path_;
            const auto rank = [](const Place& p) { return p.complete * 2 + !p.failed; };
            if (!best || rank(place) > rank(*best)) best = std::move(place);
        }
        if (best) return std::move(*best);
        return {id, pos, false, failed || candidates.empty() ? !children.empty() : false, path_};
    }

    // The caller's own node for this one, a child of the node `own`, or
    // nothing when it is not theirs. The official servers name commands a
    // player may not use, but suggest nothing for their arguments.
    std::optional<std::int32_t> allowed(std::int32_t own, const Node& wanted) const {
        const auto tree = source_.permitted;
        for (const auto next : tree[own].children)
            if (tree[next].name == wanted.name && kind(tree[next]) == kind(wanted))
                return tree[next].redirect >= 0 ? tree[next].redirect : next;
        return {};
    }

    static std::optional<double> number(View s) {
        double value{};
        if (s.starts_with('+')) return {};
        const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), value, std::chars_format::fixed);
        if (error != std::errc{} || end != s.data() + s.size()) return {};
        return value;
    }
    static bool coordinate(View s, bool whole) {
        if (s.starts_with('~') || s.starts_with('^')) {
            s.remove_prefix(1);
            return s.empty() || number(s);
        }
        return !s.empty() && number(s) && !(whole && s.contains('.'));
    }
    static std::size_t coordinates(View s, int count, bool whole) {
        std::size_t pos{};
        const bool local = s.starts_with('^');
        if (local && count != 3) return npos;
        for (int i = 0; i < count; ++i) {
            if (i && (pos >= s.size() || s[pos++] != ' ')) return npos;
            const auto part = s.substr(pos, word_end(s.substr(pos)));
            if (!coordinate(part, whole) || part.starts_with('^') != local) return npos;
            pos += part.size();
        }
        return pos;
    }
    static std::size_t numeric(View s, bool whole) {
        const auto word = s.substr(0, word_end(s));
        return number(word) && !(whole && word.contains('.')) ? word.size() : npos;
    }

    std::optional<View> block_id(View s, std::size_t& end) const {
        end = circuit::view::run(s, id_char);
        if (!end || !source_.tables || !source_.tables->default_state(qualified(s.substr(0, end)))) return {};
        return s.substr(0, end);
    }

    // The length of the argument at the start of `s`, or npos if the
    // servers would refuse it.
    std::size_t measure(const Node& node, View s) const {
        const auto word = s.substr(0, word_end(s));
        const auto one_of = [&](std::vector<Suggestion> options) {
            return std::ranges::contains(options, word, [](const Suggestion& o) { return View(o.text); }) ? word.size() : npos;
        };
        const auto id = [&](View text) { return !text.empty() && std::ranges::all_of(text, id_char) && std::ranges::count(text, ':') <= 1; };
        switch (kind(node)) {
        case boolean: return word == "true" || word == "false" ? word.size() : npos;
        case decimal: case scale: return numeric(s, false);
        case integer: return numeric(s, true);
        case string:
            if (property(node) == 2) return s.size();
            if (property(node) == 1 && (s.starts_with('"') || s.starts_with('\''))) return quoted(s);
            return circuit::view::run(s, bare_char);
        case message: return s.size();
        case entity: case score_holder: case profile: {
            if (kind(node) == score_holder && !s.starts_with('@')) return word.empty() ? npos : word.size();
            if (!s.starts_with('@')) return word.empty() || (kind(node) == entity && !std::ranges::all_of(word, bare_char)) ? npos : word.size();
            const auto parsed = selector(s);
            if (parsed.end == npos) return npos;
            const auto text = s.substr(0, parsed.end);
            const bool single = kind(node) == score_holder ? !(property(node) & 1) : kind(node) == entity && (property(node) & 1);
            if (single && (text[1] == 'a' || text[1] == 'e') && !text.contains("limit=1,") && !text.contains("limit=1]")) return npos;
            return parsed.end;
        }
        case block_pos: return coordinates(s, 3, true);
        case column_pos: return coordinates(s, 2, true);
        case vec3: return coordinates(s, 3, false);
        case vec2: case rotation: return coordinates(s, 2, false);
        case angle: return coordinates(s, 1, false);
        case block_state: case block_predicate: return block(s, kind(node) == block_predicate).first;
        case item_stack: case item_predicate: return item(s, kind(node) == item_predicate).first;
        case component: case style: case compound: case nbt: {
            const auto end = value_end(s, " ");
            return kind(node) == compound && !s.starts_with('{') ? npos : end;
        }
        case nbt_path: {
            std::size_t i{};
            while (i < s.size() && s[i] != ' ') {
                const auto step = s[i] == '{' || s[i] == '[' ? balanced(s.substr(i)) : s[i] == '"' || s[i] == '\'' ? quoted(s.substr(i)) : 1;
                if (step == npos) return npos;
                i += step;
            }
            return i ? i : npos;
        }
        case particle: {
            const auto n = circuit::view::run(s, id_char);
            if (!n) return npos;
            if (n < s.size() && s[n] == '{') {
                const auto end = balanced(s.substr(n));
                return end == npos ? npos : n + end;
            }
            return n;
        }
        case swizzle: {
            std::set<char> axes(word.begin(), word.end());
            return !word.empty() && axes.size() == word.size() && word.find_first_not_of("xyz") == npos ? word.size() : npos;
        }
        case int_range: case float_range: return word.empty() ? npos : word.size();
        case time: {
            auto digits = word;
            if (!digits.empty() && View("dst").contains(digits.back())) digits.remove_suffix(1);
            return number(digits) ? word.size() : npos;
        }
        case function: case resource_or_tag: case resource_or_tag_key:
            return id(word.starts_with('#') ? word.substr(1) : word) ? word.size() : npos;
        case loot_table: case predicate: case item_modifier: case dialog:
            return s.starts_with('{') || s.starts_with('[') ? balanced(s) : id(word) ? word.size() : npos;
        case resource_location: // an empty id is one too
            if (word.empty()) return 0;
            [[fallthrough]];
        case dimension: case resource: case resource_key: return id(word) ? word.size() : npos;
        case color: case operation: case gamemode: case mirror: case turn: case heightmap: case anchor: case scoreboard_slot:
        case item_slot: case item_slots:
            return one_of(fixed(kind(node)));
        case hex_color: case criteria: case objective: case team: return word.empty() ? npos : word.size();
        default: return npos;
        }
    }

    // ---- lists -------------------------------------------------------

    static std::vector<Suggestion> of(std::initializer_list<View> words) {
        std::vector<Suggestion> out;
        for (const auto word : words) out.push_back({std::string(word)});
        return out;
    }
    std::vector<Suggestion> fixed(std::int32_t kind) const {
        static constexpr View colors[]{"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple", "gold", "gray",
                                       "dark_gray", "blue", "green", "aqua", "red", "light_purple", "yellow", "white"};
        std::vector<Suggestion> out;
        switch (kind) {
        case color:
            for (const auto name : colors) out.push_back({std::string(name)});
            out.push_back({"reset"});
            return out;
        case scoreboard_slot:
            out = of({"list", "sidebar", "below_name"});
            for (const auto name : colors) out.push_back({"sidebar.team." + std::string(name)});
            return out;
        case operation: return of({"%=", "*=", "+=", "-=", "/=", "<", "=", ">", "><"});
        case gamemode: return of({"survival", "creative", "adventure", "spectator"});
        case mirror: return of({"none", "left_right", "front_back"});
        case turn: return of({"none", "clockwise_90", "180", "counterclockwise_90"});
        case heightmap: return of({"motion_blocking", "motion_blocking_no_leaves", "ocean_floor", "world_surface"});
        case anchor: return of({"eyes", "feet"});
        case item_slot: case item_slots: {
            const auto numbered = [&](View name, int count) {
                for (int i = 0; i < count; ++i) out.push_back({std::string(name) + std::to_string(i)});
                if (kind == item_slots) out.push_back({std::string(name) + "*"});
            };
            numbered("container.", 54);
            numbered("hotbar.", 9);
            numbered("inventory.", 27);
            numbered("enderchest.", 27);
            numbered("villager.", 8);
            numbered("horse.", 15);
            numbered("player.crafting.", 4);
            for (const auto name : {"armor.body", "armor.chest", "armor.feet", "armor.head", "armor.legs", "contents", "horse.chest",
                                    "player.cursor", "weapon", "weapon.mainhand", "weapon.offhand"})
                out.push_back({name});
            out.push_back({modern_ ? "saddle" : "horse.saddle"});
            if (kind == item_slots) out.insert(out.end(), {{"armor.*"}, {"weapon.*"}});
            return out;
        }
        default: return out;
        }
    }

    std::vector<View> known(std::span<const listed::Name> names) const {
        std::vector<View> out;
        for (const auto& name : names)
            if (modern_ || !name.later) out.push_back(name.id);
        return out;
    }
    std::vector<std::string> registry_names(View name) const {
        std::vector<std::string> out;
        const auto* tables = source_.tables;
        const auto minecraft = [&](const auto& names) {
            for (const auto entry : names) out.push_back(qualified(entry));
        };
        if (name == "item" && tables) {
            for (std::uint32_t i = 0; i < tables->item_count(); ++i) out.emplace_back(*tables->item_name(static_cast<std::int32_t>(i)));
        } else if (name == "block" && tables) {
            for (std::uint32_t i = 0; i < tables->block_count(); ++i) out.emplace_back(*tables->block_name(static_cast<std::int32_t>(i)));
        } else if (name == "entity_type" && tables) {
            minecraft(tables->entity_names());
        } else if (name == "mob_effect") {
            minecraft(gameplay::effects::names());
        } else if (name == "attribute") {
            minecraft(known(listed::attributes));
        } else if (name == "point_of_interest_type") {
            minecraft(server::point_of_interest_names(source_.bundle.protocol));
        } else if (const auto* synced = server::synced_registries(source_.bundle.protocol)) {
            for (const auto& entry : *synced)
                if (entry.registry.substr(entry.registry.find(':') + 1) == name) minecraft(entry.entries);
        }
        if (out.empty() || (source_.data && source_.data->packs)) {
            if (source_.data && source_.data->packs)
                if (const auto* files = source_.data->packs->resources(name))
                    for (const auto& [id, text] : *files)
                        if (!std::ranges::contains(out, id)) out.push_back(id);
        }
        return out;
    }
    // A selector can name many types, and each is looked up.
    const std::vector<std::string>& entity_types() const {
        if (entity_types_.empty()) {
            entity_types_ = registry_names("entity_type");
            std::ranges::sort(entity_types_);
        }
        return entity_types_;
    }
    std::vector<std::string> tag_names(View registry) const {
        std::vector<std::string> out;
        if (!source_.data || !source_.data->packs) return out;
        const auto& tags = source_.data->packs->tags();
        if (const auto found = tags.find(std::string(registry)); found != tags.end())
            for (const auto& [id, members] : found->second) out.push_back(id);
        return out;
    }
    std::vector<std::string> live(NameList list, View subject = {}) const {
        return source_.names ? source_.names(list, subject) : std::vector<std::string>{};
    }

    static std::vector<Suggestion> filter_ids(std::vector<std::string> ids, View rest, View mark = {}) {
        const auto prefix = lower(rest);
        std::vector<Suggestion> out;
        if (!View(prefix).starts_with(mark)) {
            if (!prefix.empty()) return out;
        }
        const auto tail = prefix.empty() ? View(prefix) : View(prefix).substr(mark.size());
        for (const auto& id : ids)
            if (matches_id(tail, id)) out.push_back({std::string(mark) + id});
        return out;
    }
    static std::vector<Suggestion> filter(std::vector<Suggestion> options, View rest) {
        const auto prefix = lower(rest);
        std::erase_if(options, [&](const Suggestion& option) { return !matches(prefix, option.text); });
        return options;
    }
    static std::vector<Suggestion> plain(std::vector<std::string> names, View rest) {
        std::vector<Suggestion> out;
        const auto prefix = lower(rest);
        for (auto& name : names)
            if (matches(prefix, name)) out.push_back({std::move(name)});
        return out;
    }
    static void add(std::vector<Suggestion>& out, std::vector<Suggestion> more) {
        out.insert(out.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
    }

    Hints positions(View s, int count, bool whole) const {
        std::vector<View> parts;
        for (std::size_t pos = 0; pos < s.size();) {
            const auto part = s.substr(pos, word_end(s.substr(pos)));
            if (part.empty()) return {};
            parts.push_back(part);
            pos += part.size() + 1;
        }
        const auto given = parts.size();
        if (given >= static_cast<std::size_t>(count)) return {};
        std::string text;
        for (const auto part : parts) text += (text.empty() ? "" : " ") + std::string(part);
        const std::string mark = !s.empty() && s[0] == '^' ? "^" : "~";
        std::vector<Suggestion> out;
        std::vector<std::string> grown;
        for (auto i = given; i < static_cast<std::size_t>(count); ++i) {
            text += (text.empty() ? "" : " ") + mark;
            grown.push_back(text);
        }
        if (coordinates(text, count, whole) != text.size()) return {};
        for (auto& option : grown) out.push_back({std::move(option)});
        return {0, std::move(out)};
    }

    std::vector<Suggestion> people(View s) const {
        std::vector<Suggestion> out;
        for (const auto head : heads)
            if (head.starts_with(s)) out.push_back({std::string(head), std::string(head_tooltip(head[1]))});
        const auto prefix = lower(s);
        for (auto& name : live(NameList::players))
            if (lower(name).starts_with(prefix)) out.push_back({std::move(name)});
        return out;
    }

    // ---- selectors ---------------------------------------------------

    Selector selector(View s) const {
        Selector result;
        const auto heads_from = [&] {
            for (const auto head : heads) result.hints.push_back({std::string(head), std::string(head_tooltip(head[1]))});
        };
        if (s.size() < 2 || !View("aenprs").contains(s[1])) {
            if (s.size() <= 2) heads_from();
            return result;
        }
        const char head = s[1];
        if (s.size() == 2) {
            result.end = result.start = 2;
            result.hints = of({"["});
            return result;
        }
        if (s[2] != '[') {
            if (s[2] != ' ') return result;
            result.end = result.start = 2;
            result.hints = of({"["});
            return result;
        }
        static constexpr View keys[]{"advancements", "distance", "dx", "dy", "dz", "gamemode", "level", "limit", "name", "nbt", "predicate",
                                     "scores", "sort", "tag", "team", "type", "x", "x_rotation", "y", "y_rotation", "z"};
        std::set<View> used;
        if (head == 's') used.insert({"limit", "sort"});
        if (head == 'a' || head == 'p' || head == 'r') used.insert("type");
        const auto fields = [&](View prefix) {
            std::vector<Suggestion> out;
            for (const auto key : keys)
                if (!used.contains(key) && key.starts_with(prefix))
                    out.push_back({std::string(key) + "=", "argument.entity.options." + std::string(key) + ".description"});
            return out;
        };
        std::size_t pos = 3;
        const auto space = [&] { while (pos < s.size() && s[pos] == ' ') ++pos; };
        const auto offer = [&](std::size_t start, std::vector<Suggestion> hints) {
            result.start = start;
            result.hints = std::move(hints);
            return result;
        };
        space();
        if (pos < s.size() && s[pos] == ']') {
            result.end = pos + 1;
            return result;
        }
        while (true) {
            space();
            const auto key_start = pos;
            while (pos < s.size() && bare_char(s[pos])) ++pos;
            const auto key = s.substr(key_start, pos - key_start);
            if (pos == s.size()) {
                if (std::ranges::contains(keys, key) && used.contains(key)) return offer(pos, fields({}));
                return offer(key_start, fields(lower(key)));
            }
            if (!std::ranges::contains(keys, key) || used.contains(key)) return result;
            space();
            if (pos == s.size() || s[pos] != '=') return result;
            ++pos;
            space();
            const auto start = pos;
            const bool negated = pos < s.size() && s[pos] == '!';
            const auto value_start = negated ? pos + 1 : pos;
            const auto length = value_start < s.size() ? value_end(s.substr(value_start), " ,]") : npos;
            const auto value = s.substr(value_start, length == npos ? npos : length);
            pos = value_start + (length == npos ? (value_start < s.size() ? s.size() - value_start : 0) : length);
            const bool at_end = pos >= s.size();
            const bool free = key == "tag" || key == "nbt" || key == "predicate";
            if (key == "type" || key == "gamemode" || key == "sort") {
                static const std::vector<std::string> orders{"nearest", "furthest", "random", "arbitrary"},
                                                      modes{"survival", "creative", "adventure", "spectator"};
                const auto& options = key == "type" ? entity_types() : key == "sort" ? orders : modes;
                const bool tag = key == "type" && value.starts_with('#');
                const bool known = key == "type" ? !value.empty() && (tag || std::ranges::binary_search(options, qualified(value))) :
                                                   std::ranges::contains(options, value);
                if (!known) {
                    if (!at_end) return result;
                    const auto text = lower(s.substr(start));
                    std::vector<Suggestion> hints;
                    const auto offer_all = [&](View mark, const std::vector<std::string>& ids, bool resource) {
                        if (!mark.starts_with(View(text).substr(0, std::min(mark.size(), text.size())))) return;
                        const auto tail = View(text).substr(std::min(mark.size(), text.size()));
                        for (const auto& id : ids)
                            if (resource ? matches_id(tail, id) : View(id).starts_with(tail)) hints.push_back({std::string(mark) + id});
                    };
                    const bool plain_type = !used.contains(View("type="));
                    offer_all("!", options, key == "type");
                    if (key == "type") offer_all("!#", tag_names("entity_type"), true);
                    if (key != "type" ? !used.contains(View(key == "gamemode" ? "gamemode=" : "sort=")) : plain_type)
                        offer_all("", options, key == "type");
                    if (key == "type" && plain_type) offer_all("#", tag_names("entity_type"), true);
                    if (key == "sort") std::erase_if(hints, [](const Suggestion& hint) { return hint.text.starts_with('!'); });
                    return offer(start, std::move(hints));
                }
                // A negation leaves room for more of them, but not for a
                // plain value.
                if (negated) used.insert(key == "type" ? View("type=") : View("gamemode="));
            } else if (length == npos && key != "tag" && key != "team" && key != "name" && key != "predicate") {
                return result;
            } else if (length == npos && value_start < s.size() && (s[value_start] == '"' || s[value_start] == '\'')) {
                return result;
            }
            if (!free && !(negated && (key == "name" || key == "gamemode" || key == "type" || key == "team"))) used.insert(key);
            space();
            if (pos >= s.size()) return offer(pos, of({",", "]"}));
            if (s[pos] == ']') {
                result.end = pos + 1;
                return result;
            }
            if (s[pos] != ',') return result;
            ++pos;
        }
    }

    // ---- blocks and items --------------------------------------------

    using Choices = std::map<std::string, std::vector<std::string>, std::less<>>;
    static void properties_of(const protocol::ContentTables& tables, View block, Choices& out) {
        for (const auto& [name, values] : tables.properties(block)) {
            auto& known = out[std::string(name)];
            for (const auto value : values)
                if (!std::ranges::contains(known, value)) known.emplace_back(value);
        }
    }

    // The length of a complete block argument, and hints for the end of `s`.
    std::pair<std::size_t, Hints> block(View s, bool predicate) const {
        const bool tag = s.starts_with('#');
        const auto offer = [&](std::size_t start, std::vector<Suggestion> hints) {
            return std::pair<std::size_t, Hints>{npos, {start, std::move(hints)}};
        };
        const auto n = circuit::view::run(s.substr(tag), id_char) + tag;
        const auto id = s.substr(tag, n - tag);
        Choices properties;
        bool entity{};
        bool known{};
        if (tag && predicate && source_.data && source_.data->packs) {
            if (const auto* members = source_.data->packs->tag("block", qualified(id))) {
                known = true;
                for (const auto& member : *members) {
                    if (source_.tables) properties_of(*source_.tables, member, properties);
                    entity = entity || holds_data(member);
                }
            }
        } else if (std::size_t end{}; !tag && block_id(s, end)) {
            known = true;
            properties_of(*source_.tables, id, properties);
            entity = holds_data(id);
        }
        if (!known) {
            if (n < s.size() || (tag && !predicate)) return offer(0, {});
            auto hints = tag ? std::vector<Suggestion>{} : filter_ids(registry_names("block"), s);
            if (predicate && (tag || s.empty())) add(hints, filter_ids(tag_names("block"), s, "#"));
            return offer(0, std::move(hints));
        }
        std::vector<Suggestion> next;
        if (!properties.empty()) next.push_back({"["});
        if (entity) next.push_back({"{"});
        if (n == s.size()) return {n, {n, std::move(next)}};
        auto pos = n;
        if (s[pos] == '[') {
            ++pos;
            std::set<std::string, std::less<>> used;
            for (bool first = true;; first = false) {
                while (pos < s.size() && s[pos] == ' ') ++pos;
                if (pos < s.size() && s[pos] == ']' && first) { ++pos; break; }
                const auto key_start = pos;
                while (pos < s.size() && !View("=,] ").contains(s[pos])) ++pos;
                const auto key = s.substr(key_start, pos - key_start);
                const auto found = properties.find(key);
                if (pos == s.size()) {
                    if (found != properties.end() && !used.contains(key)) return offer(pos, of({"="}));
                    std::vector<Suggestion> hints;
                    if (first && key.empty()) hints.push_back({"]"});
                    for (const auto& [name, values] : properties)
                        if (!used.contains(name) && View(name).starts_with(lower(key))) hints.push_back({name + "="});
                    return offer(key_start, std::move(hints));
                }
                if (found == properties.end() || used.contains(key) || s[pos] != '=') return offer(0, {});
                ++pos;
                const auto value_start = pos;
                while (pos < s.size() && !View(",] ").contains(s[pos])) ++pos;
                const auto value = s.substr(value_start, pos - value_start);
                if (!std::ranges::contains(found->second, value)) {
                    if (pos < s.size()) return offer(0, {});
                    std::vector<Suggestion> hints;
                    for (const auto& choice : found->second) hints.push_back({choice});
                    if (tag) add(hints, of({",", "]"}));
                    return offer(value_start, std::move(hints));
                }
                used.emplace(key);
                if (pos == s.size()) return offer(pos, of({",", "]"}));
                if (s[pos] == ',') { ++pos; continue; }
                if (s[pos] == ']') { ++pos; break; }
                return offer(0, {});
            }
        }
        if (pos < s.size() && s[pos] == '{') {
            const auto end = balanced(s.substr(pos));
            return {end == npos ? npos : pos + end, {}};
        }
        return {pos, pos == s.size() && entity ? Hints{pos, of({"{"})} : Hints{}};
    }
    static bool holds_data(View block) {
        if (block.starts_with("minecraft:")) block.remove_prefix(10);
        return std::ranges::contains(listed::data_blocks, block) ||
               (block != "piston_head" && std::ranges::any_of(listed::data_block_endings, [&](View end) { return block.ends_with(end); }));
    }

    std::vector<std::string> component_names() const {
        std::vector<std::string> out;
        if (const auto* codec = protocol::ComponentCodec::for_protocol(source_.bundle.protocol))
            for (std::size_t i = 0; i < codec->type_count(); ++i) {
                const auto name = codec->type_name(static_cast<std::uint16_t>(i));
                if (name != "creative_slot_lock" && name != "map_post_processing") out.push_back("minecraft:" + std::string(name));
            }
        return out;
    }

    std::pair<std::size_t, Hints> item(View s, bool predicate) const {
        const auto offer = [&](std::size_t start, std::vector<Suggestion> hints) {
            return std::pair<std::size_t, Hints>{npos, {start, std::move(hints)}};
        };
        const bool tag = predicate && s.starts_with('#');
        const bool any = predicate && s.starts_with('*');
        const auto n = any ? 1 : circuit::view::run(s.substr(tag), id_char) + tag;
        const auto id = s.substr(tag, n - tag);
        const bool known = any || (tag ? source_.data && source_.data->packs && source_.data->packs->tag("item", qualified(id)) :
                                         !id.empty() && source_.tables && source_.tables->item_id(qualified(id)));
        if (!known) {
            // Capitals end an id, but still find names.
            if (tag) return n < s.size() ? offer(0, {}) : offer(1, filter_ids(tag_names("item"), id));
            auto hints = filter_ids(registry_names("item"), s);
            if (predicate && s.empty()) add(hints, of({"#", "*"}));
            return offer(0, std::move(hints));
        }
        if (n == s.size()) return {n, {n, of({"["})}};
        if (s[n] != '[') return {n, {}};
        auto names = component_names();
        if (predicate) names.push_back("minecraft:count");
        auto pos = n + 1;
        for (bool first = true;; first = false) {
            while (pos < s.size() && s[pos] == ' ') ++pos;
            if (first && pos < s.size() && s[pos] == ']') return {pos + 1, {}};
            const auto start = pos;
            const bool negated = pos < s.size() && s[pos] == '!';
            if (negated) ++pos;
            const auto name_start = pos;
            while (pos < s.size() && id_char(s[pos])) ++pos;
            const auto name = s.substr(name_start, pos - name_start);
            const bool complete = std::ranges::contains(names, qualified(name));
            if (pos == s.size()) {
                if (predicate) {
                    if (complete && !name.empty()) return offer(pos, of({",", "=", "]", "|", "~"}));
                    auto hints = filter_ids(names, name);
                    if (name.empty() && !negated) {
                        hints.push_back({"!"});
                        if (first) hints.push_back({"]"});
                    }
                    return offer(name_start, std::move(hints));
                }
                auto hints = filter_ids(names, name);
                if (!negated) {
                    for (auto& hint : hints) hint.text += '=';
                    hints.push_back({"!"});
                }
                return offer(negated ? name_start : start, std::move(hints));
            }
            if (!complete) return offer(0, {});
            if (s[pos] == '=' || (predicate && s[pos] == '~')) {
                ++pos;
                const auto length = value_end(s.substr(pos), predicate ? ",]|" : ",]");
                if (length == npos) return offer(0, {});
                pos += length;
            } else if (!negated && !predicate) return offer(0, {});
            while (pos < s.size() && s[pos] == ' ') ++pos;
            if (pos == s.size()) return offer(pos, predicate ? of({",", "]", "|"}) : of({",", "]"}));
            if (s[pos] == ']') return {pos + 1, {}};
            if (s[pos] != ',' && !(predicate && s[pos] == '|')) return offer(0, {});
            ++pos;
        }
    }

    std::vector<std::string> criteria_names() const {
        std::vector<std::string> out{"dummy", "trigger", "deathCount", "playerKillCount", "totalKillCount", "health", "xp", "level", "food",
                                     "air", "armor"};
        for (const auto& [name, tooltip] : fixed(color)) {
            if (name == "reset") continue;
            out.push_back("teamkill." + name);
            out.push_back("killedByTeam." + name);
        }
        const auto dotted = [](std::string id) {
            std::ranges::replace(id, ':', '.');
            return id;
        };
        const auto family = [&](View kind, const std::vector<std::string>& ids) {
            for (const auto& id : ids) out.push_back("minecraft." + std::string(kind) + ":" + dotted(id));
        };
        for (const auto name : contracts::statistic_names(source_.bundle.protocol).custom) out.push_back("minecraft.custom:" + dotted(qualified(name)));
        family("mined", registry_names("block"));
        for (const auto kind : {"crafted", "used", "broken", "picked_up", "dropped"}) family(kind, registry_names("item"));
        for (const auto kind : {"killed", "killed_by"}) family(kind, registry_names("entity_type"));
        return out;
    }

    // The names of an advancement's criteria.
    std::vector<std::string> requirements(View id) const {
        std::vector<std::string> out;
        const auto* files = source_.data && source_.data->packs ? source_.data->packs->resources("advancement") : nullptr;
        const auto file = files ? files->find(qualified(id)) : decltype(files->find({})){};
        if (!files || file == files->end()) return out;
        const auto document = auth::Json::parse(file->second);
        if (!document) return out;
        if (const auto* criteria = document->find("criteria"); criteria && criteria->kind() == auth::Json::Kind::object)
            for (const auto& [name, value] : criteria->members()) out.push_back(name);
        return out;
    }

    static View argument(const Path& path, std::span<const Node> tree, View name) {
        for (auto it = path.rbegin(); it != path.rend(); ++it)
            if (tree[it->first].name == name) return it->second;
        return {};
    }
    View root(const Path& path) const {
        for (auto it = path.rbegin(); it != path.rend(); ++it)
            if (std::ranges::contains(tree_[0].children, it->first)) return tree_[it->first].name;
        return {};
    }

    // Names only the server knows.
    std::vector<std::string> asked(const Node& node, View command, const Path& path) const {
        const auto kind = this->kind(node);
        if (kind == objective) return live(command == "trigger" ? NameList::triggers : NameList::unprimed, argument(path, tree_, "targets"));
        if (kind == decimal) return {"20"};
        if (kind == time) return argument(path, tree_, "step").empty() ? std::vector<std::string>{"60s", "1d", "3d"} : std::vector<std::string>{"1t", "1s"};
        if (kind == profile) {
            if (command == "deop") return live(NameList::operators);
            if (command == "pardon") return live(NameList::banned);
            if (command == "whitelist") return live(argument(path, tree_, "add").empty() ? NameList::listed : NameList::unlisted);
            return live(NameList::unlisted, "op");
        }
        if (kind == string) {
            if (command == "pardon-ip") return live(NameList::addresses);
            if (command == "tag") return live(NameList::entity_tags, argument(path, tree_, "targets"));
            if (command == "schedule") return live(NameList::scheduled);
            if (command == "datapack")
                return live(node.name == "name" && !argument(path, tree_, "enable").empty()
                    ? NameList::available_packs : NameList::enabled_packs);
            if (command == "advancement") return requirements(argument(path, tree_, "advancement"));
        }
        return {};
    }

    Hints list(const Node& node, View s, const Path& path) const {
        const auto kind = this->kind(node);
        const auto command = root(path);
        const bool asks = node.flags & 0x10;
        const auto at = [](std::vector<Suggestion> hints) { return Hints{0, std::move(hints)}; };
        switch (kind) {
        case component: case nbt: {
            if (!modern_) return {};
            std::vector<Suggestion> hints;
            for (const char c : server::snbt::suggestions(s)) hints.push_back({std::string(1, c)});
            return {s.size(), std::move(hints)};
        }
        case boolean: return at(filter(of({"true", "false"}), s));
        case string: case decimal:
            return asks ? at(plain(asked(node, command, path), s)) : Hints{};
        case time: {
            if (asks) return at(plain(asked(node, command, path), s));
            const auto digits = s.empty() ? 0 : std::min(s.find_first_not_of("0123456789."), s.size());
            if (!digits) return {};
            return {digits, filter(of({"d", "s", "t"}), s.substr(digits))};
        }
        case profile:
            if (asks) return at(plain(asked(node, command, path), s));
            [[fallthrough]];
        case entity: case score_holder: {
            if (!s.starts_with('@')) {
                auto found = people(s);
                if (!source_.selectors) std::erase_if(found, [](const Suggestion& hint) { return hint.text.starts_with('@'); });
                return at(std::move(found));
            }
            if (!source_.selectors) return {};
            auto found = selector(s);
            return {found.start, std::move(found.hints)};
        }
        case block_pos: return positions(s, 3, true);
        case column_pos: return positions(s, 2, true);
        case vec3: return positions(s, 3, false);
        case vec2: return positions(s, 2, false);
        case block_state: case block_predicate: return block(s, kind == block_predicate).second;
        case item_stack: case item_predicate: return item(s, kind == item_predicate).second;
        case color: case operation: case gamemode: case mirror: case turn: case heightmap: case anchor: case scoreboard_slot:
        case item_slot: case item_slots:
            return at(filter(fixed(kind), s));
        case criteria: return at(plain(criteria_names(), s));
        case objective: return at(plain(asks ? asked(node, command, path) : live(NameList::objectives), s));
        case team: return at(plain(live(NameList::teams), s));
        case particle: {
            std::vector<std::string> names;
            for (const auto name : known(listed::particles)) names.push_back(qualified(name));
            return at(filter_ids(std::move(names), s));
        }
        case dimension: return at(filter_ids({"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"}, s));
        case function: {
            auto hints = filter_ids(registry_names("function"), s);
            add(hints, filter_ids(tag_names("function"), s, "#"));
            return at(std::move(hints));
        }
        case resource_location: {
            if (!asks) return {};
            if (node.recorded->suggestions == "available_sounds") {
                std::vector<std::string> names;
                for (const auto name : protocol::detail::sound_table(source_.bundle.protocol)) names.push_back(qualified(name));
                return at(filter_ids(std::move(names), s));
            }
            // Neither an attribute modifier nor a game test names a boss bar.
            if (command == "attribute" || command == "test") return {};
            if (command == "bossbar" || node.name == "id") return at(filter_ids(live(NameList::bossbars), s));
            if (command == "place") {
                auto hints = filter_ids(registry_names("structure"), s);
                if (source_.data && source_.data->packs)
                    add(hints, filter_ids(data::StructureArchive::names(*source_.data->packs, source_.bundle), s));
                return at(std::move(hints));
            }
            if (command == "random") return at(filter_ids(live(NameList::sequences), s));
            return at(filter_ids(live(NameList::storages), s));
        }
        case resource_or_tag: case resource_or_tag_key: {
            auto hints = filter_ids(registry_names(registry(node)), s);
            add(hints, filter_ids(tag_names(registry(node)), s, "#"));
            return at(std::move(hints));
        }
        case resource: {
            auto hints = filter_ids(registry_names(registry(node)), s);
            if (asks) {
                std::erase_if(hints, [](const Suggestion& hint) { return hint.text == "minecraft:player" || hint.text == "minecraft:fishing_bobber"; });
                for (auto& hint : hints) {
                    hint.tooltip = "entity." + hint.text;
                    std::ranges::replace(hint.tooltip, ':', '.');
                }
            }
            return at(std::move(hints));
        }
        case resource_key:
            return registry(node) == "worldgen/template_pool" ? Hints{} : at(filter_ids(registry_names(registry(node)), s));
        case loot_table: return at(filter_ids(registry_names("loot_table"), s));
        case predicate: return at(filter_ids(registry_names("predicate"), s));
        case item_modifier: return at(filter_ids(registry_names("item_modifier"), s));
        case dialog: return at(filter_ids(registry_names("dialog"), s));
        default: return {};
        }
    }
};
} // namespace

Suggestions suggest(std::span<const Node> tree, std::string_view text, const SuggestionSource& source) {
    if (tree.empty() || text.size() > 32500) return {};
    return Engine(tree, text, source).run();
}
} // namespace circuit::view
