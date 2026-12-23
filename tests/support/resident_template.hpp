// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <string>

namespace circuit::test::resident_sample {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

inline Tag body(bool patient, bool cellar) {
    auto actor = Tag::compound();
    actor.set("id", Tag::string(patient ? "minecraft:zombie_villager" : "minecraft:villager"));
    actor.set("Health", Tag::float_(20.f));
    actor.set("Fire", Tag::short_(-1));
    actor.set("HurtByTimestamp", Tag::int_(0));
    actor.set("OnGround", Tag::boolean(true));
    actor.set("CanPickUpLoot", Tag::boolean(!patient));
    actor.set("PersistenceRequired", Tag::boolean(patient));
    actor.set("LeftHanded", Tag::boolean(false));
    actor.set("Invulnerable", Tag::boolean(false));
    actor.set("NoAI", Tag::boolean(true));
    auto& view = actor.set("Rotation", Tag::list(TagType::float_));
    view.push(Tag::float_(90.f));
    view.push(Tag::float_(0.f));
    auto& data = actor.set("VillagerData", Tag::compound());
    data.set("profession", Tag::string("minecraft:cleric"));
    data.set("level", Tag::int_(1));
    if (cellar) data.set("type", Tag::string("minecraft:snow"));
    if (patient) actor.set("ConversionTime", Tag::int_(-1));
    else {
        actor.set("Age", Tag::int_(0));
        actor.set("ForcedAge", Tag::int_(0));
    }
    auto& attrs = actor.set("attributes", Tag::list(TagType::compound));
    if (!cellar) return actor;
    const auto base = [&](std::string name, double value, bool bonus = false) {
        auto& field = attrs.push(Tag::compound());
        field.set("id", Tag::string("minecraft:" + name));
        field.set("base", Tag::double_(value));
        if (bonus) {
            auto& mod = field.set("modifiers", Tag::list(TagType::compound)).push(Tag::compound());
            mod.set("id", Tag::string("minecraft:random_spawn_bonus"));
            mod.set("amount", Tag::double_(.015625));
        }
    };
    base("movement_speed", patient ? .23f : .5f);
    base("follow_range", patient ? 35. : 16., true);
    base("max_health", 20.);
    base("armor", patient ? 2. : 0.);
    base("armor_toughness", 0.);
    base("knockback_resistance", 0., patient);
    if (patient) {
        base("spawn_reinforcements", .03125);
        base("attack_damage", 3.);
    } else {
        auto& row = actor.set("Offers", Tag::compound()).set("Recipes", Tag::list(TagType::compound)).push(Tag::compound());
        row.set("uses", Tag::int_(0));
        row.set("maxUses", Tag::int_(8));
        row.set("rewardExp", Tag::boolean(true));
        auto& payment = row.set("buy", Tag::compound());
        payment.set("id", Tag::string("minecraft:emerald"));
        payment.set("count", Tag::int_(2));
        auto& goods = row.set("sell", Tag::compound());
        goods.set("id", Tag::string("minecraft:redstone"));
        goods.set("count", Tag::int_(4));
    }
    return actor;
}

inline Tag entry(Tag actor, int x, int z) {
    auto record = Tag::compound();
    auto& pos = record.set("pos", Tag::list(TagType::double_));
    for (const double value : {x + .5, 1., z + .5}) pos.push(Tag::double_(value));
    auto& anchor = record.set("blockPos", Tag::list(TagType::int_));
    for (const auto value : {x, 1, z}) anchor.push(Tag::int_(value));
    record.set("nbt", std::move(actor));
    return record;
}

inline Tag entry(bool patient, bool cellar, int x, int z) { return entry(body(patient, cellar), x, z); }
} // namespace circuit::test::resident_sample
