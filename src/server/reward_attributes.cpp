// SPDX-License-Identifier: AGPL-3.0-only
#include "reward_attributes.hpp"
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/items.hpp>
#include <string>

namespace circuit::server::rewards {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace items = gameplay::items;
namespace equipment = gameplay::equipment;

// The values are those the item reports of the official servers list
// (tests/fixtures/items/attributes-*.tsv).
Tag default_attributes(std::uint16_t item, std::int32_t protocol) {
    auto out = Tag::list(TagType::end);
    const auto add = [&](const char* type, std::string id, double amount, std::string slot) {
        auto entry = Tag::compound();
        entry.set("type", Tag::string(std::string("minecraft:") + type));
        entry.set("id", Tag::string("minecraft:" + id));
        entry.set("amount", Tag::double_(amount));
        entry.set("operation", Tag::string("add_value"));
        entry.set("slot", Tag::string(std::move(slot)));
        out.push(std::move(entry));
    };
    const auto body = [&](double armor, double toughness) {
        add("armor", "armor.body", armor, "body");
        add("armor_toughness", "armor.body", toughness, "body");
    };
    if (const auto weapon = equipment::weapon(item)) {
        add("attack_damage", "base_attack_damage", weapon->damage, "mainhand");
        add("attack_speed", "base_attack_speed", weapon->speed, "mainhand");
        return out;
    }
    switch (item) {
    case items::leather_horse_armor: body(3, 0); return out;
    case items::iron_horse_armor: body(5, 0); return out;
    case items::golden_horse_armor: body(7, 0); return out;
    case items::diamond_horse_armor: body(11, 2); return out;
    case items::wolf_armor: body(11, 0); return out;
    // A worn head or pumpkin hides its wearer from the locator bar.
    case items::carved_pumpkin: case items::player_head: case items::zombie_head: case items::creeper_head:
    case items::dragon_head: case items::piglin_head: case items::skeleton_skull: case items::wither_skeleton_skull: {
        if (protocol == 769) return out;
        auto entry = Tag::compound(), display = Tag::compound();
        entry.set("type", Tag::string("minecraft:waypoint_transmit_range"));
        entry.set("id", Tag::string("minecraft:waypoint_transmit_range_hide"));
        entry.set("amount", Tag::double_(-1));
        entry.set("operation", Tag::string("add_multiplied_total"));
        entry.set("slot", Tag::string("head"));
        display.set("type", Tag::string("hidden"));
        entry.set("display", std::move(display));
        out.push(std::move(entry));
        return out;
    }
    default: break;
    }
    const auto* worn = equipment::wearable(item);
    if (!worn || worn->armor <= 0) return out;
    const std::string id(equipment::armor_modifier(worn->slot)), slot(equipment::slot_name(worn->slot));
    add("armor", id, worn->armor, slot);
    add("armor_toughness", id, worn->toughness, slot);
    if (worn->knockback_resistance > 0)
        add("knockback_resistance", id, static_cast<float>(worn->knockback_resistance), slot);
    return out;
}

} // namespace circuit::server::rewards
