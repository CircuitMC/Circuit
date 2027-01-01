// SPDX-License-Identifier: AGPL-3.0-only
#include "item_name.hpp"
#include "potion_label.hpp"
#include "reward_program.hpp"
#include <array>

namespace circuit::server {
namespace {
using protocol::nbt::Tag;

Tag translated(std::string key) {
    auto text = Tag::compound();
    text.set("translate", Tag::string(std::move(key)));
    return text;
}
ItemName named(const contracts::ItemStack& stack, const protocol::ContentTables& tables,
               const protocol::ComponentCodec& codec, const protocol::ComponentContext& context, bool dropped) {
    namespace items = gameplay::items;
    ItemName out;
    const std::string id(stack.empty() ? "minecraft:air" : items::info(stack.item)->name);
    auto key = (tables.block_id(id) ? "block.minecraft." : "item.minecraft.") + id.substr(id.find(':') + 1);
    out.text = translated(key);
    if (stack.empty()) return out;
    const rewards::Kit kit{codec, context};
    const auto part = [&](std::string_view name) -> std::optional<protocol::Bytes> {
        if (!codec.type_id(name)) return {};
        try {
            return rewards::component_of(kit, stack, name);
        } catch (const rewards::Unavailable&) {
            return {};
        }
    };
    const auto rarity = part("rarity");
    auto rank = rarity && rarity->size() == 1 ? std::to_integer<unsigned>(rarity->front()) : 0u;
    // Enchantments raise it, but not those that a book keeps.
    if (!codec.enchantments_of(stack.components, false).empty()) rank = rank < 2 ? 2 : 3;
    out.color = std::array{"white", "yellow", "aqua", "light_purple"}[std::min(rank, 3u)];

    if (const auto name = dropped ? std::nullopt : part("custom_name")) {
        out.text = rewards::read_tag(*name);
        out.custom = true;
        return out;
    }
    if (const auto book = dropped ? std::nullopt : part("written_book_content")) {
        protocol::Reader in(*book);
        if (auto title = in.string(32); title && title->find_first_not_of(" \t\r\n") != title->npos) {
            out.text = Tag::string(std::move(*title));
            return out;
        }
    }
    if (stack.components.empty()) {
        if (stack.item != items::tipped_arrow && stack.item != items::potion && stack.item != items::splash_potion &&
            stack.item != items::lingering_potion) return out;
    } else if (const auto name = part("item_name")) {
        auto text = rewards::read_tag(*name);
        if (text != out.text) {
            out.text = std::move(text);
            return out;
        }
    }
    if (stack.item == items::tipped_arrow || stack.item == items::potion || stack.item == items::splash_potion ||
        stack.item == items::lingering_potion)
        out.text = translated(key + ".effect." + std::string(potion_suffix(codec, stack.components)));
    else if (id == "minecraft:compass" && part("lodestone_tracker")) out.text = translated("item.minecraft.lodestone_compass");
    else if (id == "minecraft:player_head") {
        if (const auto profile = part("profile")) {
            protocol::Reader in(*profile);
            const auto named = in.boolean();
            auto name = named && *named ? in.string(16).value_or("") : std::string();
            if (!name.empty()) {
                auto with = Tag::list(protocol::nbt::TagType::string);
                with.push(Tag::string(std::move(name)));
                out.text = translated(key + ".named");
                out.text.set("with", std::move(with));
            }
        }
    } else if (id == "minecraft:shield") {
        constexpr std::array dyes{"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                  "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
        if (const auto base = part("base_color"); base && base->size() == 1 && std::to_integer<unsigned>(base->front()) < dyes.size())
            out.text = translated(key + '.' + dyes[std::to_integer<unsigned>(base->front())]);
    }
    return out;
}
} // namespace

ItemName item_name(const contracts::ItemStack& stack, const protocol::ContentTables& tables,
                   const protocol::ComponentCodec& codec, const protocol::ComponentContext& context) {
    return named(stack, tables, codec, context, false);
}

Tag dropped_name(const contracts::ItemStack& stack, const protocol::ContentTables& tables) {
    return named(stack, tables, *protocol::ComponentCodec::for_protocol(tables.protocol()), {}, true).text;
}

} // namespace circuit::server
