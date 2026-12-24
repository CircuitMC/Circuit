// SPDX-License-Identifier: AGPL-3.0-only
#include "reward_program.hpp"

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
    if (node.kind() == Json::Kind::number || type(node) == "constant") {
        const bool raw = node.kind() == Json::Kind::number;
        if (!raw) fields(node, {"type", "value"});
        return [value = scalar(raw ? node : field(node, "value"))](Draw&, bool whole) {
            return whole ? std::floor(value) : value;
        };
    }
    if (type(node) == "uniform") {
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
    throw Unavailable{};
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
        require(list->kind() == Json::Kind::array);
        for (const auto& value : list->items()) result.push_back(condition(value, depth + 1));
    }
    return result;
}

Condition Compiler::condition(const Json& node, int depth) {
    consume(depth);
    const auto kind = type(node, "condition");
    if (kind == "all_of" || kind == "any_of") {
        fields(node, {"condition", "terms"});
        const auto& list = field(node, "terms");
        require(list.kind() == Json::Kind::array);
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
        const auto* definitions = packs.resources("predicate");
        require(definitions != nullptr);
        const auto it = definitions->find(key(field(node, "name")));
        require(it != definitions->end() && it->second.size() <= 65536);
        const auto root = Json::parse(it->second);
        require(root.has_value());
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
        require(key(field(node, "enchantment")) == "minecraft:looting");
        const auto& v = field(node, "enchanted_chance");
        float first{}, extra{};
        if (v.kind() == Json::Kind::number) first = scalar(v);
        else {
            fields(v, {"type", "base", "per_level_above_first"});
            require(type(v) == "linear");
            first = scalar(field(v, "base"));
            extra = scalar(field(v, "per_level_above_first"));
        }
        return [base = scalar(field(node, "unenchanted_chance")), first, extra](Draw& d) {
            const auto n = d.context.looting;
            return d.random.next_float() < (n > 0 ? first + extra * (n - 1) : base);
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
        fields(node, {"condition", "predicate"});
        const auto& p = field(node, "predicate");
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
    if (kind == "entity_properties") {
        fields(node, {"condition", "entity", "predicate"});
        const auto* target = node.string("entity");
        require(target != nullptr);
        return entity(field(node, "predicate"), *target, depth + 1);
    }
    if (kind == "damage_source_properties") {
        fields(node, {"condition", "predicate"});
        const auto& p = field(node, "predicate");
        fields(p, {"direct_entity", "source_entity", "tags"});
        Conditions tests;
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
    throw Unavailable{};
}

} // namespace circuit::server::rewards
