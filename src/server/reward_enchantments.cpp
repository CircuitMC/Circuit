// SPDX-License-Identifier: AGPL-3.0-only
#include "reward_program.hpp"

namespace circuit::server::rewards {
namespace {
using Levels = std::vector<std::pair<std::uint32_t, std::int32_t>>;

void assign(Draw& d, Draft& s, const Levels& changes, bool add) {
    require(d.data.enchantments_of && d.data.with_enchantments);
    const bool book = s.item.item == gameplay::items::book || s.item.item == gameplay::items::enchanted_book;
    auto levels = d.data.enchantments_of(s.item.components, book);
    for (const auto& [id, value] : changes) {
        auto it = std::ranges::find(levels, id, &Levels::value_type::first);
        const int total = add && it != levels.end() ? it->second + value : value;
        const auto bounded = std::clamp(total, 0, 255);
        if (it != levels.end()) {
            if (bounded) it->second = bounded;
            else levels.erase(it);
        } else if (bounded) levels.emplace_back(id, bounded);
    }
    auto patch = d.data.with_enchantments(s.item.components, book, levels, false, 0);
    require(patch.has_value());
    s.item.components = std::move(*patch);
    if (book) s.item.item = gameplay::items::enchanted_book;
}
} // namespace

Modifier Compiler::enchantment(const Json& node, std::string_view kind, int depth) {
    require(context.id_of && data.with_enchantments && data.enchantments_of);
    const auto enchantment_id = [&](std::string_view name) {
        const auto id = context.id_of("enchantment", name);
        require(id && data.enchantment_rules.contains(*id));
        const auto max = data.enchantment_rules.at(*id).max_level;
        require(max > 0 && max <= 255);
        return *id;
    };
    if (kind == "set_enchantments") {
        fields(node, {"function", "conditions", "enchantments", "add"});
        const auto& values = field(node, "enchantments");
        require(values.kind() == Json::Kind::object);
        std::vector<std::pair<std::uint32_t, Number>> changes;
        for (const auto& [name, level] : values.members())
            changes.emplace_back(enchantment_id(key(name)), number(level, depth + 1));
        return [changes = std::move(changes), add = flag(node, "add")](Draw& d, Draft& s) {
            Levels levels;
            for (const auto& [id, n] : changes) levels.emplace_back(id, static_cast<int>(n(d, true)));
            assign(d, s, levels, add);
        };
    }
    std::vector<std::uint32_t> options;
    if (const auto* allowed = node.find("options")) {
        for (const auto& name : ids("enchantment", *allowed)) options.push_back(enchantment_id(name));
    } else {
        for (const auto& [id, rules] : data.enchantment_rules) options.push_back(id);
        std::ranges::sort(options);
    }
    if (kind == "enchant_with_levels") {
        fields(node, {"function", "conditions", "options", "levels"});
        std::vector<GameData::TableEnchantment> choices;
        for (auto id : options) {
            const auto* value = [&]() -> const GameData::TableEnchantment* {
                for (const auto& v : data.fishing.enchantments) if (v.id == id) return &v;
                for (const auto& v : data.table_enchantments) if (v.id == id) return &v;
                return nullptr;
            }();
            require(value && value->weight > 0 && value->weight <= 32767 && value->max_level > 0 && value->max_level <= 255);
            const auto safe = [](const auto& cost) {
                return cost.first >= -1'000'000 && cost.first <= 1'000'000 &&
                       cost.second >= -1'000'000 && cost.second <= 1'000'000;
            };
            require(safe(value->min_cost) && safe(value->max_cost));
            choices.push_back(*value);
        }
        require(!choices.empty());
        return [values = std::move(choices), level = number(field(node, "levels"), depth + 1)](Draw& d, Draft& s) {
            const auto cost = static_cast<int>(level(d, true));
            require(gameplay::detail::enchant_reward(d.data, d.random, s.item, cost, values));
        };
    }
    fields(node, {"function", "conditions", "options", "only_compatible"});
    return [options = std::move(options), check = flag(node, "only_compatible", true)](Draw& d, Draft& s) {
        std::vector<std::uint32_t> valid;
        for (auto id : options) {
            const auto it = d.data.enchantment_rules.find(id);
            require(it != d.data.enchantment_rules.end());
            if (!check || s.item.item == gameplay::items::book || std::ranges::binary_search(it->second.supported, s.item.item))
                valid.push_back(id);
        }
        if (valid.empty()) return;
        const auto id = valid[d.random.next_int(static_cast<int>(valid.size()))];
        const int max = d.data.enchantment_rules.at(id).max_level;
        require(max > 0 && max <= 255);
        assign(d, s, {{id, d.between(1, max)}}, false);
    };
}

} // namespace circuit::server::rewards
