// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/entity_host.hpp>
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay {

// Standalone columns have no world header. Check their local identity and
// source constraints here, then verify uniqueness and ownership on assembly.
bool valid_portal_item(const Entity& e, contracts::DimensionId level) {
    if (!e.id.value || e.uuid == entity::Uuid{}) return false;
    if (!e.has_item_portal_state()) return true;
    return !entity_payload_fault(e) && e.item().portal.accepts(level);
}

bool valid_gravity_item(const Entity& e) {
    return e.id.value && e.uuid != entity::Uuid{} &&
        (!e.gravity_free_item() || (valid_velocity(e.velocity) && !entity_payload_fault(e)));
}

bool moving_record(const Entity& e) {
    return e.id.value && e.uuid != entity::Uuid{} && contracts::within_border(e.position) &&
           valid_velocity(e.velocity) && e.own_random >> 48 == 0 &&
           (e.seeded || e.own_random == 0) && !entity_payload_fault(e);
}

namespace {
std::optional<std::string_view> kind_fault(const Entity& e, const HostScope& at, bool& needs_column) {
    const auto& shape = at.bundle.shape(at.level);
    if (!e.supports_cart(at.bundle)) return "invalid minecart release";
    if (!e.supports_animal_name(at.bundle))
        return "invalid animal name or release";
    if (!e.supports_animal_traits(at.bundle)) return "invalid animal traits release";
    if (!e.supports_animal_effect_profile(at.bundle)) return "invalid animal effect profile release";
    if (!e.supports_leash(at.bundle, shape)) return "invalid leash anchor or release";
    if (!e.supports_animal_attacker(at.bundle)) return "invalid animal attacker release";
    if (!e.supports_ominous_item(at.bundle)) return "invalid ominous item history";
    if (!e.supports_hanging(at.bundle)) return "invalid hanging entity history";
    if (!e.supports_exhibit(at.bundle)) return "invalid exhibit history";
    if (!e.supports_eye(at.bundle)) return "invalid eye history";
    if (e.kind == EntityKind::endermite || e.kind == EntityKind::creeper ||
        e.kind == EntityKind::fishing_bobber ||
        e.kind == EntityKind::area_effect_cloud ||
        e.kind == EntityKind::evoker_fangs || e.hanging() || e.exhibition() || e.kind == EntityKind::eye_of_ender ||
        e.kind == EntityKind::ominous_item_spawner ||
        e.undead_family() || e.fish_family() || e.spider_family() || e.uses_mob_payload()) {
        if (!e.supports_splash(at.bundle) || !e.supports_breeze(at.bundle) || !e.supports_equipped(at.bundle) ||
            !e.supports_hut_resident(at.bundle) ||
            !e.supports_village(at.bundle) ||
            !e.supports_fire_mob(at.bundle) || !e.supports_enderman(at.bundle) || !e.supports_endermite(at.bundle) || !e.supports_zombie(at.bundle) ||
            !e.supports_skeleton(at.bundle) || !e.supports_fish(at.bundle) ||
            !e.seeded || !moving_record(e) ||
            e.position.y < shape.min_y - 131072.0 || e.position.y >= shape.min_y + shape.height + 4096.0 ||
            e.last_tick > at.now || (e.returns && e.returns <= at.now)) {
            if (e.kind == EntityKind::fishing_bobber) return "invalid fishing history";
            if (e.kind == EntityKind::area_effect_cloud) return "invalid cloud history";
            if (e.kind == EntityKind::creeper) return "invalid creeper history";
            if (e.uses_mob_payload()) return "invalid ground mob history";
            if (e.spider_family()) return "invalid spider history";
            if (e.fish_family()) return "invalid fish history";
            if (e.skeleton_family()) return "invalid skeleton history";
            return e.zombie_family() ? "invalid zombie history" : "invalid endermite history";
        }
        needs_column = true;
        return {};
    }
    if (e.directional_projectile()) {
        if (!e.seeded || !moving_record(e) || !e.supports_fireball(at.bundle) ||
            e.position.y < shape.min_y - 131072.0 || e.position.y >= shape.min_y + shape.height + 4096.0 ||
            e.last_tick > at.now || (e.returns && e.returns <= at.now))
            return "invalid fireball history";
        needs_column = true;
        return {};
    }
    if (e.kind == EntityKind::ender_dragon) {
        if (!e.seeded || !moving_record(e) || !e.dragon().valid() ||
            e.position.y < shape.min_y - 131072.0 || e.position.y >= shape.min_y + shape.height + 4096.0 ||
            e.last_tick > at.now || (e.returns && e.returns <= at.now))
            return "invalid dragon history";
        needs_column = true;
        return {};
    }
    if (e.kind == EntityKind::end_crystal) {
        if (!e.seeded || !moving_record(e) || !e.crystal().valid() ||
            e.position.y < shape.min_y - 131072.0 || e.position.y >= shape.min_y + shape.height + 4096.0 ||
            e.last_tick > at.now || (e.returns && e.returns <= at.now))
            return "invalid End crystal history";
        needs_column = true;
        return {};
    }
    if (e.kind == EntityKind::lightning_bolt) {
        if (!e.seeded || !moving_record(e) || e.velocity != contracts::Vec3{} ||
            e.position.y < shape.min_y - 131072.0 || e.position.y >= shape.min_y + shape.height + 4096.0 ||
            e.last_tick > at.now || (e.returns && e.returns <= at.now) ||
            (e.tick_count && e.lightning().life == 2))
            return "invalid lightning history";
        return {};
    }
    if (e.kind == EntityKind::egg || e.kind == EntityKind::experience_bottle ||
        e.kind == EntityKind::ender_pearl || e.kind == EntityKind::splash ||
        e.kind == EntityKind::firework_rocket || e.kind == EntityKind::trident) {
        if (!e.seeded || !e.supports_egg(at.bundle) || !e.supports_bottle(at.bundle) ||
            !e.supports_pearl(at.bundle) || !e.supports_splash(at.bundle) || !e.supports_rocket(at.bundle) ||
            !e.supports_trident(at.bundle) || !moving_record(e) ||
            e.position.y < shape.min_y - 131072.0 ||
            e.position.y >= shape.min_y + shape.height + 4096.0 + e.rocket_ascent() ||
            e.last_tick > at.now || (e.returns && e.returns <= at.now))
            return "invalid player projectile history";
        return {};
    }
    if (!e.supports_locator(at.bundle)) return "invalid entity locator";
    if (!e.supports_animal_variant(at.bundle)) return "invalid farm animal variant";
    const bool thrown = e.kind == EntityKind::snowball && e.snowball().thrown;
    if (thrown || (e.kind == EntityKind::arrow && e.arrow().shot)) {
        if (!e.supports_snowball(at.bundle)) return "invalid snowball history";
        if (!e.supports_crossbow(at.bundle, at.next_id)) return "invalid crossbow history";
        const auto& patch = thrown ? e.snowball().thrown->projectile.components :
                                     e.arrow().shot->projectile.components;
        if ((!patch.empty() && patch.protocol() != at.bundle.protocol) ||
            at.bundle.rules->id != contracts::portal_rules || !moving_record(e) ||
            e.position.y < shape.min_y - 131072.0 || e.position.y >= shape.min_y + shape.height + 4096.0 ||
            e.last_tick > at.now || (e.returns && e.returns <= at.now))
            return thrown ? "invalid player snowball history" : "invalid player arrow history";
        return {};
    }
    const bool hosted = animal_species(e.kind) || e.command_summoned_item() || e.has_item_portal_state() || e.item_owner() || e.item_thrower();
    if (!hosted && !e.gravity_free_item()) return {};
    if (e.item_thrower() && at.bundle.rules->id != contracts::portal_rules)
        return "item thrower requires v15";
    if (e.item_owner() && at.bundle.rules->id != contracts::portal_rules)
        return "item recipient requires v15";
    if (e.gravity_free_item() && !valid_velocity(e.velocity))
        return "invalid item gravity state";
    if (e.kind == EntityKind::sheep && e.animal().wool_color && at.bundle.rules->id != contracts::portal_rules)
        return "a colored sheep requires v15";
    if (e.kind == EntityKind::sheep && e.animal().sheared && at.bundle.rules->id != contracts::portal_rules)
        return "a sheared sheep requires v15";
    if (e.pushed_animal() && at.bundle.rules->id != contracts::portal_rules)
        return "a pushed animal requires v15";
    if ((e.has_breeding_activity() || e.kind == EntityKind::pig) &&
        (at.bundle.rules->id != contracts::portal_rules ||
         !breeding_host(e.kind, e.animal().activity.origin, at.level)))
        return "breeding animal outside supported history";
    if (e.has_breeding_activity() && e.animal().activity.walking() && shape.min_y != walking_floor(at.level))
        return "unsupported walking cow floor";
    if (e.has_item_portal_state() && e.item().portal.needs_nether(at.level) && at.bundle.rules->id != contracts::portal_rules)
        return "Nether item requires a matching rule set";
    if (e.has_item_portal_state() && e.item().portal.returning && at.bundle.rules->id != contracts::portal_rules)
        return "item return requires a matching rule set";
    if (e.has_item_portal_state() && !valid_portal_item(e, at.level))
        return "invalid item portal state";
    if (!e.supports_item_origin(at.bundle))
        return e.gravity_free_item() ? "unsupported item gravity" : "command item on another release";
    if (const auto fault = entity_payload_fault(e)) return *fault;
    if (!contracts::within_border(e.position) ||
        (e.kind == EntityKind::item
            ? e.position.y < shape.min_y - 131072.0 || e.position.y >= shape.min_y + shape.height + 4096.0
            : !valid_animal_height(e, at.bundle, shape)))
        return "invalid hosted entity position";
    if (e.last_tick > at.now || (e.returns && e.returns <= at.now))
        return "invalid hosted entity tick";
    if (hosted) needs_column = true;
    return {};
}
} // namespace

namespace {
bool valid_inventory(const PlayerInventory& p) {
    const auto stack = [](const contracts::ItemStack& item) {
        if (!item.item) return !item.count && !item.damage && item.components.empty();
        return items::valid(item.item) && item.count && item.count <= items::most_held(item) && items::valid_damage(item);
    };
    const auto slots = [&](const auto& list) { return std::ranges::all_of(list, stack); };
    return stack(p.cursor) && slots(p.slots) && slots(p.table) && slots(p.cutter) && slots(p.smith) &&
           slots(p.grind) && slots(p.loom) && slots(p.anvil) && slots(p.enchant) &&
           slots(p.ender) && slots(p.cartography) && slots(p.beacon) &&
           p.table_recipe >= -1 && p.cutter_recipe >= -1 && p.loom_pattern >= -1 &&
           p.xp_level >= 0 && p.xp_total >= 0 && p.xp_progress >= 0 && p.xp_progress <= 1 &&
           p.anvil_name.size() <= 4 * contracts::max_item_name && p.anvil_cost >= 0 &&
           std::ranges::all_of(p.enchant_costs, [](auto n) { return n >= 0; }) &&
           std::ranges::all_of(p.enchant_clues, [](auto n) { return n >= -1; }) &&
           std::ranges::all_of(p.enchant_clue_levels, [](auto n) { return n >= -1; }) &&
           p.drag_stage <= 1 && p.drag_type <= 2 && p.drag_slots.size() <= 256 &&
           std::ranges::all_of(p.drag_slots, [](auto slot) { return slot >= 0 && slot < 256; });
}
} // namespace

std::optional<std::string_view> restored_player_fault(const PlayerInventory& p, const contracts::VersionBundle& bundle) {
    const bool extended = bundle.rules->id == contracts::portal_rules;
    const bool known = p.player != contracts::PlayerKey{};
    if (!p.valid_merchant(bundle)) return "invalid merchant session";
    if (!p.statistics.empty() && (!extended || !known)) return "incompatible player statistics";
    if (!p.profile.empty() && (!extended || !p.valid_profile())) return "incompatible player profile";
    if (!p.knowledge.empty() && (!extended || !known)) return "incompatible player knowledge";
    if (!p.valid_extra_equipment(bundle) || !valid_inventory(p)) return "player inventory";
    return {};
}

std::optional<std::string_view> player_fault(const PlayerInventory& p, const contracts::VersionBundle& bundle) {
    if (const auto fault = restored_player_fault(p, bundle)) return fault;
    if (!p.avatar) return {};
    const auto& a = *p.avatar;
    if (!a.footsteps.valid()) return "player footsteps";
    if (!a.locator.read().valid(true)) return "player locator";
    if (!contracts::finite(a.position)) return "player position";
    if (!living::valid(a)) return "player state";
    return {};
}

std::optional<std::string_view> saved_fault(const Entity& e, const HostScope& at, bool& needs_column) {
    if (const auto fault = kind_fault(e, at, needs_column)) return fault;
    // No file is written that no engine can start with.
    return opened_fault(e, at);
}

std::optional<std::string_view> opened_fault(const Entity& e, const HostScope& at) {
    const auto& shape = at.bundle.shape(at.level);
    const bool extended = at.bundle.rules->id == contracts::portal_rules;
    const auto floor = static_cast<double>(shape.min_y) - 131072;
    const auto ceiling = static_cast<double>(shape.min_y) + shape.height + 4096;
    const auto kind = static_cast<std::uint8_t>(e.kind);
    if (!kind || kind >= entity_kind_count) return "entity kind";
    if (!e.id.value || e.id.value >= at.next_id) return "entity id";
    if (e.returns && e.returns <= at.now) return "entity return";
    if (!contracts::within_border(e.position)) return "entity position";
    if (e.position.y < floor || e.position.y >= ceiling + e.rocket_ascent()) return "entity height";
    if (animal_species(e.kind) && (e.last_tick > at.now || !valid_animal_height(e, at.bundle, shape)))
        return "stationary animal tick or position";
    if (!valid_velocity(e.velocity) && !shoved_cart(e, at.bundle)) return "entity velocity";
    if (e.piston_tick > at.now || !contracts::finite(e.piston_push) ||
        std::max({std::abs(e.piston_push.x), std::abs(e.piston_push.y), std::abs(e.piston_push.z)}) > 0.51)
        return "entity piston push";
    if (!(e.fall_distance >= 0 && e.fall_distance <= ceiling - floor)) return "entity fall distance";
    if (const auto fault = entity_payload_fault(e)) return *fault;
    if (!e.supports_leash(at.bundle, shape)) return "unsupported leash";
    if (!e.supports_locator(at.bundle)) return "unsupported locator";
    if (!e.labels.values().empty() && !extended) return "command tags require v15";
    if (!e.aboard.read().seats.empty() && !extended) return "riders require v15";
    if (!e.supports_animal_variant(at.bundle) || !e.supports_animal_attacker(at.bundle) ||
        !e.supports_animal_effect_profile(at.bundle) || !e.supports_animal_traits(at.bundle) ||
        !e.supports_animal_name(at.bundle) ||
        !e.supports_egg(at.bundle) ||
        (e.kind == EntityKind::egg && (!e.seeded || e.last_tick > at.now)))
        return "invalid player egg";
    if (!e.supports_breeze(at.bundle) || !e.supports_equipped(at.bundle) ||
        !e.supports_hut_resident(at.bundle) ||
        !e.supports_fire_mob(at.bundle) || !e.supports_enderman(at.bundle) || !e.supports_endermite(at.bundle) ||
        (e.kind == EntityKind::endermite && (!e.seeded || e.last_tick > at.now)))
        return "invalid endermite";
    if (!e.supports_trident(at.bundle) ||
        (e.kind == EntityKind::trident && (!e.seeded || e.last_tick > at.now)))
        return "invalid trident";
    if (!e.supports_cart(at.bundle)) return "invalid minecart";
    if (!e.supports_ominous_item(at.bundle) || !e.supports_hanging(at.bundle) || !e.supports_exhibit(at.bundle) || !e.supports_eye(at.bundle) ||
        ((e.kind == EntityKind::ominous_item_spawner || e.kind == EntityKind::eye_of_ender || e.exhibition() || e.hanging() || e.kind == EntityKind::evoker_fangs) && (!e.seeded || e.last_tick > at.now)))
        return "invalid ominous item";
    if (!e.supports_fireball(at.bundle) ||
        (e.directional_projectile() && (!e.seeded || e.last_tick > at.now)))
        return "invalid fireball";
    if (!e.supports_rocket(at.bundle) ||
        (e.kind == EntityKind::firework_rocket && (!e.seeded || e.last_tick > at.now)))
        return "invalid firework rocket";
    if (e.kind == EntityKind::fishing_bobber &&
        (at.bundle.rules->id != contracts::portal_rules || !e.seeded || e.last_tick > at.now ||
         e.fishing().target.value >= at.next_id)) return "invalid fishing line";
    if (e.uses_mob_payload() && (!e.seeded || e.last_tick > at.now))
        return "invalid ground mob";
    if (e.spider_family() && (!e.seeded || e.last_tick > at.now))
        return "invalid spider";
    if (e.kind == EntityKind::creeper && (!e.seeded || e.last_tick > at.now))
        return "invalid creeper";
    if (!e.supports_fish(at.bundle) ||
        (e.fish_family() && (!e.seeded || e.last_tick > at.now)))
        return "invalid fish";
    if (!e.supports_zombie(at.bundle) || !e.supports_skeleton(at.bundle) ||
        (e.undead_family() && (!e.seeded || e.last_tick > at.now)))
        return "invalid zombie";
    if (!e.supports_pearl(at.bundle) ||
        (e.kind == EntityKind::ender_pearl && (!e.seeded || e.last_tick > at.now)))
        return "invalid player ender pearl";
    if (!e.supports_crossbow(at.bundle, at.next_id)) return "invalid crossbow shot";
    if (!e.supports_snowball(at.bundle)) return "invalid snowball";
    if (!e.supports_splash(at.bundle) ||
        (e.kind == EntityKind::splash && (!e.seeded || e.last_tick > at.now)))
        return "invalid player splash potion";
    if (!e.supports_bottle(at.bundle) ||
        (e.kind == EntityKind::experience_bottle && (!e.seeded || e.last_tick > at.now)))
        return "invalid player experience bottle";
    if (!e.supports_item_origin(at.bundle) ||
        (e.command_summoned_item() && e.last_tick > at.now))
        return "invalid command item";
    return {};
}
} // namespace circuit::gameplay
