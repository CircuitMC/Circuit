// SPDX-License-Identifier: AGPL-3.0-only
#include "entity_test.hpp"
#include "nbt_path.hpp"
#include "reward_program.hpp"
#include <charconv>

namespace circuit::server::rewards {
namespace {
float scalar(const Json& node) {
    const auto f = node.as_number();
    require(node.kind() == Json::Kind::number && std::abs(f) <= 1'000'000.);
    return static_cast<float>(f);
}

bool within(Draw& d, const Compiler::Bounds& range, std::int64_t value) {
    return (!range.first || value >= static_cast<int>((*range.first)(d, true))) &&
           (!range.second || value <= static_cast<int>((*range.second)(d, true)));
}
} // namespace

Number Compiler::number(const Json& node, int depth) {
    consume(depth);
    // A provider that names no type is a uniform one.
    const bool untyped = node.kind() == Json::Kind::object && !node.find("type");
    if (node.kind() == Json::Kind::number || (!untyped && type(node) == "constant")) {
        const bool raw = node.kind() == Json::Kind::number;
        if (!raw) fields(node, {"type", "value"});
        return [value = scalar(raw ? node : field(node, "value"))](Draw&, bool whole) {
            // Both servers round a count of 2.5 to 3 and one of 3.5 to 4.
            return whole ? std::floor(value + .5f) : value;
        };
    }
    if (untyped || type(node) == "uniform") {
        fields(node, {"type", "min", "max"});
        return [min = number(field(node, "min"), depth + 1), max = number(field(node, "max"), depth + 1)](
                   Draw& d, bool whole) {
            d.spend();
            const auto lo = min(d, whole);
            const auto hi = max(d, whole);
            if (hi <= lo) return lo;
            if (whole) return static_cast<float>(d.between(static_cast<int>(lo), static_cast<int>(hi)));
            return lo + d.random.next_float() * (hi - lo);
        };
    }
    if (type(node) == "binomial") {
        fields(node, {"type", "n", "p"});
        return [n = number(field(node, "n"), depth + 1), p = number(field(node, "p"), depth + 1)](
                   Draw& d, bool) {
            const auto rolls = static_cast<int>(n(d, true));
            const auto probability = p(d, false);
            d.spend(std::max(1, rolls));
            int successes = 0;
            for (int i = 0; i < rolls; ++i) successes += d.random.next_float() < probability;
            return static_cast<float>(successes);
        };
    }
    if (type(node) == "score") {
        fields(node, {"type", "target", "score", "scale"});
        const auto& target = field(node, "target");
        const auto* objective = node.string("score");
        require(objective != nullptr);
        std::string holder;
        gameplay::RewardSource role{};
        if (target.kind() == Json::Kind::string) role = entity_role(target.as_string());
        else if (type(target) == "fixed") {
            fields(target, {"type", "name"});
            require(target.string("name") && !target.string("name")->empty());
            holder = *target.string("name");
        } else {
            fields(target, {"type", "target"});
            require(type(target) == "context" && target.string("target"));
            role = entity_role(*target.string("target"));
        }
        const float scale = node.find("scale") ? scalar(field(node, "scale")) : 1.f;
        return [holder, role, objective = *objective, scale](Draw& d, bool whole) {
            std::string_view name = holder;
            if (name.empty()) {
                const auto* e = entity_in(d.context, role);
                if (!e) return 0.f;
                name = e->holder;
            }
            require(d.context.queries.score && !name.empty());
            const auto score = d.context.queries.score(name, objective);
            const auto value = static_cast<float>(score.value_or(0)) * scale;
            require(std::abs(value) <= 1'000'000.f);
            return whole ? std::floor(value + .5f) : value;
        };
    }
    if (type(node) == "storage") {
        fields(node, {"type", "storage", "path"});
        const auto* text = node.string("path");
        require(text != nullptr);
        auto path = nbt_path::parse(*text);
        require(path && !path->empty() && path->back().prefix == text->size());
        return [id = key(field(node, "storage")), path = std::move(*path)](Draw& d, bool whole) {
            require(static_cast<bool>(d.context.queries.storage));
            const auto root = read_tag(d.context.queries.storage(id).bytes());
            const auto found = nbt_path::select(root, path);
            if (!found) {
                require(found.error() != 0);
                return 0.f;
            }
            // Only one number counts.
            if (found->size() != 1) return 0.f;
            using enum protocol::nbt::TagType;
            const auto& tag = found->front();
            double value{};
            if (tag.type() == float_ || tag.type() == double_) value = tag.real();
            else if (tag.type() == byte_ || tag.type() == short_ || tag.type() == int_ || tag.type() == long_)
                value = static_cast<double>(tag.integer());
            require(std::abs(value) <= 1'000'000.);
            // How a stored fraction rounds was not observed.
            require(!whole || std::trunc(value) == value);
            return static_cast<float>(value);
        };
    }
    if (type(node) == "enchantment_level") {
        fields(node, {"type", "amount"});
        return [amount = level_value(field(node, "amount"), depth + 1)](Draw& d, bool whole) {
            require(d.context.enchantment_level.has_value());
            const auto value = amount(*d.context.enchantment_level);
            require(std::abs(value) <= 1'000'000.f);
            return whole ? std::floor(value + .5f) : value;
        };
    }
    throw Unavailable{};
}

// The values by level of minecraft.wiki "Enchantment definition".
LevelValue Compiler::level_value(const Json& node, int depth) {
    consume(depth);
    if (node.kind() == Json::Kind::number) return [value = scalar(node)](int) { return value; };
    const auto kind = type(node);
    if (kind == "linear") {
        fields(node, {"type", "base", "per_level_above_first"});
        return [base = scalar(field(node, "base")), step = scalar(field(node, "per_level_above_first"))](int level) {
            return base + step * static_cast<float>(level - 1);
        };
    }
    if (kind == "levels_squared") {
        fields(node, {"type", "added"});
        return [added = scalar(field(node, "added"))](int level) { return static_cast<float>(level * level) + added; };
    }
    if (kind == "clamped") {
        fields(node, {"type", "value", "min", "max"});
        const float lo = scalar(field(node, "min")), hi = scalar(field(node, "max"));
        require(lo <= hi);
        return [value = level_value(field(node, "value"), depth + 1), lo, hi](int level) {
            return std::clamp(value(level), lo, hi);
        };
    }
    if (kind == "fraction") {
        fields(node, {"type", "numerator", "denominator"});
        return [top = level_value(field(node, "numerator"), depth + 1),
                bottom = level_value(field(node, "denominator"), depth + 1)](int level) {
            const float n = bottom(level);
            return n == 0.f ? 0.f : top(level) / n;
        };
    }
    require(kind == "lookup");
    fields(node, {"type", "values", "fallback"});
    std::vector<float> values;
    const auto& list = field(node, "values");
    require(list.kind() == Json::Kind::array);
    for (const auto& v : list.items()) values.push_back(scalar(v));
    return [values = std::move(values), fallback = level_value(field(node, "fallback"), depth + 1)](int level) {
        return level > 0 && std::cmp_less_equal(level, values.size()) ? values[level - 1] : fallback(level);
    };
}

Compiler::Bounds Compiler::bounds(const Json& v, int depth) {
    if (v.kind() == Json::Kind::number) {
        auto value = number(v, depth + 1);
        return {value, value};
    }
    fields(v, {"min", "max"});
    Bounds range{};
    if (const auto* low = v.find("min")) range.first = number(*low, depth + 1);
    if (const auto* high = v.find("max")) range.second = number(*high, depth + 1);
    return range;
}

Conditions Compiler::conditions(const Json& node, int depth) {
    Conditions result;
    if (const auto* list = node.find("conditions")) {
        if (list->kind() != Json::Kind::array) invalid("conditions is not a list");
        for (const auto& value : list->items()) result.push_back(condition(value, depth + 1));
    }
    return result;
}

// The tests of a place that a roll answers from its own fields.
Condition Compiler::known_location(const Json& p, int depth) {
    fields(p, {"dimension", "biomes", "position"});
    std::optional<contracts::DimensionId> dimension;
    if (const auto* id = p.find("dimension")) {
        dimension = contracts::dimension_by_name(key(*id));
        require(dimension.has_value());
    }
    std::optional<std::vector<std::string>> biomes;
    if (const auto* v = p.find("biomes")) biomes = ids("worldgen/biome", *v);
    std::optional<Bounds> x, y, z;
    if (const auto* at = p.find("position")) {
        fields(*at, {"x", "y", "z"});
        if (const auto* v = at->find("x")) x = bounds(*v, depth + 1);
        if (const auto* v = at->find("y")) y = bounds(*v, depth + 1);
        if (const auto* v = at->find("z")) z = bounds(*v, depth + 1);
    }
    return [dimension, biomes = std::move(biomes), x, y, z](Draw& d) {
        const auto& c = d.context;
        require((!dimension || c.dimension) && (!biomes || !c.biome.empty()) && (!(x || y || z) || c.position));
        return (!dimension || dimension == c.dimension) &&
               (!biomes || std::ranges::find(*biomes, c.biome) != biomes->end()) &&
               (!x || within(d, *x, c.position->x)) && (!y || within(d, *y, c.position->y)) &&
               (!z || within(d, *z, c.position->z));
    };
}

namespace {
struct Leave {
    std::vector<std::string>& names;
    ~Leave() { names.pop_back(); }
};
} // namespace

Condition Compiler::condition(const Json& node, int depth) {
    consume(depth);
    const auto kind = type(node, "condition");
    if (kind == "all_of" || kind == "any_of") {
        fields(node, {"condition", "terms"});
        const auto& list = field(node, "terms");
        if (list.kind() != Json::Kind::array) invalid("terms is not a list");
        Conditions terms;
        for (const auto& v : list.items()) terms.push_back(condition(v, depth + 1));
        return [terms = std::move(terms), any = kind == "any_of"](Draw& d) {
            for (const auto& c : terms) {
                d.spend();
                if (c(d) == any) return any;
            }
            return !any;
        };
    }
    if (kind == "inverted") {
        fields(node, {"condition", "term"});
        return [test = condition(field(node, "term"), depth + 1)](Draw& d) { return !test(d); };
    }
    if (kind == "reference") {
        fields(node, {"condition", "name"});
        // A reference to nothing never holds.
        const auto name = key(field(node, "name"));
        const auto root = resource("predicate", name);
        // Neither does one that leads back to itself.
        if (!root || std::ranges::contains(referring, name)) return [](Draw&) { return false; };
        referring.push_back(name);
        const Leave leave{referring};
        if (root->kind() != Json::Kind::array) return condition(*root, depth + 1);
        Conditions tests;
        for (const auto& v : root->items()) tests.push_back(condition(v, depth + 1));
        return [tests = std::move(tests)](Draw& d) { return pass(d, tests); };
    }
    if (kind == "random_chance") {
        fields(node, {"condition", "chance"});
        return [chance = number(field(node, "chance"), depth + 1)](Draw& d) {
            const auto draw = d.random.next_float();
            return draw < chance(d, false);
        };
    }
    if (kind == "random_chance_with_enchanted_bonus") {
        fields(node, {"condition", "enchantment", "enchanted_chance", "unenchanted_chance"});
        // A roll knows only how much looting its attacker has.
        return [base = scalar(field(node, "unenchanted_chance")), chance = level_value(field(node, "enchanted_chance"), depth + 1),
                looting = key(field(node, "enchantment")) == "minecraft:looting"](Draw& d) {
            require(looting || d.context.attacker.type.empty());
            const auto n = looting ? d.context.looting : 0;
            return d.random.next_float() < (n > 0 ? chance(n) : base);
        };
    }
    if (kind == "killed_by_player") {
        fields(node, {"condition"});
        return [](Draw& d) { return d.context.killed_by_player; };
    }
    if (kind == "value_check") {
        fields(node, {"condition", "value", "range"});
        return [value = number(field(node, "value"), depth + 1),
                range = bounds(field(node, "range"), depth + 1)](Draw& d) {
            return within(d, range, static_cast<int>(value(d, true)));
        };
    }
    if (kind == "time_check") {
        fields(node, {"condition", "period", "value"});
        const int period = node.find("period") ? integer(field(node, "period"), 1, 2'000'000'000) : 0;
        return [period, range = bounds(field(node, "value"), depth + 1)](Draw& d) {
            require(d.context.day_time.has_value());
            const auto t = *d.context.day_time;
            return within(d, range, period ? t % period : t);
        };
    }
    if (kind == "weather_check") {
        fields(node, {"condition", "raining", "thundering"});
        std::optional<bool> rain, thunder;
        if (node.find("raining")) rain = flag(node, "raining");
        if (node.find("thundering")) thunder = flag(node, "thundering");
        return [rain, thunder](Draw& d) {
            require((!rain || d.context.raining) && (!thunder || d.context.thundering));
            return (!rain || rain == d.context.raining) && (!thunder || thunder == d.context.thundering);
        };
    }
    if (kind == "location_check") {
        fields(node, {"condition", "predicate", "offsetX", "offsetY", "offsetZ"});
        const auto* asked = node.find("predicate");
        if (!asked) return [](Draw&) { return true; };
        const auto& p = *asked;
        if (const auto reason = broken_location_test(p, packs, tables.protocol())) invalid(*reason);
        const auto offset = [&](std::string_view axis) {
            const auto* v = node.find(axis);
            return v ? integer(*v, -32'000'000, 32'000'000) : 0;
        };
        const contracts::BlockPos moved{offset("offsetX"), offset("offsetY"), offset("offsetZ")};
        Condition known;
        try {
            known = known_location(p, depth);
        } catch (const Invalid&) {
            throw;
        } catch (const Unavailable&) {
        }
        return [known = std::move(known), moved, asked = std::make_shared<const Json>(p)](Draw& d) {
            if (d.context.queries.location)
                if (const auto answer = d.context.queries.location(moved, *asked)) return *answer;
            require(known && moved == contracts::BlockPos{});
            return known(d);
        };
    }
    if (kind == "entity_properties") {
        fields(node, {"condition", "entity", "predicate"});
        const auto* target = node.string("entity");
        if (!target) invalid("expected an entity");
        const auto* p = node.find("predicate");
        if (*target == "this" && (!p || (p->kind() == Json::Kind::object && p->members().empty())))
            return [](Draw& d) { return d.context.by_entity || !d.context.subject.type.empty(); };
        if (p) return entity(*p, *target, depth + 1);
        return [role = entity_role(*target)](Draw& d) { return entity_in(d.context, role) != nullptr; };
    }
    if (kind == "entity_scores") {
        fields(node, {"condition", "entity", "scores"});
        const auto* target = node.string("entity");
        const auto& scores = field(node, "scores");
        if (!target || scores.kind() != Json::Kind::object) invalid("expected an entity and scores");
        std::vector<std::pair<std::string, Bounds>> tests;
        for (const auto& [objective, range] : scores.members()) tests.emplace_back(objective, bounds(range, depth + 1));
        return [role = entity_role(*target), tests = std::move(tests)](Draw& d) {
            const auto* e = entity_in(d.context, role);
            if (!e) return false;
            for (const auto& [objective, range] : tests) {
                require(d.context.queries.score && !e->holder.empty());
                const auto score = d.context.queries.score(e->holder, objective);
                if (!score || !within(d, range, *score)) return false;
            }
            return true;
        };
    }
    if (kind == "enchantment_active_check") {
        fields(node, {"condition", "active"});
        (void)field(node, "active");
        return [active = flag(node, "active")](Draw& d) {
            require(d.context.enchantment_active.has_value());
            return *d.context.enchantment_active == active;
        };
    }
    if (kind == "survives_explosion") {
        fields(node, {"condition"});
        return [](Draw& d) {
            const auto radius = d.context.explosion_radius;
            return radius <= 1.f || d.random.next_float() <= 1.f / radius;
        };
    }
    if (kind == "match_tool") {
        fields(node, {"condition", "predicate"});
        StackTest test = [](Draw&, const ItemStack&, int) { return true; };
        if (const auto* p = node.find("predicate")) test = stack_test(*p, depth + 1);
        return [test = std::move(test)](Draw& d) {
            return d.context.tool && !d.context.tool->empty() && test(d, *d.context.tool, d.context.tool->count);
        };
    }
    if (kind == "block_state_property") {
        fields(node, {"condition", "block", "properties"});
        struct Test {
            std::string name;
            std::optional<std::string> exact{}, min{}, max{};
        };
        std::vector<Test> tests;
        const auto text = [](const Json& v) {
            if (v.kind() == Json::Kind::boolean) return std::string(v.as_bool() ? "true" : "false");
            if (v.kind() == Json::Kind::number) return std::to_string(integer(v, -1'000'000, 1'000'000));
            require(v.kind() == Json::Kind::string);
            return v.as_string();
        };
        if (const auto* list = node.find("properties")) {
            require(list->kind() == Json::Kind::object);
            for (const auto& [name, value] : list->members()) {
                auto& test = tests.emplace_back(name);
                if (value.kind() != Json::Kind::object) {
                    test.exact = text(value);
                    continue;
                }
                fields(value, {"min", "max"});
                if (const auto* v = value.find("min")) test.min = text(*v);
                if (const auto* v = value.find("max")) test.max = text(*v);
            }
        }
        return [block = key(field(node, "block")), tests = std::move(tests)](Draw& d) {
            const auto* at = d.context.block;
            if (!at || at->id != block) return false;
            const auto number = [](const std::string& v) {
                int n{};
                const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
                require(ec == std::errc{} && end == v.data() + v.size()); // only integers have a known order
                return n;
            };
            for (const auto& test : tests) {
                const auto it = std::ranges::find(at->state, test.name, &std::pair<std::string, std::string>::first);
                if (it == at->state.end() || (test.exact && it->second != *test.exact)) return false;
                if (test.min && number(it->second) < number(*test.min)) return false;
                if (test.max && number(it->second) > number(*test.max)) return false;
            }
            return true;
        };
    }
    if (kind == "table_bonus") {
        fields(node, {"condition", "enchantment", "chances"});
        require(static_cast<bool>(context.id_of));
        const auto enchantment = context.id_of("enchantment", key(field(node, "enchantment")));
        require(enchantment.has_value());
        std::vector<float> chances;
        const auto& list = field(node, "chances");
        require(list.kind() == Json::Kind::array && !list.items().empty());
        for (const auto& v : list.items()) chances.push_back(scalar(v));
        return [id = *enchantment, chances = std::move(chances)](Draw& d) {
            std::size_t level{};
            if (d.context.tool && !d.context.tool->empty()) {
                require(static_cast<bool>(d.data.enchantments_of));
                for (const auto& [other, n] : d.data.enchantments_of(d.context.tool->components, false))
                    if (other == id) level = static_cast<std::size_t>(std::max(n, 0));
            }
            return d.random.next_float() < chances[std::min(level, chances.size() - 1)];
        };
    }
    if (kind == "damage_source_properties") {
        fields(node, {"condition", "predicate"});
        const auto& p = field(node, "predicate");
        fields(p, {"direct_entity", "source_entity", "tags", "is_direct"});
        Conditions tests;
        if (p.find("is_direct"))
            tests.emplace_back([want = flag(p, "is_direct")](Draw& d) {
                return (d.context.direct.type == d.context.attacker.type && d.context.direct.holder == d.context.attacker.holder) == want;
            });
        if (const auto* v = p.find("direct_entity")) tests.push_back(entity(*v, "direct_attacker", depth + 1));
        if (const auto* v = p.find("source_entity")) tests.push_back(entity(*v, "attacker", depth + 1));
        if (const auto* v = p.find("tags")) {
            require(v->kind() == Json::Kind::array);
            for (const auto& test : v->items()) {
                fields(test, {"id", "expected"});
                const auto* names = packs.tag("damage_type", key(field(test, "id")));
                require(names != nullptr);
                tests.emplace_back([names = *names, expected = flag(test, "expected", true)](Draw& d) {
                    return (std::ranges::find(names, d.context.damage) != names.end()) == expected;
                });
            }
        }
        return [tests = std::move(tests)](Draw& d) { return !d.context.damage.empty() && pass(d, tests); };
    }
    // Both releases have the 19 condition types above. An unknown type
    // invalidates this entry. Unsupported fields of a known type still
    // report Circuit's limitation at the point where they are read.
    invalid("unknown condition minecraft:" + kind);
}

} // namespace circuit::server::rewards
