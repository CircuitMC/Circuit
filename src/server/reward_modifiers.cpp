// SPDX-License-Identifier: AGPL-3.0-only
#include "reward_program.hpp"
#include <stdexcept>
#include <limits>

namespace circuit::server::rewards {

Modifiers Compiler::modifiers(const Json& node, int depth) {
    Modifiers out;
    if (const auto* list = node.find("functions")) {
        if (list->kind() != Json::Kind::array) invalid("functions is not a list");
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
        const bool looting = key(field(node, "enchantment")) == "minecraft:looting";
        const int limit = node.find("limit") ? integer(field(node, "limit"), 0, 1'000'000) : 0;
        body = [limit, looting, n = number(field(node, "count"), depth + 1)](Draw& d, Draft& s) {
            if (d.context.attacker.type.empty() && !d.context.looting) return;
            require(looting);
            if (!d.context.looting) return;
            const int extra = static_cast<int>(std::floor(d.context.looting * n(d, false) + .5f));
            // As in the death rules, a negative eye or coal roll gives
            // an empty stack. Looting can still add items to it.
            s.count = std::max(0, s.count) + extra;
            if (limit) s.count = std::min(s.count, limit);
            require(std::abs(s.count) <= 1'000'000);
        };
    } else if (kind == "set_damage") {
        fields(node, {"function", "conditions", "damage", "add"});
        body = [parts = kit(), add = flag(node, "add"), amount = number(field(node, "damage"), depth + 1)](Draw& d, Draft& s) {
            const auto max = gameplay::items::max_damage(s.item);
            if (max <= 0 || !gameplay::items::has_damage(s.item) || component_of(*parts, s.item, "unbreakable")) return;
            require(max <= std::numeric_limits<std::uint16_t>::max());
            const float left = add ? 1.f - static_cast<float>(s.item.damage) / max : 0.f;
            const float remaining = std::clamp(left + amount(d, false), 0.f, 1.f);
            require(gameplay::items::set_damage(s.item, static_cast<std::int32_t>(std::floor((1.f - remaining) * max))));
        };
    } else if (kind == "set_item") {
        fields(node, {"function", "conditions", "item"});
        body = [parts = kit(), id = item(key(field(node, "item")))](Draw&, Draft& s) {
            s.item.item = id;
            settle_components(*parts, s.item);
        };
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
        // A reference to nothing changes nothing.
        if (const auto value = resource("item_modifier", key(field(node, "name")))) body = modifier(*value, depth + 1);
        else body = [](Draw&, Draft&) {};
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

std::optional<Json> Compiler::resource(std::string_view kind, const std::string& name) const {
    if (!checking_file.empty()) return {};
    const auto* files = packs.resources(kind);
    if (!files) return {};
    const auto it = files->find(name);
    if (it == files->end()) return {};
    require(it->second.size() <= 65536);
    auto value = Json::parse(it->second);
    if (!value) return {};
    return std::move(*value);
}

namespace {
struct Program final : gameplay::ItemModifier {
    Modifier body;
    [[nodiscard]] std::optional<ItemStack> apply(const GameData& data, RewardRandom& random, const RewardContext& context,
                                                 const ItemStack& stack) const override {
        try {
            Draw d{data, random, context};
            Draft s{stack, stack.count};
            body(d, s);
            if (s.count <= 0) s.item = {};
            else s.item.count = static_cast<std::uint8_t>(std::min<int>(s.count, gameplay::items::max_stack(s.item)));
            random = d.random;
            return s.item;
        } catch (const Unavailable&) {
            return {};
        } catch (const std::logic_error&) {
            return {};
        }
    }
};

struct Predicate final : gameplay::RewardPredicate {
    Conditions tests;
    [[nodiscard]] std::optional<bool> test(const GameData& data, RewardRandom& random, const RewardContext& context) const override {
        try {
            Draw d{data, random, context};
            const bool result = pass(d, tests);
            random = d.random;
            return result;
        } catch (const Unavailable&) {
            return {};
        } catch (const std::logic_error&) {
            return {};
        }
    }
};
} // namespace

} // namespace circuit::server::rewards

namespace circuit::server {
std::expected<std::shared_ptr<const gameplay::RewardPredicate>, std::string> compile_predicate(
    const auth::Json& node, const gameplay::GameData& game, const data::DataPacks& packs,
    const protocol::ContentTables& tables, const protocol::ComponentCodec& codec, const protocol::ComponentContext& context) {
    rewards::Compiler compiler{packs, tables, codec, context, game};
    compiler.remaining = 32768;
    try {
        auto program = std::make_shared<rewards::Predicate>();
        if (node.kind() == auth::Json::Kind::array)
            for (const auto& test : node.items()) program->tests.push_back(compiler.condition(test, 0));
        else program->tests.push_back(compiler.condition(node, 0));
        return program;
    } catch (const rewards::Invalid& error) {
        return std::unexpected(error.reason);
    } catch (const rewards::Unsupported& error) {
        return std::unexpected("unsupported " + error.feature);
    } catch (const rewards::Unavailable&) {
        return std::unexpected("unsupported predicate");
    } catch (const std::logic_error&) {
        return std::unexpected("value out of range");
    }
}

std::function<bool(const contracts::ItemStack&)> compile_item_test(
    const auth::Json& node, const gameplay::GameData& game, const data::DataPacks& packs,
    const protocol::ContentTables& tables, const protocol::ComponentCodec& codec, const protocol::ComponentContext& context) {
    rewards::Compiler compiler{packs, tables, codec, context, game};
    compiler.remaining = 32768;
    try {
        return [test = compiler.stack_test(node, 0), &game](const contracts::ItemStack& stack) {
            const gameplay::RewardContext nowhere;
            rewards::Draw draw{game, {}, nowhere};
            return !stack.empty() && test(draw, stack, stack.count);
        };
    } catch (const rewards::Unavailable&) {
        return {};
    } catch (const std::logic_error&) {
        return {};
    }
}

std::shared_ptr<const gameplay::ItemModifier> compile_item_modifier(
    const auth::Json& node, const gameplay::GameData& game, const data::DataPacks& packs,
    const protocol::ContentTables& tables, const protocol::ComponentCodec& codec, const protocol::ComponentContext& context) {
    rewards::Compiler compiler{packs, tables, codec, context, game};
    compiler.remaining = 32768;
    try {
        auto program = std::make_shared<rewards::Program>();
        program->body = compiler.modifier(node, 0);
        return program;
    } catch (const rewards::Unavailable&) {
        return {};
    } catch (const std::logic_error&) {
        // A value of the pack that no component or number can hold.
        return {};
    }
}
} // namespace circuit::server
