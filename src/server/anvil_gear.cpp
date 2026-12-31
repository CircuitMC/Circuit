// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_equipped.hpp"
#include "anvil_living_fields.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/item_ids.hpp>

namespace circuit::server::anvil::equipped {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using protocol::nbt::TagType;

namespace {
using Attr = GearAttribute;
double attribute_base(const Entity& e, Attr which) {
    const auto& p = e.mob().equipped().profile;
    const auto* horse = std::get_if<MountData>(&p.data);
    const auto body = gameplay::ground_body(e);
    switch (which) {
    case Attr::health: return horse ? horse->maximum : body.health;
    case Attr::resistance: return body.knockback_resistance;
    case Attr::flight: return e.kind == EntityKind::bee ? double(.6f) : e.kind == EntityKind::parrot ? double(.4f) : .05;
    case Attr::oxygen: return 0.;
    case Attr::speed:
        if (horse) return horse->speed;
        if (e.kind == EntityKind::happy_ghast) return .05;
        if (e.kind == EntityKind::ravager) return .3;
        if (e.kind == EntityKind::bat || e.kind == EntityKind::squid || e.kind == EntityKind::glow_squid ||
            e.kind == EntityKind::wandering_trader) return .7;
        if (e.kind == EntityKind::armadillo) return .14;
        if (e.kind == EntityKind::vex || e.kind == EntityKind::shulker || e.kind == EntityKind::phantom) return .7;
        if (e.kind == EntityKind::strider) return gameplay::ground_mob_profile(e.kind)->speed;
        if (const auto* stand = std::get_if<StandData>(&p.data)) return stand->legacy_speed ? double(.7f) : .7;
        return body.speed;
    case Attr::follow: return body.follow;
    case Attr::attack_knockback: return e.kind == EntityKind::ravager ? 1.5 : e.kind == EntityKind::hoglin || e.kind == EntityKind::zoglin ? 1. : 0.;
    case Attr::jump: return horse ? horse->jump : .42;
    case Attr::damage:
        // Variant 99 changes a rabbit's attack, not the saved attribute base.
        if (e.kind == EntityKind::rabbit) return gameplay::ground_mob_profile(e.kind)->attack;
        return body.attack;
    case Attr::armor:
        if (e.kind == EntityKind::rabbit && wildlife::as<wildlife::Rabbit>(p).variant == 99) return 8.;
        return e.kind == EntityKind::wither ? 4. : 0.;
    case Attr::toughness: case Attr::count: return 0.;
    }
    return 0.;
}

Tag write_attributes(const Entity& e) {
    auto result = Tag::list(TagType::end);
    for (const auto attr : e.mob().equipped().profile.attributes) {
        auto node = Tag::compound();
        node.set("id", Tag::string("minecraft:" + std::string(gear_attributes[std::to_underlying(attr)])));
        node.set("base", Tag::double_(attribute_base(e, attr)));
        if (attr == Attr::armor && e.kind == EntityKind::shulker &&
            std::get<ShulkerData>(e.mob().equipped().profile.data).covered) {
            auto mod = Tag::compound();
            mod.set("id", Tag::string("minecraft:covered"));
            mod.set("operation", Tag::string("add_value"));
            mod.set("amount", Tag::double_(20.));
            node.set("modifiers", Tag::list(TagType::compound)).push(std::move(mod));
        }
        if (attr == Attr::follow && e.mob().follow_bonus) {
            auto bonus = Tag::compound();
            bonus.set("id", Tag::string("minecraft:random_spawn_bonus"));
            bonus.set("operation", Tag::string("add_multiplied_base"));
            bonus.set("amount", Tag::double_(*e.mob().follow_bonus));
            node.set("modifiers", Tag::list(TagType::compound)).push(std::move(bonus));
        }
        result.push(std::move(node));
    }
    return result;
}

bool read_attributes(const Tag& list, Entity& e) {
    if (list.type() != TagType::list || list.items().size() > gear_attributes.size()) return false;
    auto& p = e.mob().edit_equipped().profile;
    for (const auto& node : list.items()) {
        const auto* id = node.find("id");
        const auto* base = node.find("base");
        if (!id || !base || !id->text().starts_with("minecraft:") ||
            base->type() != TagType::double_ || !std::isfinite(base->real())) return false;
        auto name = std::string_view(id->text()).substr(10);
        const auto it = std::ranges::find(gear_attributes, name);
        if (it == gear_attributes.end()) return false;
        const auto attr = static_cast<Attr>(it - gear_attributes.begin());
        const auto x = base->real();
        if (gameplay::equine(e.kind)) {
            auto& horse = std::get<MountData>(p.data);
            if (attr == Attr::health) horse.maximum = x;
            if (attr == Attr::speed) horse.speed = x;
            if (attr == Attr::jump) horse.jump = x;
        } else if (attr == Attr::health && e.kind == EntityKind::wolf) {
            wildlife::as<wildlife::Wolf>(p).tamed_health = x == 40.;
        } else if (attr == Attr::health && e.kind == EntityKind::panda) {
            wildlife::as<wildlife::Panda>(p).weak_health = x == 10.;
        } else if (attr == Attr::speed && e.kind == EntityKind::armor_stand) {
            std::get<StandData>(p.data).legacy_speed = x == .7f;
        } else if (attr == Attr::speed && e.kind == EntityKind::allay) {
            std::get<AllayData>(p.data).cage_speed = x == .3f;
        }
        if (x != attribute_base(e, attr) || std::ranges::find(p.attributes, attr) != p.attributes.end()) return false;
        if (const auto* mods = node.find("modifiers")) {
            if (mods->type() != TagType::list || mods->items().size() != 1 ||
                mods->items().front().type() != TagType::compound) return false;
            const auto* amount = mods->items().front().find("amount");
            if (!amount || amount->type() != TagType::double_ || !std::isfinite(amount->real())) return false;
            if (attr == Attr::armor && e.kind == EntityKind::shulker)
                std::get<ShulkerData>(p.data).covered = true;
            else if (attr == Attr::follow) e.mob().follow_bonus = amount->real();
            else return false;
        }
        p.attributes.push_back(attr);
    }
    return list.items().empty() || living_nbt::same(list, write_attributes(e));
}

const Tag* legacy_slot(const Tag& source, std::size_t i, bool chance) {
    if (i == 6) return source.find(chance ? "body_armor_drop_chance" : "body_armor_item");
    if (i == 7) return chance ? nullptr : source.find("SaddleItem");
    const std::string prefix = i < 2 ? "Hand" : "Armor";
    const auto* list = source.find(prefix + (chance ? "DropChances" : "Items"));
    const auto index = i < 2 ? i : i - 2;
    return list && list->items().size() > index ? &list->items()[index] : nullptr;
}
} // namespace

bool load_gear(const Tag& source, Entity& e, int protocol, const Stacks& items) {
    auto& p = e.mob().edit_equipped().profile;
    const auto* gear = source.find("equipment");
    const auto* chances = source.find("drop_chances");
    if (const auto* flag = source.find("Saddle")) {
        if (e.kind != EntityKind::strider || protocol != 769 || flag->type() != TagType::byte_ ||
            (flag->integer() != 0 && flag->integer() != 1)) return false;
        if (flag->integer()) p.at(GearSlot::saddle) = {gameplay::items::saddle, 1};
    }
    if (protocol == 769) {
        if (e.kind == EntityKind::strider && source.find("SaddleItem")) return false;
        if (gear || chances) return false;
        for (auto prefix : {"Hand", "Armor"}) {
            const std::size_t count = prefix[0] == 'H' ? 2 : 4;
            for (auto suffix : {"Items", "DropChances"}) {
                const auto* list = source.find(std::string(prefix) + suffix);
                if (list && (list->type() != TagType::list || list->items().size() != count ||
                             list->element() != (suffix[0] == 'I' ? TagType::compound : TagType::float_))) return false;
            }
        }
    } else {
        for (const auto* group : {gear, chances}) if (group) {
            if (group->type() != TagType::compound || group->keys().size() > gear_size) return false;
            for (const auto& name : group->keys())
                if (std::ranges::find(gear_names, name) == gear_names.end()) return false;
        }
    }
    for (std::size_t i = 0; i < gear_size; ++i) {
        const auto* item = protocol == 769 ? legacy_slot(source, i, false) : gear ? gear->find(gear_names[i]) : nullptr;
        const auto* drop = protocol == 769 ? legacy_slot(source, i, true) : chances ? chances->find(gear_names[i]) : nullptr;
        if (item) {
            if (item->type() != TagType::compound) return false;
            if (!item->keys().empty()) {
                auto parsed = items.load(*item);
                if (!parsed || parsed->empty()) return false;
                p.gear[i] = std::move(*parsed);
            } else if (protocol != 769 || i > 5) return false;
        }
        if (drop && drop->type() != TagType::float_) return false;
        p.drop[i] = drop ? static_cast<float>(drop->real()) :
                    protocol == 772 && !p.gear[i].empty() && e.kind != EntityKind::armor_stand ? .085f : 0.f;
    }
    if (const auto* list = source.find("attributes"); list && !read_attributes(*list, e)) return false;
    return true;
}

bool save_gear(Tag& out, const Entity& e, int protocol, const ItemWriter& save) {
    const auto& p = e.mob().equipped().profile;
    const bool stand = e.kind == EntityKind::armor_stand;
    auto gear = Tag::compound(), chances = Tag::compound();
    for (std::size_t i = 0; i < gear_size; ++i) {
        const auto& held = p.gear[i];
        const float drop = p.drop[i];
        if (protocol == 769 && e.kind == EntityKind::strider && i == std::to_underlying(GearSlot::saddle)) {
            if (drop != 0.f || (!held.empty() && held != ItemStack{gameplay::items::saddle, 1})) return false;
            out.set("Saddle", Tag::boolean(!held.empty()));
            continue;
        }
        auto slot = Tag::compound();
        if (!held.empty()) {
            auto item = save(held);
            if (!item) return false;
            slot = std::move(*item);
        }
        if (protocol == 772) {
            if (!held.empty()) gear.set(std::string(gear_names[i]), std::move(slot));
            if (!stand && drop != (held.empty() ? 0.f : .085f))
                chances.set(std::string(gear_names[i]), Tag::float_(drop));
        } else if (i < 6) {
            if (i == 0 || i == 2) {
                gear = Tag::list(TagType::compound);
                chances = Tag::list(TagType::float_);
            }
            gear.push(std::move(slot));
            chances.push(Tag::float_(drop));
            if (i == 1 || i == 5) {
                const std::string prefix = i == 1 ? "Hand" : "Armor";
                out.set(prefix + "Items", std::move(gear));
                if (!stand) out.set(prefix + "DropChances", std::move(chances));
            }
        } else if (!held.empty()) {
            out.set(i == 6 ? "body_armor_item" : "SaddleItem", std::move(slot));
            if (i == 6) out.set("body_armor_drop_chance", Tag::float_(drop));
            else if (drop != 0.f) return false;
        } else if (drop != 0.f) return false;
    }
    if (protocol == 772) {
        if (!gear.keys().empty()) out.set("equipment", std::move(gear));
        if (!chances.keys().empty()) out.set("drop_chances", std::move(chances));
    }
    out.set("attributes", write_attributes(e));
    return true;
}

} // namespace circuit::server::anvil::equipped
