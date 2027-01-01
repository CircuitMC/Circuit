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

// A list which holds certain elements, a number of some, or a number in all.
// An element answers for more than one test.
template<class T>
std::function<bool(const std::vector<T>&)> gathered(const Json& node, const std::function<std::function<bool(const T&)>(const Json&)>& compile) {
    fields(node, {"contains", "count", "size"});
    std::vector<std::function<bool(const T&)>> wanted;
    std::vector<std::pair<std::function<bool(const T&)>, Range>> counted;
    if (const auto* list = node.find("contains")) {
        require(list->kind() == Json::Kind::array);
        for (const auto& v : list->items()) wanted.push_back(compile(v));
    }
    if (const auto* list = node.find("count")) {
        require(list->kind() == Json::Kind::array);
        for (const auto& v : list->items()) {
            fields(v, {"test", "count"});
            counted.emplace_back(compile(field(v, "test")), Range(&field(v, "count")));
        }
    }
    return [wanted = std::move(wanted), counted = std::move(counted), size = Range(node.find("size"))](const std::vector<T>& all) {
        return size.has(static_cast<double>(all.size())) &&
               std::ranges::all_of(wanted, [&](const auto& test) { return std::ranges::any_of(all, test); }) &&
               std::ranges::all_of(counted, [&](const auto& entry) {
                   return entry.second.has(static_cast<double>(std::ranges::count_if(all, entry.first)));
               });
    };
}

std::vector<Tag> elements(const Tag* list) {
    std::vector<Tag> out;
    if (list) for (const auto& item : list->items()) out.push_back(storage_element(item));
    return out;
}

std::string text_of(const Tag* value) {
    return value && value->type() == TagType::string ? std::string(value->text()) : std::string{};
}

// A page is its text, or the text and what the filter left of it.
const Tag* page(const Tag& value) {
    const auto* raw = value.type() == TagType::compound ? value.find("raw") : nullptr;
    return raw ? raw : &value;
}

std::function<bool(const Tag&)> explosion_test(const Json& node) {
    fields(node, {"shape", "has_twinkle", "has_trail"});
    const auto want = [&](std::string_view name) { return node.find(name) ? std::optional(flag(node, name)) : std::nullopt; };
    const auto* shape = node.string("shape");
    return [shape = shape ? std::optional(*shape) : std::nullopt, twinkle = want("has_twinkle"), trail = want("has_trail")](const Tag& v) {
        const auto is = [&](std::string_view name) { const auto* f = v.find(name); return f && f->integer() != 0; };
        return (!shape || text_of(v.find("shape")) == *shape) && (!twinkle || is("has_twinkle") == *twinkle) && (!trail || is("has_trail") == *trail);
    };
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
    if (name == "container" || name == "bundle_contents") {
        fields(node, {"items"});
        const auto* items = node.find("items");
        std::function<bool(const std::vector<ItemStack>&)> test;
        if (items) test = gathered<ItemStack>(*items, [&](const Json& v) -> std::function<bool(const ItemStack&)> {
            return [inner = stack_test(v, depth + 1), &game = data](const ItemStack& stack) {
                const RewardContext nowhere;
                Draw draw{game, {}, nowhere};
                return inner(draw, stack, stack.count);
            };
        });
        const auto& read = name == "container" ? data.container_of : data.bundle_of;
        return [parts, name, test = std::move(test), read](const ItemStack& stack) {
            if (!component_of(*parts, stack, name)) return false;
            if (!test) return true;
            auto content = std::vector<ItemStack>{};
            if (std::ranges::contains(stack.components.added(), *parts->codec.type_id(name), &contracts::ComponentPatch::Added::type)) {
                require(static_cast<bool>(read));
                auto found = read(stack.components);
                require(found.has_value());
                content = std::move(*found);
                std::erase_if(content, [](const ItemStack& s) { return s.empty(); });
            }
            return test(content);
        };
    }
    if (name == "firework_explosion")
        return [parts, test = explosion_test(node)](const ItemStack& stack) {
            const auto tag = saved(*parts, stack, "firework_explosion");
            return tag && test(*tag);
        };
    if (name == "fireworks") {
        fields(node, {"explosions", "flight_duration"});
        std::function<bool(const std::vector<Tag>&)> bursts;
        if (const auto* v = node.find("explosions")) bursts = gathered<Tag>(*v, explosion_test);
        return [parts, bursts = std::move(bursts), flight = Range(node.find("flight_duration"))](const ItemStack& stack) {
            const auto tag = saved(*parts, stack, "fireworks");
            if (!tag) return false;
            const auto* time = tag->find("flight_duration");
            return flight.has(time ? static_cast<double>(time->integer()) : 0) && (!bursts || bursts(elements(tag->find("explosions"))));
        };
    }
    if (name == "writable_book_content" || name == "written_book_content") {
        const bool signed_one = name == "written_book_content";
        if (signed_one) fields(node, {"pages", "author", "title", "generation", "resolved"});
        else fields(node, {"pages"});
        std::function<bool(const std::vector<Tag>&)> pages;
        if (const auto* v = node.find("pages"))
            pages = gathered<Tag>(*v, [&](const Json& text) -> std::function<bool(const Tag&)> {
                if (signed_one) return [parts, want = plain_text(text, tables), &tables = tables](const Tag& at) {
                    const auto& shown = *page(at);
                    // The older release keeps each page as the JSON of its text.
                    if (parts->codec.protocol() != 769 || shown.type() != TagType::string) return shown == want;
                    const auto form = Json::parse(shown.text());
                    return form && plain_text(*form, tables) == want;
                };
                require(text.kind() == Json::Kind::string);
                return [want = text.as_string()](const Tag& at) { return text_of(page(at)) == want; };
            });
        const auto word = [&](std::string_view key) { const auto* v = node.string(key); return v ? std::optional(*v) : std::nullopt; };
        return [parts, name, pages = std::move(pages), author = word("author"), title = word("title"), copies = Range(node.find("generation")),
                done = node.find("resolved") ? std::optional(flag(node, "resolved")) : std::nullopt](const ItemStack& stack) {
            const auto tag = saved(*parts, stack, name);
            if (!tag) return false;
            const auto number = [&](std::string_view key) { const auto* v = tag->find(key); return v ? v->integer() : 0; };
            return (!author || text_of(tag->find("author")) == *author) && (!title || (tag->find("title") && text_of(page(*tag->find("title"))) == *title)) &&
                   copies.has(static_cast<double>(number("generation"))) && (!done || (number("resolved") != 0) == *done) &&
                   (!pages || pages(elements(tag->find("pages"))));
        };
    }
    if (name == "attribute_modifiers") {
        fields(node, {"modifiers"});
        std::function<bool(const std::vector<Tag>&)> test;
        if (const auto* v = node.find("modifiers"))
            test = gathered<Tag>(*v, [&](const Json& entry) -> std::function<bool(const Tag&)> {
                fields(entry, {"attribute", "id", "amount", "operation", "slot"});
                const auto* of = entry.find("attribute");
                const auto word = [&](std::string_view key) { const auto* w = entry.string(key); return w ? std::optional(*w) : std::nullopt; };
                const auto* id = entry.find("id");
                return [of = of ? std::optional(set("attribute", *of)) : std::nullopt, id = id ? std::optional(key(*id)) : std::nullopt,
                        amount = Range(entry.find("amount")), operation = word("operation"), slot = word("slot")](const Tag& at) {
                    const auto* number = at.find("amount");
                    const auto* place = at.find("slot");
                    return (!of || listed(*of, at.find("type"))) && (!id || key(text_of(at.find("id"))) == *id) &&
                           amount.has(number ? number->real() : 0) && (!operation || text_of(at.find("operation")) == *operation) &&
                           (!slot || (place ? text_of(place) : "any") == *slot);
                };
            });
        return [parts, test = std::move(test)](const ItemStack& stack) {
            const auto tag = saved(*parts, stack, "attribute_modifiers");
            if (!tag) return false;
            return !test || test(elements(tag->type() == TagType::list ? &*tag : tag->find("modifiers")));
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
