// SPDX-License-Identifier: AGPL-3.0-only
#include "entity_test.hpp"
#include "reward_program.hpp"

namespace circuit::server::rewards {
namespace {
using Entity = gameplay::RewardEntity;
using Filter = std::function<bool(Draw&, const Entity&)>;
using Filters = std::vector<Filter>;

void boolean(Filters& filters, const Json& p, std::string_view name, bool Entity::*member) {
    if (p.find(name)) filters.emplace_back([member, value = flag(p, name)](Draw&, const Entity& e) {
        return e.*member == value;
    });
}

void text(Filters& filters, const Json& p, std::string_view name, std::string_view Entity::*member) {
    if (const auto* node = p.find(name)) {
        require(node->kind() == Json::Kind::string);
        filters.emplace_back([member, value = node->as_string()](Draw&, const Entity& e) {
            const auto actual = e.*member;
            if (actual == value) return true;
            if (actual.starts_with("minecraft:")) return actual.substr(10) == value;
            return value.starts_with("minecraft:") && std::string_view(value).substr(10) == actual;
        });
    }
}
} // namespace

// A caller with a settled world answers everything. Without one only the
// fields of the roll count, and a test of anything else fails the roll.
Condition Compiler::entity(const Json& p, std::string_view target, int depth) {
    if (const auto reason = broken_entity_test(p, packs, tables.protocol())) invalid(*reason);
    const auto role = entity_role(target);
    Condition known;
    try {
        known = known_entity(p, target, depth);
    } catch (const Invalid&) {
        throw;
    } catch (const Unavailable&) {
    }
    return [known = std::move(known), role, asked = std::make_shared<const Json>(p)](Draw& d) {
        const auto* who = entity_in(d.context, role);
        if (!who || who->type.empty()) return false;
        if (d.context.queries.entity)
            if (const auto answer = d.context.queries.entity(role, *asked)) return *answer;
        require(static_cast<bool>(known));
        return known(d);
    };
}

Condition Compiler::known_entity(const Json& p, std::string_view target, int depth) {
    consume(depth);
    fields(p, {"type", "type_specific", "flags", "components", "vehicle", "equipment"});
    auto subject = &RewardContext::subject;
    if (target == "attacker") subject = &RewardContext::attacker;
    else if (target == "direct_attacker") subject = &RewardContext::direct;
    else require(target == "this");
    Filters filters;
    if (const auto* t = p.find("type")) {
        auto names = ids("entity_type", *t);
        filters.emplace_back([names = std::move(names)](Draw&, const Entity& e) {
            return std::ranges::find(names, e.type) != names.end();
        });
    }
    if (const auto* flags = p.find("flags")) {
        fields(*flags, {"is_baby", "is_on_fire"});
        boolean(filters, *flags, "is_baby", &Entity::baby);
        boolean(filters, *flags, "is_on_fire", &Entity::burning);
    }
    if (const auto* carrier = p.find("vehicle")) {
        fields(*carrier, {"type"});
        const auto name = key(field(*carrier, "type"));
        filters.emplace_back([name](Draw&, const Entity& e) { return name == e.vehicle; });
    }
    if (const auto* components = p.find("components")) {
        require(components->kind() == Json::Kind::object);
        for (const auto& [name, value] : components->members()) {
            auto full = key(name);
            const auto pos = full.find('/');
            require(pos != std::string::npos);
            const auto species = full.substr(0, pos);
            filters.emplace_back([species](Draw&, const Entity& e) { return e.type == species; });
            if (full == "minecraft:sheep/color") text(filters, *components, name, &Entity::color);
            else if (full.ends_with("/variant")) text(filters, *components, name, &Entity::variant);
            else throw Unavailable{};
        }
    }
    if (const auto* specific = p.find("type_specific")) {
        const auto name = type(*specific);
        if (name == "slime") {
            fields(*specific, {"type", "size"});
            filters.emplace_back([](Draw&, const Entity& e) {
                return e.type == "minecraft:slime" || e.type == "minecraft:magma_cube";
            });
            if (const auto* v = specific->find("size")) {
                filters.emplace_back([limits = bounds(*v, depth + 1)](Draw& d, const Entity& e) {
                    return (!limits.first || e.size >= (*limits.first)(d, true)) &&
                           (!limits.second || e.size <= (*limits.second)(d, true));
                });
            }
        } else if (name == "raider") {
            fields(*specific, {"type", "is_captain"});
            require(flag(*specific, "is_captain"));
            boolean(filters, *specific, "is_captain", &Entity::captain);
        } else {
            const auto species = name == "fishing_hook" ? "minecraft:fishing_bobber" : "minecraft:" + name;
            filters.emplace_back([species](Draw&, const Entity& e) { return e.type == species; });
            if (name == "sheep") {
                fields(*specific, {"type", "sheared", "color"});
                boolean(filters, *specific, "sheared", &Entity::sheared);
                text(filters, *specific, "color", &Entity::color);
            } else if (name == "mooshroom" || name == "frog") {
                fields(*specific, {"type", "variant"});
                text(filters, *specific, "variant", &Entity::variant);
            } else if (name == "fishing_hook") {
                fields(*specific, {"type", "in_open_water"});
                boolean(filters, *specific, "in_open_water", &Entity::open_water);
            } else throw Unavailable{};
        }
    }
    if (const auto* eq = p.find("equipment")) {
        fields(*eq, {"mainhand"});
        const auto& hand = field(*eq, "mainhand");
        fields(hand, {"predicates"});
        const auto& predicates = field(hand, "predicates");
        fields(predicates, {"minecraft:enchantments"});
        const auto& list = field(predicates, "minecraft:enchantments");
        require(list.kind() == Json::Kind::array && list.items().size() == 1);
        const auto& test = list.items().front();
        fields(test, {"enchantments"});
        const auto* tag = test.string("enchantments");
        require(tag && *tag == "#minecraft:smelts_loot");
        filters.emplace_back([](Draw&, const Entity& e) { return e.smelts_loot; });
    }
    return [filters = std::move(filters), subject](Draw& d) {
        const auto& entity = d.context.*subject;
        if (entity.type.empty()) return false;
        for (const auto& test : filters) if (!test(d, entity)) return false;
        return true;
    };
}

} // namespace circuit::server::rewards
