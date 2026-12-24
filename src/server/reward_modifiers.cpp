// SPDX-License-Identifier: AGPL-3.0-only
#include "reward_program.hpp"
#include <limits>

namespace circuit::server::rewards {

Modifiers Compiler::modifiers(const Json& node, int depth) {
    Modifiers out;
    if (const auto* list = node.find("functions")) {
        require(list->kind() == Json::Kind::array);
        for (const auto& v : list->items()) out.push_back(modifier(v, depth + 1));
    }
    return out;
}

Modifier Compiler::modifier(const Json& node, int depth) {
    consume(depth);
    if (node.kind() == Json::Kind::array) {
        Modifiers sequence;
        for (const auto& child : node.items()) sequence.push_back(modifier(child, depth + 1));
        return [sequence = std::move(sequence)](Draw& d, Draft& s) { apply(d, s, sequence); };
    }
    const auto kind = type(node, "function");
    auto tests = conditions(node, depth + 1);
    Modifier body;
    if (kind == "set_count") {
        fields(node, {"function", "conditions", "add", "count"});
        body = [add = flag(node, "add"), value = number(field(node, "count"), depth + 1)](Draw& d, Draft& s) {
            const auto total = static_cast<int>(value(d, true)) + (add ? s.count : 0);
            require(std::abs(total) <= 1'000'000);
            s.count = total;
        };
    } else if (kind == "limit_count") {
        fields(node, {"function", "conditions", "limit"});
        body = [range = bounds(field(node, "limit"), depth + 1)](Draw& d, Draft& s) {
            if (range.first) s.count = std::max(s.count, static_cast<int>((*range.first)(d, true)));
            if (range.second) s.count = std::min(s.count, static_cast<int>((*range.second)(d, true)));
        };
    } else if (kind == "enchanted_count_increase") {
        fields(node, {"function", "conditions", "count", "enchantment", "limit"});
        require(key(field(node, "enchantment")) == "minecraft:looting");
        const int limit = node.find("limit") ? integer(field(node, "limit"), 0, 1'000'000) : 0;
        body = [limit, n = number(field(node, "count"), depth + 1)](Draw& d, Draft& s) {
            if (!d.context.looting) return;
            const int extra = static_cast<int>(std::floor(d.context.looting * n(d, false) + .5f));
            s.count += extra;
            if (limit) s.count = std::min(s.count, limit);
            require(std::abs(s.count) <= 1'000'000);
        };
    } else if (kind == "set_damage") {
        fields(node, {"function", "conditions", "damage", "add"});
        body = [add = flag(node, "add"), amount = number(field(node, "damage"), depth + 1)](Draw& d, Draft& s) {
            const auto max = gameplay::items::max_damage(s.item);
            if (max <= 0) return;
            require(max <= std::numeric_limits<std::uint16_t>::max());
            const float left = add ? 1.f - static_cast<float>(s.item.damage) / max : 0.f;
            const float remaining = std::clamp(left + amount(d, false), 0.f, 1.f);
            s.item.damage = static_cast<std::uint16_t>(std::floor((1.f - remaining) * max));
        };
    } else if (kind == "set_item") {
        fields(node, {"function", "conditions", "item"});
        body = [id = item(key(field(node, "item")))](Draw&, Draft& s) { s.item.item = id; };
    } else if (kind == "furnace_smelt") {
        fields(node, {"function", "conditions"});
        body = [](Draw& d, Draft& s) {
            for (const auto& r : d.data.cooking) {
                if (r.kind != gameplay::recipes::Cooking::Kind::smelting || !r.ingredient.test(s.item.item)) continue;
                s.item = r.result;
                s.item.count = 1;
                return;
            }
        };
    } else if (kind == "set_potion") {
        fields(node, {"function", "conditions", "id"});
        const auto potion = key(field(node, "id"));
        require(data.with_potion && data.with_potion({}, potion).has_value());
        body = [potion](Draw& d, Draft& s) {
            require(static_cast<bool>(d.data.with_potion));
            auto patch = d.data.with_potion(s.item.components, potion);
            require(patch.has_value());
            s.item.components = std::move(*patch);
        };
    } else if (kind == "reference") {
        fields(node, {"function", "conditions", "name"});
        const auto* files = packs.resources("item_modifier");
        require(files != nullptr);
        const auto it = files->find(key(field(node, "name")));
        require(it != files->end() && it->second.size() <= 65536);
        const auto value = Json::parse(it->second);
        require(value.has_value());
        body = modifier(*value, depth + 1);
    } else if (kind == "sequence") {
        fields(node, {"function", "conditions", "functions"});
        body = [list = modifiers(node, depth + 1)](Draw& d, Draft& s) { apply(d, s, list); };
    } else if (kind == "enchant_randomly" || kind == "enchant_with_levels" || kind == "set_enchantments") {
        body = enchantment(node, kind, depth + 1);
    } else body = component(node, kind, depth + 1);
    if (tests.empty()) return body;
    return [tests = std::move(tests), body = std::move(body)](Draw& d, Draft& s) {
        if (pass(d, tests)) body(d, s);
    };
}

} // namespace circuit::server::rewards
