// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_fish.hpp"
#include "anvil_living_fields.hpp"
#include "anvil_animals.hpp"
#include "anvil_tags.hpp"
#include <circuit/gameplay/entity_height.hpp>
#include <algorithm>
#include <cmath>
#include <utility>

namespace circuit::server::anvil::fish {
namespace {
using gameplay::Entity;
using gameplay::EntityKind;
using contracts::VersionBundle;
using contracts::DimensionId;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
constexpr std::string_view sizes[]{"small", "medium", "large"};

using living_nbt::empty_slots;
} // namespace

std::optional<EntityKind> kind(std::string_view name) noexcept {
    if (name == "minecraft:cod") return EntityKind::cod;
    if (name == "minecraft:salmon") return EntityKind::salmon;
    if (name == "minecraft:tropical_fish") return EntityKind::tropical_fish;
    if (name == "minecraft:pufferfish") return EntityKind::pufferfish;
    return {};
}

std::optional<std::string_view> fault(const Entity& e, const VersionBundle& bundle, DimensionId level) {
    if (!e.fish_family() || !e.matches_kind() || !e.supports_fish(bundle) || !e.supports_animal_name(bundle) ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(level))) return "species, dimension or release";
    if (!e.id.value || !e.seeded || e.uuid == entity::Uuid{} || e.returns || gameplay::entity_payload_fault(e))
        return "identity or invalid live fields";
    if (!contracts::within_border(e.position) || !gameplay::entity_level(bundle, bundle.shape(level), e.position.y) ||
        e.fall_distance > 131072. + bundle.shape(level).height + 4096. ||
        (bundle.protocol == 769 && e.fall_distance != static_cast<float>(e.fall_distance)))
        return "position or fall distance";
    if (!std::in_range<std::int16_t>(e.air) || e.contact.present() || e.frozen_ticks < 0) return "air or contact state";
    const auto& f = e.fish();
    if (f.head_yaw != f.yaw || std::abs(f.yaw) >= 360.f) return "independent head or rotation";
    if (!e.supports_animal_attacker(bundle) || (f.player_credit && !e.animal_attacker().player))
        return "unrepresentable fish attacker";
    if (f.last_hit || (f.health > 0 && f.hurt_time)) return "live damage window";
    // Both releases omit navigation and the idle clock. A physical
    // column return clears those fields too. Other timers still fail.
    if (f.inflate_ticks || f.deflate_ticks) return "active behavior timers";
    if (f.zero_chances && !f.follow_bonus) return "redundant equipment drop chances";
    return {};
}

void write(Tag& out, const Entity& e, const VersionBundle& bundle, bool include_tags) {
    const auto& f = e.fish();
    auto angles = Tag::list(TagType::float_);
    angles.push(Tag::float_(f.yaw));
    angles.push(Tag::float_(f.pitch));
    out.set("Rotation", std::move(angles));
    out.set("Fire", Tag::short_(f.fire));
    out.set("Air", Tag::short_(static_cast<std::int16_t>(e.air)));
    if (e.frozen_ticks > 0) out.set("TicksFrozen", Tag::int_(e.frozen_ticks));
    out.set("Health", Tag::float_(f.health));
    out.set("HurtTime", Tag::short_(f.health > 0 ? f.restored_hurt : f.hurt_time));
    out.set("DeathTime", Tag::short_(f.death_time));
    livestock::write_attacker(out, e);
    out.set("PortalCooldown", Tag::int_(0));
    out.set("AbsorptionAmount", Tag::float_(0));
    out.set("FallFlying", Tag::boolean(false));
    out.set("CanPickUpLoot", Tag::boolean(false));
    out.set("FromBucket", Tag::boolean(f.from_bucket));
    out.set("LeftHanded", Tag::boolean(f.left_handed));
    out.set("PersistenceRequired", Tag::boolean(f.persistent));
    out.set("Invulnerable", Tag::boolean(f.invulnerable));
    if (f.no_ai) out.set("NoAI", Tag::boolean(true));
    if (f.no_gravity) out.set("NoGravity", Tag::boolean(true));
    if (f.silent) out.set("Silent", Tag::boolean(true));
    if (f.glowing) out.set("Glowing", Tag::boolean(true));
    if (e.kind == EntityKind::salmon) out.set("type", Tag::string(std::string(sizes[f.variant])));
    if (e.kind == EntityKind::tropical_fish) out.set("Variant", Tag::int_(f.variant));
    if (e.kind == EntityKind::pufferfish) out.set("PuffState", Tag::int_(f.puff));
    auto brain = Tag::compound();
    brain.set("memories", Tag::compound());
    out.set("Brain", std::move(brain));
    out.set("attributes", living_nbt::attributes(f.follow_bonus, f.speed_attribute ? std::optional{.7} : std::nullopt,
                                                  16., bundle.protocol));
    if (include_tags) write_entity_tags(out, f.tags);
    if (bundle.protocol == 769) {
        // Both zero and ordinary empty drop chances occur with a spawn bonus.
        const float chance = f.follow_bonus && !f.zero_chances ? .085f : 0.f;
        empty_slots(out, "Hand", 2, chance);
        empty_slots(out, "Armor", 4, chance);
    }
}

std::optional<Entity> read(const Tag& source, EntityKind species, entity::Uuid uuid, contracts::EntityId id,
                           contracts::ChunkPos slot, const VersionBundle& bundle, DimensionId level,
                           std::string_view& reason) {
    reason = "invalid fish identity or position";
    if (gameplay::fish_species(species) == contracts::FishSpecies::none ||
        source.type() != TagType::compound || source.keys().size() > 48) return {};
    auto frame = living_nbt::frame(source, species, uuid, id, slot, bundle, level);
    if (!frame) return {};
    auto& result = *frame;
    reason = "invalid fish pose or health";
    const auto number = [&](std::string_view key) {
        const auto* value = source.find(key);
        return value ? value->integer() : 0;
    };
    const auto* rotation = source.find("Rotation");
    const auto* health = source.find("Health");
    auto& f = result.fish();
    f.yaw = f.head_yaw = static_cast<float>(rotation->items()[0].real());
    f.pitch = static_cast<float>(rotation->items()[1].real());
    f.fire = static_cast<std::int16_t>(number("Fire"));
    f.health = static_cast<float>(health->real());
    (f.health > 0 ? f.restored_hurt : f.hurt_time) = static_cast<std::uint8_t>(number("HurtTime"));
    f.death_time = static_cast<std::uint8_t>(number("DeathTime"));
    f.from_bucket = number("FromBucket") != 0;
    f.no_ai = number("NoAI") != 0;
    f.no_gravity = number("NoGravity") != 0;
    f.silent = number("Silent") != 0;
    f.invulnerable = number("Invulnerable") != 0;
    f.glowing = number("Glowing") != 0;
    f.left_handed = number("LeftHanded") != 0;
    f.persistent = number("PersistenceRequired") != 0;
    reason = "unrecognized fish appearance";
    if (species == EntityKind::salmon) {
        const auto* size = source.find("type");
        if (!size || size->type() != TagType::string) return {};
        const auto it = std::ranges::find(sizes, size->text());
        if (it == std::end(sizes)) return {};
        f.variant = static_cast<std::int32_t>(it - std::begin(sizes));
    }
    if (species == EntityKind::tropical_fish) f.variant = static_cast<std::int32_t>(number("Variant"));
    if (species == EntityKind::pufferfish) f.puff = static_cast<std::uint8_t>(number("PuffState"));
    if (const auto* list = source.find("Tags")) {
        reason = "invalid or over-budget fish tags";
        auto names = read_entity_tags(*list);
        if (!names) return {};
        f.tags = std::move(*names);
    }
    reason = "unsupported fish attributes";
    const auto* fields = source.find("attributes");
    if (!fields || fields->type() != TagType::list || fields->items().size() > 2) return {};
    for (const auto& field : fields->items()) {
        const auto* key = field.find("id");
        if (!key || key->type() != TagType::string) return {};
        if (key->text() == "minecraft:movement_speed") {
            f.speed_attribute = true;
            continue;
        }
        if (key->text() != "minecraft:follow_range") return {};
        const auto* mods = field.find("modifiers");
        if (!mods || mods->type() != TagType::list || mods->items().size() != 1) return {};
        const auto* amount = mods->items().front().find("amount");
        if (!amount || amount->type() != TagType::double_) return {};
        f.follow_bonus = amount->real();
    }
    if (bundle.protocol == 769 && f.follow_bonus) {
        const auto* chances = source.find("HandDropChances");
        if (!chances || chances->type() != TagType::list || chances->items().size() != 2) return {};
        f.zero_chances = chances->items().front().real() == 0;
    }
    reason = "unsupported fish attacker";
    if (!livestock::read_attacker(source, result, bundle)) return {};
    if (const auto failure = fault(result, bundle, level)) {
        reason = *failure;
        return {};
    }
    auto expected = Tag::compound();
    write(expected, result, bundle);
    reason = "unknown, missing or incompatible fish fields";
    if (!living_nbt::matches(source, std::move(expected), result, bundle)) return {};
    return frame;
}

} // namespace circuit::server::anvil::fish
