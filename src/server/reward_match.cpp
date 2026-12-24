// SPDX-License-Identifier: AGPL-3.0-only
// Tests of an item's components, in item predicates of loot tables, item
// modifiers and advancements: "components" compares whole values,
// "predicates" parts of them (minecraft.wiki "Data component predicate").
#include "reward_program.hpp"
#include "item_argument.hpp"
#include "potion_components.hpp"

namespace circuit::server::rewards {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using Match = std::function<bool(const ItemStack&)>;

struct Range {
    std::optional<double> low{}, high{};
    explicit Range(const Json* v) {
        if (!v) return;
        if (v->kind() == Json::Kind::number) {
            low = high = v->as_number();
            return;
        }
        fields(*v, {"min", "max"});
        for (const auto& [name, bound] : v->members()) {
            require(bound.kind() == Json::Kind::number);
            (name == "min" ? low : high) = bound.as_number();
        }
    }
    [[nodiscard]] bool has(double n) const { return !(low && n < *low) && !(high && n > *high); }
};

std::optional<Tag> saved(const Kit& kit, const ItemStack& stack, std::string_view name) {
    const auto value = component_of(kit, stack, name);
    if (!value) return {};
    if (name == "potion_contents") {
        // Contents nobody wrote are the empty ones of the item.
        if (!std::ranges::contains(stack.components.added(), *kit.codec.type_id(name), &contracts::ComponentPatch::Added::type))
            return Tag::compound();
        auto tag = potion_to_tag(kit.codec, stack.components, {*kit.codec.type_id(name), *value}, potion_form(stack.item, true));
        require(tag.has_value());
        return std::move(*tag);
    }
    auto tag = kit.codec.to_save(*kit.codec.type_id(name), *value, kit.context);
    require(tag.has_value());
    return std::move(*tag);
}

// Every field and list element asked for occurs in the data.
bool part_of(const Tag& asked, const Tag& data) {
    if (asked.type() != data.type()) return false;
    if (asked.type() == TagType::compound) {
        for (std::size_t i = 0; i < asked.keys().size(); ++i) {
            const auto* found = data.find(asked.keys()[i]);
            if (!found || !part_of(asked.items()[i], *found)) return false;
        }
        return true;
    }
    if (asked.type() == TagType::list) {
        if (asked.items().empty()) return data.items().empty();
        return std::ranges::all_of(asked.items(), [&](const Tag& wanted) {
            return std::ranges::any_of(data.items(), [&](const Tag& other) { return part_of(wanted, other); });
        });
    }
    return asked == data;
}

bool listed(const std::set<std::string, std::less<>>& allowed, const Tag* value) {
    return value && value->type() == TagType::string && allowed.contains(key(value->text()));
}

} // namespace

Match Compiler::component_test(std::string_view raw, const Json& node, bool partial, int depth) {
    consume(depth);
    const auto id = key(raw);
    require(id.starts_with("minecraft:"));
    const auto name = id.substr(10);
    const auto parts = kit();
    if (!partial) {
        if (name == "damage")
            return [n = integer(node, 0, INT32_MAX)](const ItemStack& stack) {
                return gameplay::items::max_damage(stack) > 0 && stack.damage == n;
            };
        return [parts, name, value = component_value(name, node)](const ItemStack& stack) {
            return component_of(*parts, stack, name) == value;
        };
    }
    const auto set = [&](std::string_view registry, const Json& spec) {
        const auto list = ids(registry, spec);
        return std::set<std::string, std::less<>>(list.begin(), list.end());
    };
    if (name == "damage") {
        fields(node, {"damage", "durability"});
        return [worn = Range(node.find("damage")), left = Range(node.find("durability"))](const ItemStack& stack) {
            const auto most = gameplay::items::max_damage(stack);
            return most > 0 && worn.has(stack.damage) && left.has(most - static_cast<int>(stack.damage));
        };
    }
    if (name == "enchantments" || name == "stored_enchantments") {
        require(node.kind() == Json::Kind::array);
        struct Asked {
            std::optional<std::set<std::string, std::less<>>> ids;
            Range levels;
            bool any_level;
        };
        std::vector<Asked> asked;
        for (const auto& v : node.items()) {
            fields(v, {"enchantments", "levels"});
            const auto* which = v.find("enchantments");
            asked.push_back({which ? std::optional(set("enchantment", *which)) : std::nullopt, Range(v.find("levels")),
                             !v.find("levels")});
        }
        return [parts, name, asked = std::move(asked)](const ItemStack& stack) {
            const auto tag = saved(*parts, stack, name);
            if (!tag) return false;
            const auto* wrapped = tag->find("levels");
            const auto& levels = wrapped && wrapped->type() == TagType::compound ? *wrapped : *tag;
            return std::ranges::all_of(asked, [&](const Asked& want) {
                for (std::size_t i = 0; i < levels.keys().size(); ++i)
                    if ((!want.ids || want.ids->contains(key(levels.keys()[i]))) &&
                        (want.any_level || want.levels.has(static_cast<double>(levels.items()[i].integer())))) return true;
                return false;
            });
        };
    }
    if (name == "potion_contents") {
        std::set<std::string, std::less<>> allowed;
        const auto add = [&](const Json& v) { allowed.insert(key(v)); };
        if (node.kind() == Json::Kind::array) std::ranges::for_each(node.items(), add);
        else add(node);
        return [parts, allowed = std::move(allowed)](const ItemStack& stack) {
            const auto tag = saved(*parts, stack, "potion_contents");
            return tag && listed(allowed, tag->type() == TagType::string ? &*tag : tag->find("potion"));
        };
    }
    if (name == "custom_data") {
        std::optional<Tag> asked;
        if (node.kind() == Json::Kind::string) asked = storage_literal(node.as_string(), modern(*parts));
        else asked = literal(node);
        require(asked && asked->type() == TagType::compound);
        return [parts, asked = std::move(*asked)](const ItemStack& stack) {
            const auto tag = saved(*parts, stack, "custom_data");
            return part_of(asked, tag ? *tag : Tag::compound());
        };
    }
    if (name == "jukebox_playable") {
        fields(node, {"song"});
        const auto* song = node.find("song");
        return [parts, allowed = song ? std::optional(set("jukebox_song", *song)) : std::nullopt](const ItemStack& stack) {
            const auto tag = saved(*parts, stack, "jukebox_playable");
            return tag && (!allowed || listed(*allowed, tag->type() == TagType::string ? &*tag : tag->find("song")));
        };
    }
    if (name == "trim") {
        fields(node, {"material", "pattern"});
        const auto* material = node.find("material");
        const auto* pattern = node.find("pattern");
        return [parts, of = material ? std::optional(set("trim_material", *material)) : std::nullopt,
                as = pattern ? std::optional(set("trim_pattern", *pattern)) : std::nullopt](const ItemStack& stack) {
            const auto tag = saved(*parts, stack, "trim");
            return tag && (!of || listed(*of, tag->find("material"))) && (!as || listed(*as, tag->find("pattern")));
        };
    }
    throw Unavailable{};
}

} // namespace circuit::server::rewards

namespace circuit::server {
std::function<bool(const contracts::ItemStack&)> compile_component_test(
    std::string_view name, const auth::Json& expected, bool partial, const gameplay::GameData& game,
    const data::DataPacks& packs, const protocol::ContentTables& tables, const protocol::ComponentCodec& codec,
    const protocol::ComponentContext& context) {
    rewards::Compiler compiler{packs, tables, codec, context, game};
    compiler.remaining = 4096;
    try {
        return compiler.component_test(name, expected, partial, 0);
    } catch (const rewards::Unavailable&) {
        return {};
    }
}
} // namespace circuit::server
