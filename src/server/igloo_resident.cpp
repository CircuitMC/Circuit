// SPDX-License-Identifier: AGPL-3.0-only
#include "igloo_resident.hpp"
#include "anvil_animals.hpp"
#include <circuit/gameplay/items.hpp>
#include <cmath>

namespace circuit::server {
namespace {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

const Tag* field(const Tag& t, std::string_view key, TagType type) {
    const auto* value = t.find(key);
    return value && value->type() == type ? value : nullptr;
}

bool flag(const Tag& tag, std::string_view name, bool& result) {
    const auto* value = field(tag, name, TagType::byte_);
    if (!value || (value->integer() != 0 && value->integer() != 1)) return false;
    result = value->integer() != 0;
    return true;
}

// Structure trades predate custom stack components and the demand fields.
// Only the two-item form can pass this reader. Full save records have a
// separate item codec and must never pass through this initialization path.
bool plain_stack(const Tag* input, ItemStack& stack) {
    if (!input || input->keys().size() != 2) return false;
    const auto* id = field(*input, "id", TagType::string);
    const auto* count = field(*input, "count", TagType::int_);
    if (!id || !count || count->integer() < 1 || count->integer() > max_stack_size) return false;
    const auto key = gameplay::items::by_name(id->text());
    if (!key) return false;
    stack = {*key, static_cast<std::uint8_t>(count->integer())};
    return stack.count <= gameplay::items::max_stack(stack);
}

bool offers(const Tag& body, VillageProfile& profile) {
    const auto* table = field(body, "Offers", TagType::compound);
    if (!table || table->keys().size() != 1) return false;
    const auto* recipes = field(*table, "Recipes", TagType::list);
    if (!recipes || recipes->element() != TagType::compound || recipes->items().empty() ||
        recipes->items().size() > 255) return false;
    for (const auto& row : recipes->items()) {
        auto& entry = profile.offers.emplace_back();
        const auto* limit = field(row, "maxUses", TagType::int_);
        const auto* used = field(row, "uses", TagType::int_);
        if (row.keys().size() != 5 || !limit || !used ||
            !plain_stack(field(row, "buy", TagType::compound), entry.buy) ||
            !plain_stack(field(row, "sell", TagType::compound), entry.sell) ||
            !flag(row, "rewardExp", entry.reward)) return false;
        entry.max_uses = static_cast<std::int32_t>(limit->integer());
        entry.uses = static_cast<std::int32_t>(used->integer());
        if (!entry.valid()) return false;
    }
    return true;
}

bool attributes(const Tag& body, Entity& actor, bool cellar) {
    const auto* list = field(body, "attributes", TagType::list);
    const bool infected = actor.kind == EntityKind::zombie_villager;
    if (!list) return false;
    if (!cellar) return list->items().empty();
    if (list->element() != TagType::compound || list->items().size() != (infected ? 8U : 6U)) return false;
    gameplay::UndeadProfile gear;
    std::size_t count = 0;
    auto& state = actor.edit_resident();
    for (const auto& attribute : list->items()) {
        const auto* key = field(attribute, "id", TagType::string);
        const auto* base = field(attribute, "base", TagType::double_);
        if (!key || !base || !std::isfinite(base->real())) return false;
        const auto& name = key->text();
        const auto* modifiers = field(attribute, "modifiers", TagType::list);
        if (modifiers) {
            if (modifiers->element() != TagType::compound || modifiers->items().size() != 1) return false;
            const auto& first = modifiers->items().front();
            const auto* id = field(first, "id", TagType::string);
            const auto* amount = field(first, "amount", TagType::double_);
            if (!id || id->text() != "minecraft:random_spawn_bonus" || !amount ||
                !std::isfinite(amount->real()) || count == state.attributes.size()) return false;
            if (name == "minecraft:follow_range" && base->real() == (infected ? 35. : 16.)) {
                gear.follow_bonus = amount->real();
                state.attributes[count++] = 2;
            } else if (infected && name == "minecraft:knockback_resistance" && base->real() == 0) {
                gear.knockback_bonus = amount->real();
                state.attributes[count++] = 3;
            } else return false;
        } else if (name == "minecraft:movement_speed" && base->real() == (infected ? .23f : .5f)) {
            if (count == state.attributes.size()) return false;
            state.speed_attribute = true;
            state.attributes[count++] = 1;
        } else if (infected && name == "minecraft:spawn_reinforcements") {
            if (count == state.attributes.size()) return false;
            gear.reinforcements = base->real();
            state.attributes[count++] = 4;
        } else if (!(name == "minecraft:max_health" && base->real() == 20.) &&
                   !(name == "minecraft:armor" && base->real() == (infected ? 2. : 0.)) &&
                   !(name == "minecraft:armor_toughness" && base->real() == 0.) &&
                   !(!infected && name == "minecraft:knockback_resistance" && base->real() == 0.) &&
                   !(infected && name == "minecraft:attack_damage" && base->real() == 3.)) return false;
    }
    if (!state.speed_attribute || !gear.follow_bonus) return false;
    if (infected)
        return gear.knockback_bonus && gear.reinforcements && actor.zombie().loadout.set(std::move(gear));
    actor.mob().follow_bonus = gear.follow_bonus;
    return true;
}

std::optional<Entity> resident(const Tag& body, Vec3 feet, float yaw,
                               gameplay::LevelRandom& random, const VersionBundle& bundle,
                               std::optional<VillagerType> site) {
    const bool cellar = !site;
    if (!bundle.rules || bundle.rules->id != portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772) || !within_border(feet) ||
        !bundle.world.contains_position_y(feet.y) || !(std::abs(yaw) < 360.f) ||
        body.type() != TagType::compound) return {};
    const auto* id = field(body, "id", TagType::string);
    const auto* facing = field(body, "Rotation", TagType::list);
    const auto* hp = field(body, "Health", TagType::float_);
    const auto* skin = field(body, "VillagerData", TagType::compound);
    const auto* fire = field(body, "Fire", TagType::short_);
    if (!id || !skin || !fire || fire->integer() < -1 || fire->integer() > 0 ||
        !hp || !(hp->real() > 0 && hp->real() <= 20.) ||
        !facing || facing->element() != TagType::float_ || facing->items().size() != 2 ||
        !(std::abs(facing->items().back().real()) <= 90.)) return {};
    const bool infected = id->text() == "minecraft:zombie_villager";
    if (!infected && id->text() != "minecraft:villager") return {};
    const auto* profession_key = field(*skin, "profession", TagType::string);
    const auto* type_key = field(*skin, "type", TagType::string);
    const auto* level = field(*skin, "level", TagType::int_);
    if (!profession_key || (!type_key && (cellar || skin->find("type"))) || !level ||
        level->integer() < 1 || level->integer() > (cellar ? 1 : 5)) return {};
    const auto job = profession(profession_key->text());
    const auto type = type_key ? villager_type(type_key->text()) : site;
    if (!job || !type || (cellar && *job != Profession::cleric)) return {};
    Entity actor{infected ? EntityKind::zombie_villager : EntityKind::villager};
    actor.position = feet;
    auto& state = actor.edit_resident();
    state.profile.data = {*type, *job, static_cast<std::uint8_t>(level->integer()), 0};
    state.cooled = bundle.protocol == 769 && fire->integer() < 0;
    bool pickup{}, persistent{}, left{}, immune{};
    if (!flag(body, "OnGround", actor.on_ground) ||
        !flag(body, "CanPickUpLoot", pickup) || !flag(body, "PersistenceRequired", persistent) ||
        !flag(body, "LeftHanded", left) || !flag(body, "Invulnerable", immune)) return {};
    bool no_ai{}, silent{}, weightless{}, glowing{};
    if ((body.find("NoAI") && !flag(body, "NoAI", no_ai)) ||
        (body.find("Silent") && !flag(body, "Silent", silent)) ||
        (body.find("NoGravity") && !flag(body, "NoGravity", weightless)) ||
        (body.find("Glowing") && !flag(body, "Glowing", glowing))) return {};
    const auto initialize = [&](auto& mob) {
        mob.persistent = persistent;
        mob.left_handed = left;
        mob.invulnerable = immune;
        mob.no_ai = no_ai;
        mob.silent = silent;
        mob.no_gravity = weightless;
        mob.glowing = glowing;
        mob.health = static_cast<float>(hp->real());
        mob.yaw = mob.head_yaw = yaw;
        mob.pitch = static_cast<float>(facing->items().back().real());
    };
    if (infected) {
        initialize(actor.zombie());
        actor.zombie().can_pick_up_loot = pickup;
        if (const auto* baby = body.find("IsBaby")) {
            if (baby->type() != TagType::byte_ || baby->integer()) return {};
        }
        if (const auto* timer = body.find("ConversionTime"))
            if (timer->type() != TagType::int_ || timer->integer() != -1) return {};
    } else {
        initialize(actor.mob());
        state.can_pick_up = pickup;
        const auto* age = field(body, "Age", TagType::int_);
        const auto* forced = field(body, "ForcedAge", TagType::int_);
        if (!age || !forced) return {};
        state.age = static_cast<std::int32_t>(age->integer());
        state.forced_age = static_cast<std::int32_t>(forced->integer());
    }
    if (const auto* xp = body.find("Xp")) {
        if (xp->type() != TagType::int_ || xp->integer() != 0) return {};
    }
    for (auto key : {"Inventory", "Gossips"}) {
        if (const auto* list = body.find(key)) {
            if (list->type() != TagType::list || !list->items().empty()) return {};
            if (std::string_view(key) == "Gossips") state.empty_gossips = infected;
        }
    }
    if (cellar && !infected) {
        if (!offers(body, state.profile)) return {};
    } else if (body.find("Offers")) return {};
    if (!attributes(body, actor, cellar) || !anvil::livestock::read_attacker(body, actor, bundle)) return {};
    auto stream = random;
    gameplay::LevelRandom draws{stream.next_long()};
    if (site) {
        // Settlement placement finalizes the resident. A cellar already
        // supplies its original attributes and profession explicitly.
        const bool modern = bundle.protocol == 772;
        const double first = draws.next_double();
        const double follow = (first - draws.next_double()) * .11485;
        state.speed_attribute = true;
        if (infected) {
            gameplay::UndeadProfile profile;
            profile.follow_bonus = follow;
            profile.knockback_bonus = draws.next_double() * .05;
            profile.reinforcements = draws.next_double() * .1;
            auto& z = actor.zombie();
            z.left_handed = draws.next_float() < .05f;
            z.baby = draws.next_float() < .05f;
            if (!z.loadout.set(std::move(profile))) return {};
            state.profile.data.type = *site;
            if (modern) state.profile.data.job = static_cast<Profession>(draws.next_int(std::size(professions)));
            if (modern) state.attributes = {1, 2, 4, 3};
            else state.attributes = {2, 4, 3, 1};
        } else {
            actor.mob().follow_bonus = follow;
            actor.mob().left_handed = draws.next_float() < .05f;
            if (modern) state.attributes = {1, 2};
            else state.attributes = {2, 1};
        }
    }
    if (!state.valid(infected) || gameplay::entity_payload_fault(actor)) return {};
    actor.seeded = true;
    actor.own_random = draws.state();
    random = stream;
    return actor;
}
} // namespace

std::optional<gameplay::Entity> igloo_resident(
    const protocol::nbt::Tag& body, contracts::Vec3 feet, float yaw, gameplay::LevelRandom& random,
    const contracts::VersionBundle& bundle) {
    return resident(body, feet, yaw, random, bundle, {});
}

std::optional<gameplay::Entity> village_resident(
    const protocol::nbt::Tag& body, contracts::Vec3 feet, float yaw, gameplay::LevelRandom& random,
    const contracts::VersionBundle& bundle, std::string_view variant) {
    const auto type = contracts::villager_type(variant);
    if (!type) return {};
    return resident(body, feet, yaw, random, bundle, type);
}
} // namespace circuit::server
