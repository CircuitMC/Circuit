// SPDX-License-Identifier: AGPL-3.0-only
#include "component_fault.hpp"
#include "predicate_snbt.hpp"
#include "storage_order.hpp"
#include "text_component.hpp"
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/potions.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/nbt_list.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <functional>
#include <ranges>

namespace circuit::server {
namespace {
using protocol::ComponentCodec;
using protocol::ComponentContext;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using Fault = std::optional<std::string>;
using Words = std::initializer_list<std::string_view>;

constexpr Words colors{"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray", "light_gray", "cyan", "purple", "blue",
                       "brown", "green", "red", "black"};

// One component value, looked at field by field in the order in which the
// servers read it. The first fault is the one they name.
struct Look {
    const ComponentCodec& codec;
    const ComponentContext& context;
    bool modern = codec.protocol() == 772;

    std::string shown(const Tag& tag) const {
        // The older servers have turned a list of whole numbers into an array.
        if (!modern && tag.type() == TagType::list && !tag.items().empty() &&
            std::ranges::all_of(tag.items(), [](const Tag& one) { return one.type() == TagType::int_; })) {
            std::string out = "[I;";
            for (const auto& one : tag.items()) out += (out.size() > 3 ? "," : "") + std::to_string(one.integer());
            return out + "]";
        }
        return (tag.type() == TagType::compound ? predicate_snbt(tag, modern) : macro_snbt(tag, modern)).value_or("?");
    }

    static bool numeric(const Tag& tag) {
        const auto type = tag.type();
        return type == TagType::byte_ || type == TagType::short_ || type == TagType::int_ || type == TagType::long_ ||
               type == TagType::float_ || type == TagType::double_;
    }
    static std::int64_t whole(const Tag& tag) {
        return tag.type() == TagType::float_ || tag.type() == TagType::double_ ? static_cast<std::int32_t>(std::clamp(std::floor(tag.real()), -2147483648., 2147483647.)) : static_cast<std::int32_t>(tag.integer());
    }
    static std::string decimal(const Tag& tag) {
        const auto value = tag.type() == TagType::float_ || tag.type() == TagType::double_ ? tag.real() : static_cast<double>(tag.integer());
        auto text = std::format("{}", static_cast<float>(value));
        return text.contains('.') || text.contains('e') ? text : text + ".0";
    }
    static double real(const Tag& tag) {
        return tag.type() == TagType::float_ || tag.type() == TagType::double_ ? tag.real() : static_cast<double>(tag.integer());
    }

    Fault number(const Tag& tag) const { return numeric(tag) ? Fault{} : "Not a number"; }
    Fault range(const Tag& tag, int low, int high) const {
        if (auto fault = number(tag)) return fault;
        const auto n = whole(tag);
        return n >= low && n <= high ? Fault{} : std::format("Value must be within range [{};{}]: {}", low, high, n);
    }
    Fault positive(const Tag& tag) const {
        if (auto fault = number(tag)) return fault;
        return whole(tag) > 0 ? Fault{} : std::format("Value must be positive: {}", whole(tag));
    }
    Fault natural(const Tag& tag) const {
        if (auto fault = number(tag)) return fault;
        return whole(tag) >= 0 ? Fault{} : std::format("Value must be non-negative: {}", whole(tag));
    }
    Fault positive_real(const Tag& tag) const {
        if (auto fault = number(tag)) return fault;
        return real(tag) > 0 ? Fault{} : "Value must be positive: " + decimal(tag);
    }
    Fault natural_real(const Tag& tag) const {
        if (auto fault = number(tag)) return fault;
        return real(tag) >= 0 ? Fault{} : "Value must be non-negative: " + decimal(tag);
    }
    Fault string(const Tag& tag) const { return tag.type() == TagType::string ? Fault{} : "Not a string"; }
    Fault word(const Tag& tag, Words known) const {
        if (auto fault = string(tag)) return fault;
        return std::ranges::contains(known, std::string_view(tag.text())) ? Fault{} : "Unknown element name:" + tag.text();
    }
    static std::string full(std::string_view name) { return (name.contains(':') ? "" : "minecraft:") + std::string(name); }
    Fault id(const Tag& tag) const {
        if (auto fault = string(tag)) return fault;
        const auto& text = tag.text();
        if (protocol::valid_identifier(text)) return {};
        const auto colon = text.find(':');
        const bool place = colon != text.npos && !std::ranges::all_of(text.substr(0, colon), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'; });
        return std::format("Not a valid resource location: {} Non [a-z0-9{}._-] character in {} of location: {}", text, place ? "" : "/",
                           place ? "namespace" : "path", full(text));
    }
    bool known(std::string_view registry, const Tag& name) const {
        const auto text = full(name.text());
        if (registry == "potion") return gameplay::potions::id(text).has_value();
        if (registry == "mob_effect") return gameplay::effects::id(text).has_value();
        if (registry == "item") return gameplay::items::by_name(text).has_value() || text == "minecraft:air";
        if (registry == "data_component_type") return codec.type_id(std::string_view(text).substr(text.starts_with("minecraft:") ? 10 : 0)).has_value();
        return context.id_of && context.id_of(registry, text).has_value();
    }
    static std::string unknown_key(std::string_view registry, std::string_view name) {
        return std::format("Unknown registry key in ResourceKey[minecraft:root / minecraft:{}]: {}", registry, full(name));
    }
    // An entry of a registry that the game itself fills.
    Fault builtin(const Tag& tag, std::string_view registry) const {
        if (auto fault = id(tag)) return fault;
        return known(registry, tag) ? Fault{} : unknown_key(registry, tag.text());
    }
    // An entry of a registry that packs fill.
    Fault holder(const Tag& tag, std::string_view registry) const {
        if (tag.type() != TagType::string) return {};
        if (auto fault = id(tag)) return fault;
        return known(registry, tag) ? Fault{} : std::format("Failed to get element ResourceKey[minecraft:{} / {}]", registry, full(tag.text()));
    }
    Fault element(const Tag& tag, std::string_view registry) const {
        if (auto fault = id(tag)) return fault;
        return known(registry, tag) ? Fault{} : "Failed to get element " + full(tag.text());
    }
    static std::string either(const std::string& first, const std::string& second) {
        return "Failed to parse either. First: " + first + "; Second: " + second;
    }

    Fault map(const Tag& tag) const { return tag.type() == TagType::compound ? Fault{} : "Not a map: " + shown(tag); }
    Fault list(const Tag& tag, const std::function<Fault(const Tag&)>& each, std::size_t most = SIZE_MAX) const {
        if (tag.type() != TagType::list) return "Not a list: " + shown(tag);
        if (tag.items().size() > most) return std::format("List is too long: {}, expected range [0-{}]", tag.items().size(), most);
        for (const auto& item : tag.items()) if (auto fault = each(protocol::nbt::list_element(item))) return fault;
        return {};
    }
    struct Field {
        std::string_view name;
        std::function<Fault(const Tag&)> look;
        bool needed{};
    };
    Fault fields(const Tag& tag, const std::vector<Field>& all) const {
        if (auto fault = map(tag)) return fault;
        for (const auto& field : all) {
            const auto* value = tag.find(field.name);
            if (!value) {
                if (field.needed) return std::format("No key {} in MapLike[{}]", field.name, shown(tag));
            } else if (auto fault = field.look(*value)) return fault;
        }
        return {};
    }
    // A map with free keys names the entry that it left out.
    Fault entries(const Tag& tag, const std::function<Fault(const std::string&, const Tag&)>& each) const {
        if (auto fault = map(tag)) return fault;
        for (std::size_t i = 0; i < tag.keys().size(); ++i)
            if (auto fault = each(tag.keys()[i], tag.items()[i])) {
                auto entry = Tag::compound();
                entry.set(tag.keys()[i], tag.items()[i]);
                return *fault + " missed input: " + shown(entry);
            }
        return {};
    }
    Fault stack(const Tag& tag) const {
        return fields(tag, {{"id", [&](const Tag& v) { return builtin(v, "item"); }, true}, {"count", [&](const Tag& v) { return range(v, 1, 99); }}});
    }

    Fault enchantments(const Tag& tag) const {
        const auto& levels = tag.type() == TagType::compound && tag.find("levels") && tag.find("levels")->type() == TagType::compound
            ? *tag.find("levels") : tag;
        std::vector<std::string> seen;
        return entries(storage_order(levels, !modern), [&](const std::string& name, const Tag& level) -> Fault {
            if (std::ranges::contains(seen, full(name)))
                return std::format("Duplicate entry for key: 'Reference{{ResourceKey[minecraft:enchantment / {}]=Enchantment {}}}'", full(name), title(full(name)));
            seen.push_back(full(name));
            if (auto fault = element(Tag::string(name), "enchantment")) return fault;
            if (auto fault = number(level)) return fault;
            const auto n = whole(level);
            return n >= 1 && n <= 255 ? Fault{} : std::format("Value {} outside of range [1:255]", n);
        });
    }
    // The English name of an enchantment of the game.
    static std::string title(std::string_view id) {
        if (!id.starts_with("minecraft:")) return std::string(id);
        if (id.ends_with("_curse")) return "Curse of " + title("minecraft:" + std::string(id.substr(10, id.size() - 16)));
        std::string out;
        for (const auto word : std::views::split(id.substr(10), '_')) {
            std::string part(std::string_view{word});
            if (part != "of" && !part.empty()) part.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(part.front())));
            out += (out.empty() ? "" : " ") + part;
        }
        return out;
    }
    Fault modifiers(const Tag& tag) const {
        const auto& all = tag.type() == TagType::compound && tag.find("modifiers") ? *tag.find("modifiers") : tag;
        if (auto fault = list(all, [&](const Tag& one) {
                return fields(one, {{"type", [&](const Tag& v) { return id(v); }, true}, {"id", [&](const Tag& v) { return id(v); }, true},
                                    {"amount", [&](const Tag& v) { return number(v); }, true},
                                    {"operation", [&](const Tag& v) { return word(v, {"add_value", "add_multiplied_base", "add_multiplied_total"}); }, true},
                                    {"slot", [&](const Tag& v) { return word(v, {"any", "mainhand", "offhand", "hand", "feet", "legs", "chest",
                                                                                 "head", "armor", "body", "saddle"}); }}});
            })) return fault;
        for (const auto& one : all.items()) return unknown_key("attribute", one.find("type")->text());
        return {};
    }
    Fault book(const Tag& tag) const {
        return fields(tag, {{"title", [&](const Tag& v) -> Fault {
                                if (v.type() != TagType::string || v.text().size() <= 32) return {};
                                const auto text = shown(v);
                                return either("Not a map: " + text, std::format("String {} is too long: {}, expected range [0-32]", text, v.text().size()));
                            }, true},
                            {"author", [&](const Tag& v) { return string(v); }, true},
                            {"generation", [&](const Tag& v) { return range(v, 0, 3); }}});
    }
    Fault explosion(const Tag& tag) const {
        return fields(tag, {{"shape", [&](const Tag& v) { return word(v, {"small_ball", "large_ball", "star", "creeper", "burst"}); }, true}});
    }
    Fault saved_entity(const Tag& tag) const {
        if (auto fault = map(tag)) return fault;
        return tag.find("id") ? Fault{} : "Missing id for entity in: " + shown(tag);
    }
    Fault blocks(const Tag& tag) const {
        const auto one = [&](const Tag& v) {
            return fields(v, {{"blocks", [&](const Tag& b) -> Fault {
                if (b.type() != TagType::string || !b.text().starts_with('#')) return {};
                const auto name = full(std::string_view(b.text()).substr(1));
                return context.has_block_tag && context.has_block_tag(name) ? Fault{} : "Missing tag: '" + name + "' in 'minecraft:block'";
            }}});
        };
        if (tag.type() == TagType::compound) return one(tag);
        const auto text = "Not a map: " + shown(tag);
        return either(text, text);
    }
    Fault consumable(const Tag& tag) const {
        return fields(tag, {{"consume_seconds", [&](const Tag& v) { return natural_real(v); }},
                            {"animation", [&](const Tag& v) { return word(v, {"none", "eat", "drink", "block", "bow", "spear", "crossbow", "spyglass",
                                                                              "toot_horn", "brush", "bundle"}); }},
                            {"on_consume_effects", [&](const Tag& v) {
                                return list(v, [&](const Tag& effect) {
                                    return fields(effect, {{"type", [&](const Tag& type) -> Fault {
                                        if (auto fault = id(type)) return fault;
                                        const Words all{"minecraft:apply_effects", "minecraft:remove_effects", "minecraft:clear_all_effects",
                                                        "minecraft:teleport_randomly", "minecraft:play_sound"};
                                        return std::ranges::contains(all, std::string_view(full(type.text()))) ? Fault{}
                                            : unknown_key("consume_effect_type", type.text());
                                    }, true}});
                                });
                            }}});
    }
    Fault value(std::string_view key, const Tag& tag) const {
        const auto is = [&](Words names) { return std::ranges::contains(names, key); };
        if (key == "max_stack_size") return range(tag, 1, 99);
        if (key == "max_damage") return positive(tag);
        if (is({"damage", "repair_cost"})) return natural(tag);
        if (key == "ominous_bottle_amplifier") return range(tag, 0, 4);
        if (key == "potion_duration_scale") return natural_real(tag);
        if (key == "rarity") return word(tag, {"common", "uncommon", "rare", "epic"});
        if (is({"base_color", "wolf/collar", "cat/collar", "sheep/color", "shulker/color", "tropical_fish/base_color", "tropical_fish/pattern_color"}))
            return word(tag, colors);
        // The names of these are few, and the value was refused.
        if (is({"fox/variant", "salmon/size", "parrot/variant", "tropical_fish/pattern", "mooshroom/variant", "rabbit/variant", "horse/variant",
                "llama/variant", "axolotl/variant"})) return word(tag, {});
        if (is({"villager/variant", "wolf/variant", "wolf/sound_variant", "pig/variant", "cow/variant", "frog/variant", "cat/variant", "painting/variant"}))
            return tag.type() == TagType::string && !id(tag) ? Fault{"Failed to get element " + full(tag.text())} : id(tag);
        if (key == "chicken/variant" || key == "jukebox_playable" || key == "instrument") {
            const auto& name = key == "jukebox_playable" && !modern && tag.type() == TagType::compound && tag.find("song") ? *tag.find("song") : tag;
            if (name.type() != TagType::string || id(name)) return {};
            auto text = key == "instrument" ? std::format("Failed to get element ResourceKey[minecraft:instrument / {}]", full(name.text()))
                                            : "Failed to get element " + full(name.text());
            return key == "instrument" && !modern ? text : either(text, "Cannot parse as key without registry");
        }
        if (key == "enchantable") return fields(tag, {{"value", [&](const Tag& v) { return positive(v); }, true}});
        if (key == "use_cooldown")
            return fields(tag, {{"seconds", [&](const Tag& v) { return positive_real(v); }, true}, {"cooldown_group", [&](const Tag& v) { return id(v); }}});
        if (key == "intangible_projectile") return map(tag);
        if (key == "custom_data" && tag.type() != TagType::string) return either("Not a compound tag: " + shown(tag), "Not a string");
        if (is({"item_model", "tooltip_style"})) return id(tag);
        if (key == "use_remainder") return stack(tag);
        if (key == "dyed_color" && modern) return either("Not a number", "Not a list: " + shown(tag));
        if (is({"custom_name", "item_name"})) {
            const auto& tables = *protocol::ContentTables::for_protocol(codec.protocol());
            if (modern) return text::refusal(tag, tables);
            // The older one holds JSON in a string.
            if (tag.type() != TagType::string) return string(tag);
            const auto json = auth::Json::parse(tag.text());
            return json ? text::refusal(*json, tables) : std::nullopt;
        }
        if (key == "lore") return list(tag, [](const Tag&) { return Fault{}; }, 256);
        if (is({"enchantments", "stored_enchantments"})) return enchantments(tag);
        if (key == "attribute_modifiers") return modifiers(tag);
        if (key == "tooltip_display")
            return fields(tag, {{"hidden_components", [&](const Tag& v) { return list(v, [&](const Tag& name) { return builtin(name, "data_component_type"); }); }}});
        if (key == "trim") {
            const auto part = [&](std::string_view registry, std::string_view first) {
                return [this, registry, first](const Tag& v) -> Fault {
                    if (v.type() != TagType::compound) return holder(v, registry);
                    return v.find(first) ? Fault{} : std::format("No key {} in MapLike[{}]", first, shown(v));
                };
            };
            return fields(tag, {{"material", part("trim_material", modern ? "asset_name" : "ingredient"), true},
                                {"pattern", part("trim_pattern", "asset_id"), true}});
        }
        if (key == "potion_contents") {
            const auto fault = fields(tag, {{"potion", [&](const Tag& v) { return builtin(v, "potion"); }},
                {"custom_color", [&](const Tag& v) { return number(v); }},
                {"custom_effects", [&](const Tag& v) {
                    return list(v, [&](const Tag& effect) {
                        return fields(effect, {{"id", [&](const Tag& name) { return builtin(name, "mob_effect"); }, true},
                                               {"amplifier", [&](const Tag& n) { return number(n); }}, {"duration", [&](const Tag& n) { return number(n); }}});
                    });
                }},
                {"custom_name", [&](const Tag& v) { return string(v); }}});
            return tag.type() == TagType::compound ? fault : either(*fault, builtin(tag, "potion").value_or("?"));
        }
        if (key == "written_book_content") return book(tag);
        if (key == "firework_explosion") return explosion(tag);
        if (key == "fireworks") return fields(tag, {{"explosions", [&](const Tag& v) { return list(v, [&](const Tag& e) { return explosion(e); }, 256); }}});
        if (key == "banner_patterns")
            return list(tag, [&](const Tag& layer) {
                return fields(layer, {{"pattern", [&](const Tag& v) { return holder(v, "banner_pattern"); }, true}, {"color", [&](const Tag& v) { return word(v, colors); }, true}});
            });
        if (key == "pot_decorations") return list(tag, [&](const Tag& v) { return builtin(v, "item"); }, 4);
        if (key == "map_decorations")
            return entries(tag, [&](const std::string&, const Tag& mark) -> Fault {
                const auto* type = mark.find("type");
                return type && type->type() == TagType::string ? unknown_key("map_decoration_type", type->text()) : Fault{};
            });
        if (key == "container")
            return list(tag, [&](const Tag& slot) {
                return fields(slot, {{"slot", [&](const Tag& v) -> Fault {
                                          if (auto fault = number(v)) return fault;
                                          const auto n = whole(v);
                                          return n >= 0 && n <= 255 ? Fault{} : std::format("Value {} outside of range [0:255]", n);
                                      }, true},
                                      {"item", [&](const Tag& v) { return stack(v); }, true}});
            }, 256);
        if (is({"bundle_contents", "charged_projectiles"})) return list(tag, [&](const Tag& v) { return stack(v); });
        if (key == "lock") return map(tag);
        if (key == "bees")
            return list(tag, [&](const Tag& bee) {
                const auto any = [](const Tag&) { return Fault{}; };
                return fields(bee, {{"ticks_in_hive", any, true}, {"min_ticks_in_hive", any, true}});
            });
        if (key == "block_state") return entries(tag, [&](const std::string&, const Tag& v) { return string(v); });
        if (is({"block_entity_data", "entity_data"})) return saved_entity(tag);
        if (key == "profile") {
            const auto* name = tag.type() == TagType::compound ? tag.find("name") : &tag;
            if (!name || name->type() != TagType::string) return {};
            return std::ranges::all_of(name->text(), [](char c) { return c > ' ' && c < 127; }) ? Fault{}
                : "Player name contained disallowed characters: '" + name->text() + "'";
        }
        if (key == "debug_stick_state")
            return entries(tag, [&](const std::string& block, const Tag& v) -> Fault {
                if (auto fault = string(v)) return fault;
                return "No property on " + full(block) + " with name: " + v.text();
            });
        if (key == "food")
            return fields(tag, {{"nutrition", [&](const Tag& v) { return natural(v); }, true}, {"saturation", [&](const Tag& v) { return number(v); }, true}});
        if (key == "consumable") return consumable(tag);
        if (key == "tool") return fields(tag, {{"rules", [&](const Tag& v) { return list(v, [&](const Tag& rule) { return map(rule); }); }, true}});
        if (key == "equippable")
            return fields(tag, {{"slot", [&](const Tag& v) { return word(v, {"mainhand", "offhand", "feet", "legs", "chest", "head", "body", "saddle"}); }, true}});
        if (is({"can_place_on", "can_break"})) return blocks(tag);
        if (key == "blocks_attacks")
            return fields(tag, {{"block_delay_seconds", [&](const Tag& v) { return natural_real(v); }}, {"disable_cooldown_scale", [&](const Tag& v) { return natural_real(v); }}});
        if (key == "weapon")
            return fields(tag, {{"item_damage_per_attack", [&](const Tag& v) { return natural(v); }}, {"disable_blocking_for_seconds", [&](const Tag& v) { return natural_real(v); }}});
        return {};
    }

    Fault test(std::string_view key, const Tag& tag) const {
        if (key == "count") return either(tag.type() == TagType::compound ? "Not a number" : "Not a map: " + shown(tag), "Not a number");
        if (key == "enchantments" || key == "stored_enchantments") return list(tag, [&](const Tag& one) { return map(one); });
        if (key == "custom_data") return either("Not a string", "Not a compound tag: " + shown(tag));
        if (key == "potion_contents" && tag.type() == TagType::string) {
            if (!tag.text().starts_with('#') && gameplay::potions::id(full(tag.text()))) return {};
            if (tag.text().starts_with('#')) return "Missing tag: '" + full(std::string_view(tag.text()).substr(1)) + "' in 'minecraft:potion'";
            return either("Not a tag id", either("Not a list: " + shown(tag), "Failed to get element " + full(tag.text())));
        }
        if (key == "potion_contents" && tag.type() == TagType::list)
            return list(tag, [&](const Tag& one) { return one.type() == TagType::string ? test(key, one) : string(one); });
        if (key == "firework_explosion")
            return fields(tag, {{"shape", [&](const Tag& v) { return word(v, {"small_ball", "large_ball", "star", "creeper", "burst"}); }}});
        return map(tag);
    }
};

CommandFailure named(std::string key, std::string_view component, Fault fault, std::size_t cursor) {
    return {std::move(key), {"minecraft:" + std::string(component), std::move(fault).value_or("Invalid or unsupported value")}, cursor};
}
} // namespace

CommandFailure component_fault(std::string_view key, const Tag& value, const ComponentCodec& codec, const ComponentContext& context,
                               std::size_t cursor) {
    return named("arguments.item.component.malformed", key, Look{codec, context}.value(key, value), cursor);
}

std::optional<CommandFailure> component_test_fault(std::string_view key, const Tag& value, const ComponentCodec& codec, const ComponentContext& context,
                                    std::size_t cursor) {
    auto fault = Look{codec, context}.test(key, value);
    if (!fault) return {};
    return named("arguments.item.predicate.malformed", key, std::move(fault), cursor);
}
} // namespace circuit::server
