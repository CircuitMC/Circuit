// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_equipped.hpp"
#include "anvil_actor_body.hpp"
#include "anvil_tags.hpp"
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/ground_mob.hpp>

namespace circuit::server::anvil::equipped {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using protocol::nbt::TagType;

std::optional<EntityKind> kind(std::string_view id) {
    for (const auto& p : gameplay::ground_mobs)
        if (gameplay::equipped_kind(p.kind) && p.type == id) return p.kind;
    return {};
}

bool cold(const Entity& e) {
    const auto& m = e.mob();
    const auto& a = m.equipped();
    return a.aim.read() != gameplay::AimState{} || a.flight_goal || a.flight_delay || a.descending || m.head_yaw != m.yaw || m.activity.target != PlayerKey{} || m.victim != entity::Uuid{} ||
           m.hurt_time || m.spawn_guard || a.hit_window || a.boost || a.shivering || a.mate.value || a.graze || a.rear || a.mouth ||
           a.celebration || a.flee || a.dancing || a.charge || a.charging || a.jump || a.dash || a.saddled_jump
           || a.casting || a.warmup || a.primary || a.secondary || a.conjure || a.sight ||
           a.last_blind != PlayerKey{} || a.shot_delay || !a.doors.empty();
}

bool project(Tag& out, const Entity& e, const VersionBundle& bundle, const ItemWriter& save) {
    if (!save || !gameplay::equipped_kind(e.kind) || !e.supports_equipped(bundle) ||
        !std::in_range<std::int16_t>(e.air) || !save_profile(out, e, bundle.protocol, save)) return false;
    const auto& m = e.mob();
    living_nbt::write_body(out, m, m.equipped(), m.equipped().restored_hurt, e.kind == EntityKind::armor_stand);
    write_entity_tags(out, m.tags);
    return living_nbt::write_life(out, e);
}

std::optional<Tag> shoulder(const Entity& e, const VersionBundle& bundle, const ItemWriter& save) {
    if (e.kind != EntityKind::parrot || !e.matches_kind() || e.uuid == entity::Uuid{} || e.returns || e.leash())
        return {};
    auto root = Tag::compound();
    if (!project(root, e, bundle, save)) return {};
    const auto triple = [](Vec3 point) {
        auto values = Tag::list(TagType::double_);
        for (double v : {point.x,point.y,point.z}) values.push(Tag::double_(v));
        return values;
    };
    root.set("id", Tag::string("minecraft:parrot"));
    const auto high = e.uuid.high, low = e.uuid.low;
    root.set("UUID", Tag::int_array({static_cast<std::int32_t>(high >> 32), static_cast<std::int32_t>(high),
                                      static_cast<std::int32_t>(low >> 32), static_cast<std::int32_t>(low)}));
    root.set("Pos", triple(e.position));
    root.set("Motion", triple(e.velocity));
    root.set("OnGround", Tag::boolean(e.on_ground));
    if (bundle.protocol == 769) root.set("FallDistance", Tag::float_(static_cast<float>(e.fall_distance)));
    else root.set("fall_distance", Tag::double_(e.fall_distance));
    return root;
}

bool write(Tag& out, const Entity& e, const VersionBundle& bundle, DimensionId level, const Stacks& stacks) {
    if (!gameplay::equipped_kind(e.kind) || !e.matches_kind() || !e.id.value || !e.seeded ||
        e.uuid == entity::Uuid{} || e.returns || e.contact.present() || e.frozen_ticks < 0 ||
        gameplay::entity_payload_fault(e) || !e.supports_animal_name(bundle) || !e.supports_animal_attacker(bundle) ||
        !within_border(e.position) || !gameplay::entity_level(bundle, bundle.shape(level), e.position.y) ||
        e.fall_distance > 131072. + bundle.shape(level).height + 4096. ||
        (bundle.protocol == 769 && e.fall_distance != static_cast<float>(e.fall_distance))) return false;
    const auto& m = e.mob();
    const auto& a = m.equipped();
    if ((e.kind == EntityKind::armor_stand && (m.persistent || m.left_handed)) ||
        (m.player_credit && !e.animal_attacker().player) || a.riders[0] != PlayerKey{}) return false;
    if (bundle.protocol == 769 && e.kind == EntityKind::elder_guardian) {
        const auto& home = std::get<ElderHome>(a.profile.data);
        if (home.center && home.radius != 16) return false;
    }
    if (m.follow_bonus && std::ranges::find(a.profile.attributes, GearAttribute::follow) == a.profile.attributes.end())
        return false;
    if (gameplay::equine(e.kind)) {
        const auto defaults = EquipmentProfile::initial(gameplay::ground_species(e.kind));
        const auto& base = std::get<MountData>(defaults.data);
        const auto& horse = std::get<MountData>(a.profile.data);
        const auto missing = [&](GearAttribute tag) {
            return std::ranges::find(a.profile.attributes, tag) == a.profile.attributes.end();
        };
        if ((horse.maximum != base.maximum && missing(GearAttribute::health)) ||
            (horse.speed != base.speed && missing(GearAttribute::speed)) ||
            (horse.jump != base.jump && missing(GearAttribute::jump))) return false;
    }
    return project(out, e, bundle, [&](const ItemStack& stack) -> std::optional<Tag> {
        if (!stacks.save || !stacks.load) return {};
        auto item = stacks.save(stack);
        if (!item || stacks.load(*item) != stack) return {};
        return item;
    });
}

std::optional<Entity> read(const Tag& source, EntityKind species, entity::Uuid uuid, EntityId id,
                           ChunkPos slot, const VersionBundle& bundle, DimensionId level,
                           const Stacks& stacks, std::string_view& reason) {
    reason = "invalid equipped actor";
    if (!gameplay::equipped_kind(species) || source.type() != TagType::compound || source.keys().size() > 72 ||
        !stacks.load || !stacks.save) return {};
    auto actor = living_nbt::frame(source, species, uuid, id, slot, bundle, level);
    if (!actor) return {};
    auto& m = actor->mob();
    auto& a = m.edit_equipped();
    living_nbt::read_body(source, m, a, a.restored_hurt);
    if (const auto* list = source.find("Tags")) {
        auto names = read_entity_tags(*list);
        if (!names) return {};
        m.tags = std::move(*names);
    }
    reason = "unsupported equipment, attributes or memories";
    if (!load_profile(source, *actor, bundle.protocol, stacks) || !living_nbt::read_life(source, *actor, bundle))
        return {};
    reason = "unknown, missing or incompatible equipped actor fields";
    auto expected = Tag::compound();
    if (!write(expected, *actor, bundle, level, stacks) ||
        !living_nbt::matches(source, std::move(expected), *actor, bundle)) return {};
    return actor;
}
} // namespace circuit::server::anvil::equipped
