// SPDX-License-Identifier: AGPL-3.0-only
#include "entity_selector.hpp"
#include "command_reader.hpp"
#include "item_argument.hpp"
#include "nbt_path.hpp"
#include "recipe_book.hpp"
#include "snbt.hpp"
#include "../view/data_command.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/actor_action.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/scoreboard.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/runtime/engine.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>

namespace circuit::server::selector {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

constexpr std::string_view modes[]{"survival", "creative", "adventure", "spectator"};

std::string full_id(std::string_view id) {
    if (id.starts_with(':')) id.remove_prefix(1);
    return id.contains(':') ? std::string(id) : "minecraft:" + std::string(id);
}

// One selector from left to right. The first fault ends the reading.
class Reader {
public:
    Reader(std::string_view text, const protocol::ContentTables& tables) : text_(text), tables_(tables) {}

    std::expected<Selector, Fault> run(std::size_t& end) {
        head();
        if (!fault_ && at_ < text_.size() && text_[at_] == '[') {
            ++at_;
            options();
        }
        end = at_;
        if (fault_) return std::unexpected(std::move(*fault_));
        return std::move(out_);
    }

private:
    [[nodiscard]] char peek() const { return at_ < text_.size() ? text_[at_] : '\0'; }
    void blank() { while (peek() == ' ') ++at_; }
    bool fail(std::string key, std::size_t at, std::string detail = {}) {
        if (!fault_) fault_.emplace(std::move(key), at, std::move(detail));
        return false;
    }
    bool expect(char c) {
        if (peek() == c) return ++at_, true;
        return fail("parsing.expected", at_, std::string(1, c));
    }
    std::string_view plain() {
        const auto start = at_;
        while (at_ < text_.size() && word_character(text_[at_])) ++at_;
        return text_.substr(start, at_ - start);
    }
    std::string word() {
        const char quote = peek();
        if (quote != '"' && quote != '\'') return std::string(plain());
        std::string value;
        for (const auto start = at_++; ; ++at_) {
            if (at_ >= text_.size()) return fail("parsing.quote.expected.end", at_), std::string();
            char c = text_[at_];
            if (c == quote) return ++at_, value;
            if (c == '\\') {
                c = at_ + 1 < text_.size() ? text_[++at_] : '\0';
                if (c != quote && c != '\\') return fail("parsing.quote.escape", at_, std::string(1, c)), std::string();
            }
            value += c;
            (void)start;
        }
    }
    std::string_view identifier() {
        const auto start = at_;
        while (at_ < text_.size() && identifier_character(text_[at_])) ++at_;
        return text_.substr(start, at_ - start);
    }
    bool negated() {
        if (peek() != '!') return false;
        ++at_;
        blank();
        return true;
    }
    template<class T>
    std::optional<double> number(bool open) {
        const auto start = at_;
        while (at_ < text_.size() && ((text_[at_] >= '0' && text_[at_] <= '9') || text_[at_] == '-' || text_[at_] == '.') &&
               !(open && text_.substr(at_).starts_with(".."))) ++at_;
        const auto digits = text_.substr(start, at_ - start);
        if (digits.empty()) return {};
        T value{};
        const auto [last, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (error == std::errc{} && last == digits.data() + digits.size() && std::isfinite(static_cast<double>(value)))
            return static_cast<double>(value);
        at_ = start;
        fail(std::is_integral_v<T> ? "parsing.int.invalid" : "parsing.double.invalid", start, std::string(digits));
        return {};
    }
    template<class T>
    std::optional<Bounds> range(bool ordered = true) {
        const auto start = at_;
        Bounds bounds;
        bounds.low = number<T>(true);
        if (fault_) return {};
        if (text_.substr(at_).starts_with("..")) {
            at_ += 2;
            bounds.high = number<T>(true);
        } else bounds.high = bounds.low;
        if (fault_) return {};
        if (!bounds.low && !bounds.high) return fail("argument.range.empty", start), std::nullopt;
        if (ordered && bounds.low && bounds.high && *bounds.low > *bounds.high)
            return fail("argument.range.swapped", start), std::nullopt;
        return bounds;
    }
    std::optional<double> real() {
        const auto start = at_;
        const auto value = number<double>(false);
        if (!value) fail("parsing.double.expected", start);
        return value;
    }
    std::optional<bool> boolean() {
        const auto start = at_;
        const auto value = word();
        if (fault_) return {};
        if (value == "true" || value == "false") return value == "true";
        at_ = start;
        if (value.empty()) return fail("parsing.bool.expected", start), std::nullopt;
        return fail("parsing.bool.invalid", start, value), std::nullopt;
    }

    void head() {
        ++at_; // '@'
        if (at_ >= text_.size() || text_[at_] == ' ') return void(fail("argument.entity.selector.missing", at_));
        const char kind = text_[at_++];
        using enum Selector::Order;
        switch (kind) {
        case 'p': out_.players = true; out_.limit = 1; out_.order = nearest; break;
        case 'r': out_.players = true; out_.limit = 1; out_.order = random; break;
        case 'a': out_.players = true; break;
        case 'n': out_.limit = 1; out_.order = nearest; break;
        case 's': out_.self = true; break;
        case 'e': break;
        default:
            fail("argument.entity.selector.unknown", 1, "@" + std::string(1, kind));
        }
    }

    // An option of which one positive value excludes every other value.
    static bool open(const std::vector<Named>& list) { return list.empty() || list.back().exclude; }
    bool add(std::vector<Named>& list, std::string value, bool exclude) {
        list.push_back({std::move(value), exclude});
        return true;
    }

    void options() {
        blank();
        while (at_ < text_.size() && peek() != ']') {
            const auto start = at_;
            const auto key = word();
            if (fault_) return;
            const auto after = at_;
            const auto option = std::ranges::find(table, key, &Option::name);
            if (option == std::end(table)) return void(fail("argument.entity.options.unknown", start, key));
            if (!(this->*option->allowed)()) return void(fail("argument.entity.options.inapplicable", after, key));
            blank();
            if (peek() != '=') return void(fail("argument.entity.options.valueless", start, key));
            ++at_;
            blank();
            key_ = key;
            after_ = after;
            (this->*option->read)();
            if (fault_) return;
            blank();
            if (peek() == ',') {
                ++at_;
                blank();
                continue;
            }
            if (peek() != ']') break;
        }
        if (peek() != ']') return void(fail("argument.entity.options.unterminated", at_));
        ++at_;
    }

    bool late(const std::vector<Named>& list, bool exclude) {
        if (exclude || list.empty()) return false;
        return !fail("argument.entity.options.inapplicable", after_, key_);
    }
    void type() {
        const bool exclude = negated();
        const bool tag = peek() == '#';
        if (!exclude && !tag && late(out_.types, false)) return;
        const auto start = at_;
        if (tag) ++at_;
        const auto id = full_id(identifier());
        if (!tag && !tables_.entity_type(id)) {
            at_ = start;
            return void(fail("argument.entity.options.type.invalid", start, id));
        }
        add(out_.types, (tag ? "#" : "") + id, exclude);
    }
    void name() {
        const bool exclude = negated();
        if (late(out_.names, exclude)) return;
        auto value = word();
        if (!fault_) add(out_.names, std::move(value), exclude);
    }
    void tag() {
        const bool exclude = negated();
        add(out_.tags, std::string(plain()), exclude);
    }
    void team() {
        const bool exclude = negated();
        if (late(out_.teams, exclude)) return;
        add(out_.teams, std::string(plain()), exclude);
    }
    void mode() {
        const auto start = at_;
        const bool exclude = negated();
        if (late(out_.modes, exclude)) return;
        auto value = std::string(plain());
        if (!std::ranges::contains(modes, value)) return void(fail("argument.entity.options.mode.invalid", start, value));
        add(out_.modes, std::move(value), exclude);
    }
    void predicate() {
        const bool exclude = negated();
        add(out_.predicates, full_id(identifier()), exclude);
    }
    void distance() {
        const auto start = at_;
        auto bounds = range<double>();
        if (!bounds) return;
        if ((bounds->low && *bounds->low < 0) || (bounds->high && *bounds->high < 0))
            return void(fail("argument.entity.options.distance.negative", start));
        out_.distance = bounds;
    }
    void level() {
        const auto start = at_;
        auto bounds = range<std::int32_t>();
        if (!bounds) return;
        if ((bounds->low && *bounds->low < 0) || (bounds->high && *bounds->high < 0))
            return void(fail("argument.entity.options.level.negative", start));
        out_.level = bounds;
    }
    template<std::optional<double> Selector::*Field> bool unset() { return !(out_.*Field); }
    template<std::optional<double> Selector::*Field> void coordinate() { out_.*Field = real(); }
    template<std::optional<Bounds> Selector::*Field> bool unbound() { return !(out_.*Field); }
    template<std::optional<Bounds> Selector::*Field> void rotation() { out_.*Field = range<float>(false); }
    template<std::vector<Named> Selector::*Field> bool several() { return open(out_.*Field); }
    bool always() { return true; }
    bool any_type() {
        return !out_.players && (out_.types.empty() || out_.types.back().exclude || out_.types.back().text.starts_with('#'));
    }
    bool no_limit() { return !out_.self && !limited_; }
    bool no_order() { return !out_.self && !ordered_; }
    bool no_scores() { return !scored_; }
    bool no_advancements() { return !advanced_; }

    void limit() {
        const auto start = at_;
        const auto value = number<std::int32_t>(false);
        if (fault_) return;
        if (!value) return void(fail("parsing.int.expected", start));
        if (*value < 1) return void(fail("argument.entity.options.limit.toosmall", start));
        out_.limit = static_cast<std::int32_t>(*value);
        limited_ = true;
    }
    void sort() {
        const auto start = at_;
        const auto value = plain();
        constexpr std::string_view names[]{"arbitrary", "nearest", "furthest", "random"};
        const auto found = std::ranges::find(names, value);
        if (found == std::end(names)) {
            at_ = start;
            return void(fail("argument.entity.options.sort.irreversible", start, std::string(value)));
        }
        out_.order = static_cast<Selector::Order>(found - names);
        ordered_ = true;
    }
    // The entries between braces, separated by commas.
    template<class Entry> void group(Entry entry) {
        if (!expect('{')) return;
        blank();
        while (at_ < text_.size() && peek() != '}') {
            blank();
            entry();
            if (fault_) return;
            blank();
            if (peek() == ',') ++at_;
        }
        expect('}');
    }
    void scores() {
        scored_ = true;
        group([&] {
            const auto key = std::string(plain());
            blank();
            if (!expect('=')) return;
            blank();
            const auto bounds = range<std::int32_t>();
            if (!bounds) return;
            const auto old = std::ranges::find(out_.scores, key, &std::pair<std::string, Bounds>::first);
            if (old != out_.scores.end()) old->second = *bounds;
            else out_.scores.emplace_back(key, *bounds);
        });
    }
    void advancements() {
        advanced_ = true;
        group([&] {
            Advancement entry{full_id(identifier()), {}, {}};
            blank();
            if (!expect('=')) return;
            blank();
            if (peek() == '{') {
                group([&] {
                    const auto name = std::string(plain());
                    blank();
                    if (!expect('=')) return;
                    blank();
                    if (const auto value = boolean()) entry.criteria[name] = *value;
                });
            } else entry.done = boolean();
            if (!fault_) out_.advancements.push_back(std::move(entry));
        });
    }
    void nbt() {
        const bool exclude = negated();
        const auto start = at_;
        // 1.21.4 wants the opening brace; 1.21.8 looks at the finished value.
        const bool modern = tables_.protocol() == 772;
        if (!modern && !expect('{')) return;
        at_ = start;
        auto value = snbt::read(text_, start, modern);
        if (!value) {
            auto& error = value.error();
            fail(error.key, error.cursor.value_or(start));
            const auto word = [&](std::size_t i) {
                const auto* text = i < error.arguments.size() ? std::get_if<std::string>(&error.arguments[i]) : nullptr;
                return text ? *text : std::string();
            };
            fault_->detail = word(0);
            fault_->expected = word(1);
            fault_->whole = !error.cursor;
            return;
        }
        if (value->tag.type() != TagType::compound) return void(fail("argument.nbt.expected.compound", value->end));
        at_ = value->end;
        out_.data.push_back({std::move(value->tag), exclude});
    }

    struct Option {
        std::string_view name;
        bool (Reader::*allowed)();
        void (Reader::*read)();
    };
    static const Option table[21];

    std::string_view text_;
    const protocol::ContentTables& tables_;
    std::size_t at_{}, after_{};
    std::string key_;
    bool limited_{}, ordered_{}, scored_{}, advanced_{};
    Selector out_;
    std::optional<Fault> fault_;
};

const Reader::Option Reader::table[21]{
    {"name", &Reader::several<&Selector::names>, &Reader::name},
    {"distance", &Reader::unbound<&Selector::distance>, &Reader::distance},
    {"level", &Reader::unbound<&Selector::level>, &Reader::level},
    {"x", &Reader::unset<&Selector::x>, &Reader::coordinate<&Selector::x>},
    {"y", &Reader::unset<&Selector::y>, &Reader::coordinate<&Selector::y>},
    {"z", &Reader::unset<&Selector::z>, &Reader::coordinate<&Selector::z>},
    {"dx", &Reader::unset<&Selector::dx>, &Reader::coordinate<&Selector::dx>},
    {"dy", &Reader::unset<&Selector::dy>, &Reader::coordinate<&Selector::dy>},
    {"dz", &Reader::unset<&Selector::dz>, &Reader::coordinate<&Selector::dz>},
    {"x_rotation", &Reader::unbound<&Selector::pitch>, &Reader::rotation<&Selector::pitch>},
    {"y_rotation", &Reader::unbound<&Selector::yaw>, &Reader::rotation<&Selector::yaw>},
    {"limit", &Reader::no_limit, &Reader::limit},
    {"sort", &Reader::no_order, &Reader::sort},
    {"gamemode", &Reader::several<&Selector::modes>, &Reader::mode},
    {"team", &Reader::several<&Selector::teams>, &Reader::team},
    {"type", &Reader::any_type, &Reader::type},
    {"tag", &Reader::always, &Reader::tag},
    {"nbt", &Reader::always, &Reader::nbt},
    {"scores", &Reader::no_scores, &Reader::scores},
    {"advancements", &Reader::no_advancements, &Reader::advancements},
    {"predicate", &Reader::always, &Reader::predicate},
};

float wrap(float angle) {
    const auto reduced = std::fmod(angle, 360.f);
    return reduced >= 180.f ? reduced - 360.f : reduced < -180.f ? reduced + 360.f : reduced;
}
// Rotations form a circle; an absent bound is 0 below and -1 above.
bool turned(const Bounds& bounds, float angle) {
    const auto low = wrap(static_cast<float>(bounds.low.value_or(0))), high = wrap(static_cast<float>(bounds.high.value_or(-1)));
    const auto value = wrap(angle);
    return low > high ? value >= low || value <= high : value >= low && value <= high;
}

std::uint64_t mix(std::uint64_t v) {
    v += 0x9e3779b97f4a7c15ULL;
    v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9ULL;
    v = (v ^ (v >> 27)) * 0x94d049bb133111ebULL;
    return v ^ (v >> 31);
}

// What a data pack's predicate asks of a selected entity: its type, and the
// combinations of such tests. Any other condition has no answer here.
std::optional<bool> predicate(const auth::Json& node, std::string_view type, const data::DataPacks& packs, int depth = 0) {
    using Kind = auth::Json::Kind;
    if (depth > 16) return {};
    const auto all = [&](const auth::Json& list, bool any) -> std::optional<bool> {
        for (const auto& item : list.items()) {
            const auto value = predicate(item, type, packs, depth + 1);
            if (!value) return {};
            if (*value == any) return any;
        }
        return !any;
    };
    if (node.kind() == Kind::array) return all(node, false);
    const auto* name = node.string("condition");
    if (!name) return {};
    const auto kind = full_id(*name);
    if (kind == "minecraft:inverted") {
        const auto* term = node.find("term");
        const auto value = term ? predicate(*term, type, packs, depth + 1) : std::nullopt;
        if (!value) return {};
        return !*value;
    }
    if (kind == "minecraft:any_of" || kind == "minecraft:all_of") {
        const auto* terms = node.find("terms");
        if (!terms || terms->kind() != Kind::array) return {};
        return all(*terms, kind == "minecraft:any_of");
    }
    if (kind == "minecraft:reference") {
        const auto* id = node.string("name");
        const auto* sources = packs.resources("predicate");
        const auto found = id && sources ? sources->find(full_id(*id)) : decltype(sources->end()){};
        if (!id || !sources || found == sources->end()) return {};
        const auto root = auth::Json::parse(found->second);
        return root ? predicate(*root, type, packs, depth + 1) : std::nullopt;
    }
    if (kind != "minecraft:entity_properties") return {};
    const auto* entity = node.string("entity");
    const auto* test = node.find("predicate");
    if (!entity || *entity != "this" || !test || test->kind() != Kind::object) return {};
    for (const auto& [key, value] : test->members()) {
        if (key != "type") return {};
        const auto is = [&](const auth::Json& id) {
            if (!id.as_string().starts_with('#')) return full_id(id.as_string()) == type;
            const auto* members = packs.tag("entity_type", full_id(std::string_view(id.as_string()).substr(1)));
            return members && std::ranges::contains(*members, type);
        };
        if (!(value.kind() == Kind::array ? std::ranges::any_of(value.items(), is) : is(value))) return false;
    }
    return true;
}

// The visible text of a component in the server's language.
bool flatten(const Tag& label, const data::DataPacks* packs, std::string& out) {
    if (label.type() == TagType::string) return out += label.text(), true;
    if (label.type() == TagType::list) {
        for (const auto& item : label.items()) if (!flatten(storage_element(item), packs, out)) return false;
        return true;
    }
    if (label.type() != TagType::compound) return false;
    if (const auto* text = label.find("text")) out += text->text();
    else if (const auto* key = label.find("translate")) {
        if (label.find("with") || !packs) return false;
        const auto found = packs->language().find(key->text());
        if (found == packs->language().end()) return false;
        out += found->second;
    } else return false;
    const auto* extra = label.find("extra");
    return !extra || flatten(*extra, packs, out);
}
} // namespace

bool Selector::only_players() const {
    return players || std::ranges::any_of(types, [](const Named& t) { return !t.exclude && t.text == "minecraft:player"; });
}

std::expected<Selector, Fault> read(std::string_view text, const protocol::ContentTables& tables, std::size_t& end) {
    return Reader(text, tables).run(end);
}

std::size_t length(std::string_view text) {
    if (text.size() < 3 || text[0] != '@' || text[2] != '[') return std::min(text.find(' '), text.size());
    char quote{};
    std::size_t depth{};
    for (std::size_t i = 2; i < text.size(); ++i) {
        const char c = text[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') quote = c;
        else if (c == '[' || c == '{') ++depth;
        else if ((c == ']' || c == '}') && --depth == 0) return std::min(text.find(' ', i), text.size());
    }
    return text.size();
}

std::optional<entity::Uuid> loose_uuid(std::string_view text) {
    std::uint64_t groups[5]{};
    constexpr unsigned digits[]{8, 4, 4, 4, 12};
    for (std::size_t i = 0; i < 5; ++i) {
        const auto dash = text.find('-');
        if ((dash == text.npos) != (i == 4)) return {};
        const auto group = text.substr(0, dash);
        const auto [last, error] = std::from_chars(group.data(), group.data() + group.size(), groups[i], 16);
        if (group.empty() || group.size() > 16 || error != std::errc{} || last != group.data() + group.size()) return {};
        groups[i] &= (1ULL << (digits[i] * 4)) - 1;
        if (i < 4) text.remove_prefix(dash + 1);
    }
    return entity::Uuid{groups[0] << 32 | groups[1] << 16 | groups[2], groups[3] << 48 | groups[4]};
}

std::optional<Fault> check(std::string_view token, const protocol::ContentTables& tables, bool multiple, bool players) {
    if (!token.starts_with('@')) {
        // A UUID may name any entity, which no argument for players takes.
        if (loose_uuid(token)) return players ? std::optional<Fault>({"argument.player.entities", 0, {}, {}, true}) : std::nullopt;
        const bool name = !token.empty() && token.size() <= 16 && std::ranges::all_of(token, word_character);
        return name ? std::nullopt : std::optional<Fault>({"argument.entity.invalid"});
    }
    std::size_t end{};
    const auto parsed = read(token, tables, end);
    if (!parsed) return parsed.error();
    if (end != token.size()) return Fault{"command.expected.separator", end};
    if (!multiple && !parsed->single())
        return Fault{players ? "argument.player.toomany" : "argument.entity.toomany", 0, {}, {}, true};
    if (players && !parsed->only_players() && !parsed->self) return Fault{"argument.player.entities", 0, {}, {}, true};
    return {};
}

bool holds(const Tag& value, const Tag& pattern) {
    if (value.type() != pattern.type()) return false;
    if (pattern.type() == TagType::list) {
        if (pattern.items().empty()) return value.items().empty();
        return std::ranges::all_of(pattern.items(), [&](const Tag& wanted) {
            return std::ranges::any_of(value.items(), [&](const Tag& item) {
                return holds(storage_element(item), storage_element(wanted));
            });
        });
    }
    if (pattern.type() != TagType::compound) return pattern == value;
    for (std::size_t i = 0; i < pattern.keys().size(); ++i) {
        const auto* field = value.find(pattern.keys()[i]);
        if (!field || !holds(*field, pattern.items()[i])) return false;
    }
    return true;
}

namespace {
bool living(const gameplay::Entity& e) {
    return e.has_ground_body() || e.undead_family() || e.fish_family() || gameplay::animal_species(e.kind) ||
           e.kind == gameplay::EntityKind::endermite;
}

// Fields that a kind never stores, so that a selector over all kinds does
// not depend on whether each of them can be read back in full.
bool foreign(std::string_view field, bool alive, bool mob) {
    constexpr std::string_view health[]{"Health", "HurtTime", "DeathTime", "HurtByTimestamp", "AbsorptionAmount", "FallFlying",
                                        "Brain", "attributes", "active_effects"};
    constexpr std::string_view brain[]{"NoAI", "LeftHanded", "CanPickUpLoot", "PersistenceRequired", "DeathLootTable", "leash"};
    if (std::ranges::contains(health, field)) return !alive;
    if (std::ranges::contains(brain, field)) return !mob;
    return alive && field == "Item";
}
} // namespace

bool foreign(std::string_view field, const gameplay::Entity& e) {
    return foreign(field, living(e), living(e) && e.kind != gameplay::EntityKind::armor_stand);
}

std::optional<std::string> plain_name(const gameplay::Entity& entity, const protocol::ContentTables& tables, const data::DataPacks* packs) {
    if (!packs) return actor_name(entity);
    const auto label = view::data_entity_name(entity, tables);
    std::string text;
    if (!label || !flatten(*label, packs, text)) return {};
    return text;
}

std::expected<std::vector<EntityTarget>, EntityTargetError> match(
        const Selector& selector, const World& world, contracts::DimensionId source, contracts::Vec3 origin,
        const std::optional<EntityTarget>& self, std::size_t& remaining) {
    using Error = EntityTargetError;
    if (selector.x) origin.x = *selector.x;
    if (selector.y) origin.y = *selector.y;
    if (selector.z) origin.z = *selector.z;
    if (!contracts::finite(origin)) return std::unexpected(Error::invalid);
    std::optional<gameplay::physics::Aabb> region;
    if (selector.boxed()) {
        const auto side = [](double at, std::optional<double> d) {
            const auto n = d.value_or(0);
            return std::pair{at + std::min(0., n), at + std::max(0., n) + 1};
        };
        const auto [x0, x1] = side(origin.x, selector.dx);
        const auto [y0, y1] = side(origin.y, selector.dy);
        const auto [z0, z1] = side(origin.z, selector.dz);
        region.emplace(x0, y0, z0, x1, y1, z1);
    }
    if ((!selector.scores.empty() || !selector.teams.empty()) && !world.scores) return std::unexpected(Error::unavailable);
    bool missing{};

    // Tests which read the same for a player and for an entity.
    const auto board = [&](std::string_view holder) {
        if (!selector.teams.empty()) {
            const auto team = world.scores->membership(holder);
            if (!std::ranges::all_of(selector.teams, [&](const Named& t) { return (team == t.text) != t.exclude; })) return false;
        }
        return std::ranges::all_of(selector.scores, [&](const auto& entry) {
            const auto value = world.scores->get({std::string(holder), entry.first});
            return value && entry.second.contains(*value);
        });
    };
    const auto tagged = [&](std::span<const std::string> tags) {
        return std::ranges::all_of(selector.tags, [&](const Named& t) {
            return (t.text.empty() ? tags.empty() : std::ranges::contains(tags, t.text)) != t.exclude;
        });
    };
    const auto typed = [&](std::string_view type) {
        return std::ranges::all_of(selector.types, [&](const Named& t) {
            bool same = type == t.text;
            if (t.text.starts_with('#')) {
                const auto* members = world.packs ? world.packs->tag("entity_type", std::string_view(t.text).substr(1)) : nullptr;
                same = members && std::ranges::contains(*members, type);
            }
            return same != t.exclude;
        });
    };
    const auto approved = [&](std::string_view type, const EntityTarget& ref, contracts::Vec3 at) {
        for (const auto& test : selector.predicates) {
            const auto* sources = world.packs ? world.packs->resources("predicate") : nullptr;
            const auto found = sources ? sources->find(test.text) : decltype(sources->end()){};
            std::optional<bool> value = false; // an unknown one matches nothing, negated or not
            if (!sources || found == sources->end()) return false;
            const auto root = auth::Json::parse(found->second);
            value = world.approves ? world.approves(test.text, ref, at) : root ? predicate(*root, type, *world.packs) : std::nullopt;
            if (!value) return missing = true, false;
            if (*value == test.exclude) return false;
        }
        return true;
    };
    const auto stored = [&](const auto& field, bool alive, bool mob) {
        for (const auto& test : selector.data) {
            bool same = true;
            for (std::size_t i = 0; same && i < test.pattern.keys().size(); ++i) {
                if (foreign(test.pattern.keys()[i], alive, mob)) {
                    same = false;
                    break;
                }
                const auto root = field(test.pattern.keys()[i]);
                if (!root) return missing = true, false;
                const auto* value = root->find(test.pattern.keys()[i]);
                same = value && holds(*value, test.pattern.items()[i]);
            }
            if (same == test.exclude) return false;
        }
        return true;
    };
    const auto named = [&](std::string_view name) {
        return std::ranges::all_of(selector.names, [&](const Named& n) { return (name == n.text) != n.exclude; });
    };
    const auto facing = [&](float yaw, float pitch) {
        return (!selector.yaw || turned(*selector.yaw, yaw)) && (!selector.pitch || turned(*selector.pitch, pitch));
    };
    const auto spaced = [&](contracts::Vec3 at) {
        const auto dx = at.x - origin.x, dy = at.y - origin.y, dz = at.z - origin.z;
        return dx * dx + dy * dy + dz * dz;
    };
    const auto near = [&](double squared) {
        if (!selector.distance) return true;
        const auto& [low, high] = *selector.distance;
        return (!low || squared >= *low * *low) && (!high || squared <= *high * *high);
    };

    struct Hit { double rank; EntityTarget ref; };
    std::vector<Hit> hits;
    const auto accept = [&](EntityTarget ref, double squared) {
        using enum Selector::Order;
        const auto rank = selector.order == nearest ? squared : selector.order == furthest ? -squared :
            selector.order == random ? static_cast<double>(mix(mix(world.draw ^ ref.uuid.high) ^ ref.uuid.low) >> 11) : 0.;
        hits.push_back({rank, ref});
    };

    if (world.players.size() > remaining) return std::unexpected(Error::unavailable);
    remaining -= world.players.size();
    for (const auto& player : world.players) {
        const entity::Uuid uuid{player.key.hi, player.key.lo};
        if (selector.self && (!self || self->id.value || self->uuid != uuid)) continue;
        if (selector.local() && player.dimension != source) continue;
        if (!typed("minecraft:player") || !named(player.name)) continue;
        if (!std::ranges::all_of(selector.modes, [&](const Named& m) {
                return (std::ranges::find(modes, m.text) - modes == player.game_mode) != m.exclude;
            })) continue;
        if (selector.level) {
            if (!player.xp_level) return std::unexpected(Error::unavailable);
            if (!selector.level->contains(*player.xp_level)) continue;
        }
        if (!selector.tags.empty()) {
            const auto body = world.engine.player(player.key);
            if (!body || !body->avatar) return std::unexpected(Error::unavailable);
            if (!tagged(body->avatar->labels.values())) continue;
        }
        if (!board(player.name)) continue;
        if (!selector.advancements.empty()) {
            if (!player.advancement_data || !player.advancements) return std::unexpected(Error::unavailable);
            const auto& book = *player.advancement_data;
            if (!std::ranges::all_of(selector.advancements, [&](const Advancement& test) {
                    const auto found = book.advancement_ids.find(test.id);
                    if (found == book.advancement_ids.end()) return false;
                    const auto index = found->second;
                    if (test.done) return player.advancements->done.contains(index) == *test.done;
                    const auto& keys = book.advancements[index].criteria;
                    return std::ranges::all_of(test.criteria, [&](const auto& entry) {
                        const auto k = std::ranges::find(keys, entry.first, &BookCriterion::name);
                        return k != keys.end() && player.advancements->acquired.contains(
                            {index, static_cast<std::size_t>(k - keys.begin())}) == entry.second;
                    });
                })) continue;
        }
        const bool spatial = selector.local() || selector.pitch || selector.yaw ||
            selector.order == Selector::Order::nearest || selector.order == Selector::Order::furthest;
        if (spatial && !player.positioned) return std::unexpected(Error::unavailable);
        const auto squared = spaced(player.position);
        if (region) {
            if (!player.pose) return std::unexpected(Error::unavailable);
            const auto body = gameplay::player::body({}, *player.pose);
            const gameplay::physics::Aabb box{static_cast<float>(body.min_x), static_cast<float>(body.min_y), static_cast<float>(body.min_z),
                                              static_cast<float>(body.max_x), static_cast<float>(body.max_y), static_cast<float>(body.max_z)};
            if (!box.move(player.position).intersects(*region)) continue;
        }
        if (!near(squared) || !facing(player.yaw, player.pitch)) continue;
        if (!selector.data.empty() && !world.read_player) return std::unexpected(Error::unavailable);
        if (!stored([&](std::string_view field) { return world.read_player(player.key, field); }, true, false) ||
            !approved("minecraft:player", {player.dimension, {}, uuid}, player.position)) {
            if (missing) return std::unexpected(Error::unavailable);
            continue;
        }
        accept({player.dimension, {}, uuid}, squared);
    }

    // Levels, modes and advancements belong to players only.
    const bool entities = !selector.players && !selector.level && selector.modes.empty() && selector.advancements.empty() &&
        !(selector.self && self && !self->id.value);
    if (entities) for (const auto level : contracts::level_order) {
        if (selector.local() && level != source) continue;
        if (selector.self && (!self || level != self->dimension)) continue;
        const auto visit = [&](const gameplay::Entity& e) {
            if (missing) return;
            if (!remaining) return void(missing = true);
            --remaining;
            if (!selector.self && gameplay::dying_actor(e)) return;
            const auto type = command_entity_type(e, world.tables.protocol());
            if (!typed(type) || !tagged(e.tags().values())) return;
            if (!selector.scores.empty() || !selector.teams.empty()) {
                // In 1.21.4 teams hold only living things, even for a negated
                // test. Later an item simply has no team.
                if ((!selector.teams.empty() && world.tables.protocol() != 772 && !living(e)) || !board(e.uuid.text())) return;
            }
            if (region && !gameplay::entity_bounds(e).intersects(*region)) return;
            const auto squared = spaced(e.position);
            if (!near(squared)) return;
            if (selector.yaw || selector.pitch) {
                const auto rotation = command_rotation(e);
                if (!rotation || !rotation->finite()) return void(missing = true);
                if (!facing(rotation->yaw, rotation->pitch)) return;
            }
            if (!selector.names.empty()) {
                const auto name = plain_name(e, world.tables, world.packs);
                if (!name) return void(missing = true);
                if (!named(*name)) return;
            }
            if (!selector.data.empty() && !world.read_entity) return void(missing = true);
            // Each read writes the whole saved form of the entity.
            const auto read = [&](std::string_view field) -> std::optional<protocol::nbt::Tag> {
                if (remaining < form_visits) return {};
                remaining -= form_visits;
                return world.read_entity(e, field);
            };
            if (!stored(read,
                        living(e), living(e) && e.kind != gameplay::EntityKind::armor_stand) || !approved(type, {level, e.id, e.uuid}, e.position)) return;
            accept({level, e.id, e.uuid}, squared);
        };
        if (selector.self) {
            const auto actor = world.engine.entity(level, self->id);
            if (!actor || actor->uuid != self->uuid) return std::unexpected(Error::unavailable);
            visit(*actor);
        } else if (!world.engine.visit_loaded_entities(level, visit)) return std::unexpected(Error::unavailable);
        if (missing) return std::unexpected(Error::unavailable);
    }
    std::ranges::stable_sort(hits, {}, &Hit::rank);
    std::vector<EntityTarget> out;
    const auto count = selector.limit ? std::min<std::size_t>(*selector.limit, hits.size()) : hits.size();
    out.reserve(count);
    for (const auto& hit : std::span(hits).first(count)) out.push_back(hit.ref);
    return out;
}
} // namespace circuit::server::selector
