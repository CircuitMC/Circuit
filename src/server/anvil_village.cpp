// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_village.hpp"
#include "anvil_undead_gear.hpp"
#include "anvil_animals.hpp"
#include "anvil_effects.hpp"
#include "anvil_actor_body.hpp"
#include "anvil_tags.hpp"
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/attributes.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace circuit::server::anvil::village {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

namespace {
using living_nbt::gear_fields;
using living_nbt::modifier;
using living_nbt::write_gear;

Tag attributes(const Entity& e, int protocol) {
    using namespace gameplay::attributes;
    const bool infected = e.kind == EntityKind::zombie_villager;
    const auto& v = e.resident();
    const auto* gear = infected ? &e.zombie().loadout.get() : nullptr;
    const auto bonus = infected ? gear->follow_bonus : e.mob().follow_bonus;
    std::array<std::optional<Tag>, 6> fields;
    const auto field = [&](int index, std::string id, double base) -> Tag& {
        auto& entry = fields[index].emplace(Tag::compound());
        entry.set("id", Tag::string("minecraft:" + id));
        entry.set("base", Tag::double_(base));
        return entry;
    };
    auto speed = Tag::list(TagType::end), attack = Tag::list(TagType::end);
    for (const auto& effect : e.animal_effects()) {
        const auto mod = effect_modifier(effect.id, effect.levels.front().amplifier);
        if (!mod) continue;
        const auto& m = mod->modifier;
        if (mod->attribute == Attribute::movement_speed)
            modifier(speed, m.id, m.amount, "add_multiplied_total");
        if (infected && mod->attribute == Attribute::attack_damage)
            modifier(attack, m.id, m.amount, "add_value");
    }
    if (v.speed_attribute || !speed.items().empty()) {
        auto& movement = field(1, "movement_speed", infected ? static_cast<double>(.23f) : .5);
        if (!speed.items().empty()) movement.set("modifiers", std::move(speed));
    }
    if (bonus) {
        auto& mods = field(2, "follow_range", infected ? 35. : 16.).set("modifiers", Tag::list(TagType::end));
        modifier(mods, "random_spawn_bonus", *bonus, "add_multiplied_base");
    }
    if (gear && gear->knockback_bonus) {
        auto& mods = field(3, "knockback_resistance", 0.).set("modifiers", Tag::list(TagType::end));
        modifier(mods, "random_spawn_bonus", *gear->knockback_bonus, "add_value");
    }
    if (gear && gear->reinforcements) field(4, "spawn_reinforcements", *gear->reinforcements);
    if (infected && (v.attack_attribute || !attack.items().empty() || !gear->equipment[0].empty())) {
        auto& damage = field(5, "attack_damage", 3.);
        if (!attack.items().empty()) damage.set("modifiers", std::move(attack));
    }

    auto values = Tag::list(TagType::end);
    const auto position = v.attack_attribute ? v.attack_attribute : protocol == 772 ? 1 : 5;
    const auto add = [&](unsigned index) {
        if (!index || !fields[index]) return;
        if (fields[5] && static_cast<int>(values.items().size()) + 1 == position) {
            values.push(std::move(*fields[5]));
            fields[5].reset();
        }
        values.push(std::move(*fields[index]));
        fields[index].reset();
    };
    for (const auto id : v.attributes) add(id);
    for (int i : protocol == 769 ? std::array{1, 2, 4, 3} : std::array{2, 4, 3, 1}) add(i);
    if (fields[5]) values.push(std::move(*fields[5]));
    return values;
}

bool read_attributes(const Tag& source, Entity& e, int protocol, const Stacks& stacks) {
    const auto values = source.find("attributes");
    if (!values || values->type() != TagType::list || values->items().size() > 5) return false;
    auto& v = e.edit_resident();
    const bool infected = e.kind == EntityKind::zombie_villager;
    gameplay::UndeadProfile gear;
    std::size_t count{}, position{};
    for (const auto& entry : values->items()) {
        ++position;
        const auto key = entry.find("id"), base = entry.find("base");
        if (!key || !base || !std::isfinite(base->real())) return false;
        const auto& id = key->text();
        if (infected && id == "minecraft:attack_damage") {
            if (v.attack_attribute) return false;
            v.attack_attribute = static_cast<std::uint8_t>(position);
            continue;
        }
        if (count >= v.attributes.size()) return false;
        if (id == "minecraft:movement_speed") {
            v.attributes[count++] = 1;
            v.speed_attribute = true;
        } else if (infected && id == "minecraft:spawn_reinforcements") {
            v.attributes[count++] = 4;
            gear.reinforcements = base->real();
        } else {
            const auto mods = entry.find("modifiers");
            if (!mods || mods->items().size() != 1) return false;
            const auto amount = mods->items().front().find("amount");
            if (!amount || !std::isfinite(amount->real())) return false;
            if (id == "minecraft:follow_range") {
                v.attributes[count++] = 2;
                gear.follow_bonus = amount->real();
            } else if (infected && id == "minecraft:knockback_resistance") {
                v.attributes[count++] = 3;
                gear.knockback_bonus = amount->real();
            } else return false;
        }
    }
    if (infected) return gear_fields(source, gear, protocol, stacks) && e.zombie().loadout.set(std::move(gear));
    e.mob().follow_bonus = gear.follow_bonus;
    if (protocol == 769) {
        for (const auto* part : {"Hand", "Armor"}) {
            const auto list = source.find(std::string(part) + "DropChances");
            if (!list || (list->items().size() != (part[0] == 'H' ? 2U : 4U))) return false;
        }
    }
    return true;
}

bool compatible(const Entity& e, const VersionBundle& bundle, DimensionId level) {
    if (!e.village_family() || !e.matches_kind() || !e.supports_village(bundle) || !e.supports_zombie(bundle) ||
        !e.supports_animal_attacker(bundle) || !e.supports_animal_name(bundle) ||
        !e.id.value || !e.seeded || e.uuid == entity::Uuid{} || e.returns ||
        gameplay::entity_payload_fault(e) || !within_border(e.position) || !gameplay::entity_level(bundle, bundle.shape(level), e.position.y) ||
        !std::in_range<std::int16_t>(e.air) || e.contact.present() || e.frozen_ticks < 0 ||
        e.fall_distance > 131072. + bundle.shape(level).height + 4096. ||
        (bundle.protocol == 769 && e.fall_distance != static_cast<float>(e.fall_distance))) return false;
    const auto valid = [&](const auto& mob) {
        return std::abs(mob.yaw) < 360.f && (!mob.player_credit || e.animal_attacker().player);
    };
    return e.kind == EntityKind::villager ? valid(e.mob()) : valid(e.zombie());
}

} // namespace

std::optional<EntityKind> kind(std::string_view id) {
    if (id == "minecraft:villager") return EntityKind::villager;
    if (id == "minecraft:zombie_villager") return EntityKind::zombie_villager;
    return {};
}

Tag natural_attributes(const Entity& e, int protocol) { return attributes(e, protocol); }

bool cold(const Entity& e) {
    const auto& v = e.resident();
    const auto live = [](const auto& m) {
        return m.head_yaw != m.yaw || m.activity != gameplay::HostileActivity{};
    };
    return v.stock_day || v.panic || v.breeding || v.assignment || v.promotion || v.refusal ||
           v.skipped_jobs || v.gift_delay || !v.doors.empty() || v.released_work || v.returning_home ||
           (e.kind == EntityKind::villager ? live(e.mob()) : live(e.zombie()));
}

bool write(Tag& out, const Entity& e, const VersionBundle& bundle, DimensionId level, const Stacks& stacks) {
    if (!compatible(e, bundle, level)) return false;
    const auto& resident = e.resident();
    if (resident.sleeping && (!resident.home || resident.home->dimension != level)) return false;
    return project(out, e, bundle, [&](const ItemStack& stack) -> std::optional<Tag> {
        auto item = stacks.save(stack);
        if (!item || stacks.load(*item) != stack) return {};
        return item;
    }, true);
}

bool project(Tag& out, const Entity& e, const VersionBundle& bundle, const ItemWriter& save, bool region) {
    if (!save || !e.village_family() || !e.matches_kind() || !e.supports_village(bundle) ||
        !e.supports_zombie(bundle) || !std::in_range<std::int16_t>(e.air) ||
        !write_profile(out, e, save)) return false;
    const auto& v = e.resident();
    if (e.kind == EntityKind::villager) {
        living_nbt::write_body(out, e.mob(), v, v.restored_hurt);
        if (v.sleeping) {
            const auto [x, y, z] = v.home->position;
            if (bundle.protocol == 772) out.set("sleeping_pos", Tag::int_array({x, y, z}));
            else {
                out.set("SleepingX", Tag::int_(x));
                out.set("SleepingY", Tag::int_(y));
                out.set("SleepingZ", Tag::int_(z));
            }
        }
        out.set("CanPickUpLoot", Tag::boolean(v.can_pick_up));
        write_entity_tags(out, e.mob().tags);
        if (bundle.protocol == 769) {
            living_nbt::empty_slots(out, "Hand", 2, 0.f);
            living_nbt::empty_slots(out, "Armor", 4, 0.f);
        }
    } else {
        const auto& z = e.zombie();
        living_nbt::write_body(out, z, v, z.restored_hurt);
        out.set("CanPickUpLoot", Tag::boolean(z.can_pick_up_loot));
        write_entity_tags(out, e.projectile_tags());
        if (!write_gear(out, z.loadout.get(), bundle.protocol, save, region)) return false;
    }
    out.set("attributes", attributes(e, bundle.protocol));
    return living_nbt::write_life(out, e);
}

std::optional<Entity> read(const Tag& source, EntityKind species, entity::Uuid uuid, EntityId id,
                           ChunkPos slot, const VersionBundle& bundle, DimensionId level,
                           const Stacks& stacks, std::string_view& reason) {
    reason = "invalid village resident";
    if (source.type() != TagType::compound || source.keys().size() > 64 ||
        (species != EntityKind::villager && species != EntityKind::zombie_villager)) return {};
    auto actor = living_nbt::frame(source, species, uuid, id, slot, bundle, level);
    if (!actor || !read_profile(source, *actor, stacks)) return {};
    auto& v = actor->edit_resident();
    const auto pickup = source.find("CanPickUpLoot");
    if (!pickup) return {};
    if (species == EntityKind::villager) {
        living_nbt::read_body(source, actor->mob(), v, v.restored_hurt);
        v.can_pick_up = pickup->integer();
    } else {
        auto& z = actor->zombie();
        living_nbt::read_body(source, z, v, z.restored_hurt);
        z.can_pick_up_loot = pickup->integer();
    }
    if (const auto list = source.find("Tags")) {
        auto names = read_entity_tags(*list);
        if (!names) return {};
        if (species == EntityKind::villager) actor->mob().tags = std::move(*names);
        else if (!actor->set_projectile_tags(std::move(*names))) return {};
    }
    reason = "unsupported village attributes or equipment";
    if (!read_attributes(source, *actor, bundle.protocol, stacks)) return {};
    if (!living_nbt::read_life(source, *actor, bundle)) return {};
    auto expected = Tag::compound();
    reason = "unknown, missing or incompatible village fields";
    if (!write(expected, *actor, bundle, level, stacks) ||
        !living_nbt::matches(source, std::move(expected), *actor, bundle)) return {};
    return actor;
}
} // namespace circuit::server::anvil::village
