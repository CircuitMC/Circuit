// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_undead.hpp"
#include "anvil_actor_body.hpp"
#include "anvil_tags.hpp"
#include "anvil_undead_gear.hpp"
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/attributes.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace circuit::server::anvil::undead {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using living_nbt::modifier;

std::optional<EntityKind> kind(std::string_view id) {
    using enum EntityKind;
    if (id == "minecraft:skeleton") return skeleton;
    if (id == "minecraft:wither_skeleton") return wither_skeleton;
    if (id == "minecraft:stray") return stray;
    if (id == "minecraft:bogged") return bogged;
    if (id == "minecraft:zombie") return zombie;
    if (id == "minecraft:husk") return husk;
    if (id == "minecraft:drowned") return drowned;
    if (id == "minecraft:zombified_piglin") return zombified_piglin;
    return {};
}

namespace {
enum Field : std::uint8_t { none, speed, follow, resistance, reinforcements, attack, armor, toughness };
constexpr std::array<std::string_view, 8> names{
    "", "minecraft:movement_speed", "minecraft:follow_range", "minecraft:knockback_resistance",
    "minecraft:spawn_reinforcements", "minecraft:attack_damage", "minecraft:armor", "minecraft:armor_toughness"
};

// Living entities materialize attributes on demand. Keep the order supplied
// by the region, even when a different server instance would enumerate a
// newly created set differently.
Tag attributes(const Entity& e, int protocol) {
    const auto& mob = e.undead();
    const auto& gear = mob.loadout.get();
    const auto present = [&](Field id) { return std::ranges::contains(mob.attributes, id); };
    const bool archer = e.skeleton_family();
    std::array<std::optional<Tag>, names.size()> fields;
    const auto field = [&](Field id, double base) -> Tag& {
        auto& entry = fields[id].emplace(Tag::compound());
        entry.set("id", Tag::string(std::string(names[id])));
        entry.set("base", Tag::double_(base));
        return entry;
    };
    auto movement = Tag::list(TagType::end);
    auto strength = Tag::list(TagType::end);
    for (const auto& effect : e.animal_effects()) {
        using namespace gameplay::attributes;
        const auto boost = effect_modifier(effect.id, effect.levels.front().amplifier);
        if (!boost) continue;
        const auto& m = boost->modifier;
        if (boost->attribute == Attribute::movement_speed)
            modifier(movement, m.id, m.amount, "add_multiplied_total");
        if (boost->attribute == Attribute::attack_damage) modifier(strength, m.id, m.amount, "add_value");
    }
    if (present(speed) || !archer || e.tick_count || !movement.items().empty()) {
        auto& value = field(speed, archer ? .25 : static_cast<double>(.23f));
        if (!movement.items().empty()) value.set("modifiers", std::move(movement));
    }
    if (gear.follow_bonus || present(follow)) {
        auto& value = field(follow, archer ? 16. : 35.);
        if (gear.follow_bonus)
            modifier(value.set("modifiers", Tag::list(TagType::end)), "random_spawn_bonus",
                     *gear.follow_bonus, "add_multiplied_base");
    }
    if (gear.knockback_bonus || present(resistance)) {
        auto& value = field(resistance, 0.);
        if (gear.knockback_bonus)
            modifier(value.set("modifiers", Tag::list(TagType::end)), "random_spawn_bonus",
                     *gear.knockback_bonus, "add_value");
    }
    if (gear.reinforcements) field(reinforcements, *gear.reinforcements);
    if (present(attack) || !strength.items().empty() ||
        (e.tick_count && gameplay::equipment::weapon(gear.equipment[0].item))) {
        const double base = e.kind == EntityKind::wither_skeleton && gear.follow_bonus ? 4. :
                            e.kind == EntityKind::zombified_piglin ? 5. : archer ? 2. : 3.;
        auto& value = field(attack, base);
        if (!strength.items().empty()) value.set("modifiers", std::move(strength));
    }
    const bool protected_body = e.tick_count && std::any_of(gear.equipment.begin() + 2, gear.equipment.end(),
        [](const auto& stack) { return !stack.empty(); });
    if (present(armor) || protected_body) field(armor, archer ? 0. : 2.);
    if (present(toughness) || protected_body) field(toughness, 0.);
    auto values = Tag::list(TagType::end);
    const auto add = [&](std::uint8_t id) {
        if (id >= fields.size() || !fields[id]) return;
        values.push(std::move(*fields[id]));
        fields[id].reset();
    };
    for (const auto id : mob.attributes) add(id);
    for (const auto id : protocol == 769 ? std::array{speed, follow, resistance, reinforcements, attack, armor, toughness}
                                        : std::array{speed, reinforcements, attack, resistance, follow, armor, toughness})
        add(id);
    return values;
}

bool read_attributes(const Tag& source, Entity& e, int protocol, const Stacks& stacks) {
    auto& body = e.undead();
    gameplay::UndeadProfile gear;
    const auto values = source.find("attributes");
    if (!values || values->type() != TagType::list || values->items().size() > body.attributes.size()) return false;
    std::size_t at{};
    for (const auto& entry : values->items()) {
        const auto key = entry.find("id"), base = entry.find("base");
        if (!key || !base || base->type() != TagType::double_ || !std::isfinite(base->real())) return false;
        const auto it = std::ranges::find(names, key->text());
        if (it == names.end() || it == names.begin()) return false;
        const auto id = static_cast<std::uint8_t>(it - names.begin());
        if (std::ranges::contains(body.attributes, id)) return false;
        body.attributes[at++] = id;
        if (id == reinforcements) {
            if (e.skeleton_family()) return false;
            gear.reinforcements = base->real();
        }
        const auto mods = entry.find("modifiers");
        if (!mods || (id != resistance && id != follow)) continue;
        if (mods->type() != TagType::list || mods->items().size() != 1) return false;
        const auto amount = mods->items().front().find("amount");
        if (!amount || amount->type() != TagType::double_ || !std::isfinite(amount->real())) return false;
        if (id == follow) gear.follow_bonus = amount->real();
        else gear.knockback_bonus = amount->real();
    }
    return living_nbt::gear_fields(source, gear, protocol, stacks) && body.loadout.set(std::move(gear));
}

bool compatible(const Entity& e, const VersionBundle& bundle, DimensionId level) {
    return e.undead_family() && !e.village_family() && e.matches_kind() && e.supports_zombie(bundle) &&
           e.supports_skeleton(bundle) && e.supports_animal_attacker(bundle) && e.supports_animal_name(bundle) &&
           e.id.value && e.seeded && e.uuid != entity::Uuid{} && !e.returns && !gameplay::entity_payload_fault(e) &&
           within_border(e.position) && gameplay::entity_level(bundle, bundle.shape(level), e.position.y) &&
           std::in_range<std::int16_t>(e.air) && !e.contact.present() && e.frozen_ticks >= 0 &&
           e.fall_distance <= 131072. + bundle.shape(level).height + 4096. &&
           (bundle.protocol != 769 || e.fall_distance == static_cast<float>(e.fall_distance)) &&
           std::abs(e.undead().yaw) < 360.f && (!e.undead().player_credit || e.animal_attacker().player) &&
           (e.kind != EntityKind::zombified_piglin || !e.piglin().pending);
}
} // namespace

// A custom maximum can coexist with an ordinary body, wounds and gear.
// Keep the latter even if the native twenty-point body cannot keep the
// former. The caller checks the entire result again before using it.
std::optional<Tag> repair_zombie(const Tag& source, int protocol, std::vector<std::string>& losses) {
    const auto* fields = source.find("attributes");
    if (!fields || fields->type() != TagType::list || fields->element() != TagType::compound ||
        fields->items().size() > names.size() || source.keys().size() > 64) return {};
    auto out = Tag::compound();
    for (std::size_t i = 0; i < source.keys().size(); ++i) {
        const auto& key = source.keys()[i];
        if (key == "DeathLootTable" || key == "DeathLootTableSeed" || key == "HasVisualFire")
            losses.push_back("field " + key);
        else out.set(key, source.items()[i]);
    }

    // The recorded summoned zombie has active effects without their
    // modifiers. Circuit always applies those modifiers. Use exactly the
    // same values as an export and report each binding that changes.
    Entity body{EntityKind::zombie};
    if (const auto* active = source.find("active_effects")) {
        if (active->type() != TagType::list || active->element() != TagType::compound ||
            active->items().size() > gameplay::effects::count) return {};
        std::vector<gameplay::effects::Effect> effects;
        for (const auto& entry : active->items()) {
            auto effect = saved_effects::read_levels(entry);
            if (!effect || !living_nbt::same(entry, saved_effects::save_levels(*effect))) return {};
            effects.push_back(std::move(*effect));
        }
        std::ranges::sort(effects, {}, &gameplay::effects::Effect::id);
        if (!body.set_splash_effects(std::move(effects))) return {};
        auto& sorted = out.set("active_effects", Tag::list(TagType::compound));
        for (const auto& effect : body.animal_effects()) sorted.push(saved_effects::save_levels(effect));
    }
    const auto bound = attributes(body, protocol);
    auto& kept = out.set("attributes", Tag::list(TagType::end));
    bool maximum{}, damage{};
    for (auto entry : fields->items()) {
        const auto* key = entry.find("id");
        if (!key || key->type() != TagType::string) return {};
        if (key->text() == "minecraft:max_health") {
            if (maximum) return {};
            maximum = true;
            losses.emplace_back("attribute minecraft:max_health");
            continue;
        }
        if (key->text() == names[attack]) damage = true;
        if (!entry.find("modifiers"))
            for (const auto& field : bound.items())
                if (*key == *field.find("id") && field.find("modifiers")) {
                    losses.push_back("effect modifiers applied to " + key->text());
                    entry.set("modifiers", *field.find("modifiers"));
                    break;
                }
        kept.push(std::move(entry));
    }
    if (!damage)
        for (const auto& field : bound.items())
            if (field.find("id")->text() == names[attack]) {
                kept.push(field);
                losses.emplace_back("effect modifiers applied to minecraft:attack_damage");
            }
    const auto* hp = source.find("Health");
    if (maximum && hp && hp->type() == TagType::float_ && std::isfinite(hp->real()) && hp->real() > 20.) {
        out.set("Health", Tag::float_(20.f));
        losses.push_back(std::format("field Health ({} limited to 20)", hp->real()));
    }
    return out;
}

bool cold(const Entity& e) {
    const auto& body = e.undead();
    if (body.spawn_guard || body.head_yaw != body.yaw || body.activity != gameplay::HostileActivity{} ||
        e.animal_attacker().live_769 || (body.health && body.hurt_time) || e.ground_roam()) return true;
    if (e.skeleton_family()) {
        const auto& p = e.skeleton();
        return p.sight_ticks || p.shot_delay || p.draw || p.in_snow_time != -1;
    }
    if (e.kind == EntityKind::zombified_piglin) {
        const auto& p = e.piglin();
        return p.sound_delay || p.alert_delay || p.angry_speed;
    }
    return e.zombie().sight_ticks || e.zombie().throw_delay;
}

bool write(Tag& out, const Entity& e, const VersionBundle& bundle, DimensionId level, const Stacks& stacks) {
    if (!compatible(e, bundle, level)) return false;
    return project(out, e, bundle, [&](const ItemStack& stack) -> std::optional<Tag> {
        auto item = stacks.save(stack);
        if (!item || stacks.load(*item) != stack) return {};
        return item;
    }, true);
}

bool project(Tag& out, const Entity& e, const VersionBundle& bundle, const ItemWriter& save, bool region) {
    if (!e.undead_family() || e.village_family() || !e.matches_kind() || !e.supports_skeleton(bundle) ||
        !e.supports_zombie(bundle) || !std::in_range<std::int16_t>(e.air)) return false;
    const auto& body = e.undead();
    living_nbt::write_body(out, body, body, body.restored_hurt);
    out.set("CanPickUpLoot", Tag::boolean(body.can_pick_up_loot));
    out.set("Brain", Tag::compound()).set("memories", Tag::compound());
    write_entity_tags(out, e.projectile_tags());
    if (e.kind == EntityKind::skeleton) out.set("StrayConversionTime", Tag::int_(e.skeleton().conversion_time));
    if (e.kind == EntityKind::bogged) out.set("sheared", Tag::boolean(e.skeleton().sheared));
    if (e.zombie_family()) {
        const auto& z = e.zombie();
        out.set("IsBaby", Tag::boolean(z.baby));
        out.set("CanBreakDoors", Tag::boolean(z.can_break_doors));
        out.set("InWaterTime", Tag::int_(z.in_water_time));
        out.set("DrownedConversionTime", Tag::int_(z.conversion_time));
    }
    if (e.kind == EntityKind::zombified_piglin) {
        const auto& p = e.piglin();
        out.set("AngerTime", Tag::int_(p.anger_time));
        if (p.anger_time) out.set("AngryAt", livestock::cause(p.angry_at));
    }
    out.set("attributes", attributes(e, bundle.protocol));
    return living_nbt::write_gear(out, body.loadout.get(), bundle.protocol, save, region) && living_nbt::write_life(out, e);
}

std::optional<Entity> read(const Tag& source, EntityKind species, entity::Uuid uuid, EntityId id,
                           ChunkPos slot, const VersionBundle& bundle, DimensionId level,
                           const Stacks& stacks, std::string_view& reason) {
    reason = "invalid undead creature";
    if (source.type() != TagType::compound || source.keys().size() > 64 ||
        (!gameplay::ordinary_undead_tags(species) && species != EntityKind::zombified_piglin)) return {};
    auto actor = living_nbt::frame(source, species, uuid, id, slot, bundle, level);
    if (!actor) return {};
    const auto number = [&](std::string_view key) {
        const auto* value = source.find(key);
        return value ? static_cast<std::int32_t>(value->integer()) : 0;
    };
    auto& body = actor->undead();
    living_nbt::read_body(source, body, body, body.restored_hurt);
    body.can_pick_up_loot = number("CanPickUpLoot") != 0;
    if (const auto list = source.find("Tags")) {
        auto names = read_entity_tags(*list);
        if (!names || !actor->set_projectile_tags(std::move(*names))) return {};
    }
    if (species == EntityKind::skeleton) {
        auto& s = actor->skeleton();
        s.conversion_time = number("StrayConversionTime");
        if (s.conversion_time >= 0) s.in_snow_time = 140;
    }
    if (species == EntityKind::bogged) actor->skeleton().sheared = number("sheared") != 0;
    if (actor->zombie_family()) {
        auto& z = actor->zombie();
        z.baby = number("IsBaby") != 0;
        z.can_break_doors = number("CanBreakDoors") != 0;
        z.in_water_time = number("InWaterTime");
        z.conversion_time = number("DrownedConversionTime");
    }
    if (species == EntityKind::zombified_piglin) {
        auto& p = actor->piglin();
        p.anger_time = number("AngerTime");
        if (const auto owner = source.find("AngryAt")) {
            const auto key = livestock::read_cause(*owner);
            if (!key) return {};
            p.angry_at = *key;
        }
        if (!p.valid()) return {};
    }
    reason = "unsupported undead attributes, equipment or damage history";
    if (!read_attributes(source, *actor, bundle.protocol, stacks) || !living_nbt::read_life(source, *actor, bundle)) return {};
    auto expected = Tag::compound();
    reason = "unknown, missing or incompatible undead fields";
    if (!write(expected, *actor, bundle, level, stacks) ||
        !living_nbt::matches(source, std::move(expected), *actor, bundle)) return {};
    return actor;
}
} // namespace circuit::server::anvil::undead
