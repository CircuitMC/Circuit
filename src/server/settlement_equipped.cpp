// SPDX-License-Identifier: AGPL-3.0-only
#include "settlement_resident.hpp"
#include "anvil_equipped.hpp"
#include "anvil_living_fields.hpp"
#include <circuit/gameplay/items.hpp>

namespace circuit::server {
namespace {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

// A structure record has no level registry or runtime item component
// codecs. Only the plain item form can be losslessly lifted here.
std::optional<ItemStack> load_item(const Tag& t) {
    const auto* name = t.find("id");
    const auto* count = t.find("count");
    if (t.keys().size() != 2 || !name || name->type() != TagType::string ||
        !count || count->type() != TagType::int_ || count->integer() <= 0) return {};
    const auto id = gameplay::items::by_name(name->text());
    if (!id || count->integer() > gameplay::items::max_stack(*id)) return {};
    return ItemStack{*id, static_cast<std::uint8_t>(count->integer())};
}

std::optional<Tag> save_item(const ItemStack& s) {
    const auto* info = gameplay::items::info(s.item);
    if (!info || s.damage || !s.components.empty()) return {};
    auto t = Tag::compound();
    t.set("id", Tag::string(std::string(info->name)));
    t.set("count", Tag::int_(s.count));
    return t;
}

bool source_fields(const Tag& source, const Entity& actor, const VersionBundle& bundle) {
    auto projected = Tag::compound();
    if (!anvil::equipped::project(projected, actor, bundle, save_item)) return false;
    for (const auto& name : source.keys()) {
        const auto& value = *source.find(name);
        if (name == "id" || name == "Rotation" || name == "Motion" || name == "OnGround") continue;
        if (name == "UUID") {
            if (value.type() != TagType::int_array || value.array().size() != 4) return false;
        } else if (name == "Pos") {
            if (!anvil::living_nbt::coordinates(&value)) return false;
        } else if (name == "Dimension") {
            if (value != Tag::int_(0) && value != Tag::int_(-1)) return false;
        } else if (name == "Leashed") {
            if (value != Tag::boolean(false)) return false;
        } else if (name == "Fire" && bundle.protocol == 772) {
            // Older records say -1 for an actor that never burned. This
            // release has no such state.
            if (value != Tag::short_(-1) && value != Tag::short_(0)) return false;
        } else if (name == "FallDistance" && bundle.protocol == 769) {
            if (value != Tag::float_(0)) return false;
        } else if (name == "fall_distance" && bundle.protocol == 772) {
            if (value != Tag::double_(0)) return false;
        } else if (bundle.protocol == 772 && (name == "HandItems" || name == "ArmorItems")) {
            // Some structure records retain both equipment encodings.
            // Accept the older arrays only if each slot agrees exactly.
            const std::size_t first = name == "HandItems" ? 0 : 2;
            const std::size_t count = first == 0 ? 2 : 4;
            if (value.type() != TagType::list || value.element() != TagType::compound ||
                value.items().size() != count) return false;
            const auto& gear = actor.mob().equipped().profile.gear;
            for (std::size_t i = 0; i < count; ++i) {
                const auto& held = gear[first+i];
                const auto& record = value.items()[i];
                if (held.empty()) {
                    if (!record.keys().empty()) return false;
                } else if (load_item(record) != held) return false;
            }
        } else if (name == "CannotHunt" && actor.kind == EntityKind::piglin_brute) {
            // Older bastion pieces still carry the ordinary piglin flag.
            if (value != Tag::boolean(true)) return false;
        } else {
            const auto* expected = projected.find(name);
            if (!expected || !anvil::living_nbt::same(value, *expected)) return false;
        }
    }
    return true;
}

std::optional<Entity> create_actor(const Tag& body, Vec3 feet, float yaw, gameplay::LevelRandom& random,
                                   const VersionBundle& bundle) {
    const auto* name = body.find("id");
    if (!name || name->type() != TagType::string) return {};
    const auto kind = anvil::equipped::kind(name->text());
    if (!kind || *kind == EntityKind::zoglin || *kind >= EntityKind::strider) return {};
    Entity actor{*kind};
    actor.position = feet;
    auto& m = actor.mob();
    m.yaw = m.head_yaw = yaw;
    if (const auto* angles = body.find("Rotation")) {
        if (angles->type() != TagType::list || angles->element() != TagType::float_ ||
            angles->items().size() != 2 || !std::isfinite(angles->items()[0].real())) return {};
        m.pitch = static_cast<float>(angles->items()[1].real());
    }
    if (const auto* motion = body.find("Motion")) {
        const auto speed = anvil::living_nbt::coordinates(motion);
        if (!speed || !gameplay::valid_velocity(*speed)) return {};
        actor.velocity = *speed;
    }
    const auto flag = [&](std::string_view key) {
        const auto* t = body.find(key);
        return t && t->integer() == 1;
    };
    if (const auto* ground = body.find("OnGround"); ground && *ground != Tag::boolean(flag("OnGround"))) return {};
    actor.on_ground = flag("OnGround");
    m.left_handed = flag("LeftHanded");
    m.persistent = flag("PersistenceRequired");
    if (const auto* hp = body.find("Health")) m.health = static_cast<float>(hp->real());
    if (const auto* fire = body.find("Fire")) m.edit_equipped().cooled = bundle.protocol == 769 && fire->integer() == -1;
    anvil::equipped::Stacks items{load_item, save_item, {}, {}};
    if (!anvil::equipped::load_profile(body, actor, bundle.protocol, items) ||
        !source_fields(body, actor, bundle)) return {};
    auto& p = m.edit_equipped().profile;
    if (*kind == EntityKind::piglin && std::ranges::find(p.attributes, GearAttribute::speed) == p.attributes.end())
        p.attributes.push_back(GearAttribute::speed);
    auto trial = random;
    actor.seeded = true;
    actor.own_random = gameplay::LevelRandom(trial.next_long()).state();
    if (gameplay::entity_payload_fault(actor)) return {};
    random = trial;
    return actor;
}
} // namespace

std::optional<gameplay::Entity> equipped_resident(
    const protocol::nbt::Tag& body, contracts::Vec3 feet, float yaw, gameplay::LevelRandom& random,
    const contracts::VersionBundle& bundle) {
    return create_actor(body, feet, yaw, random, bundle);
}
} // namespace circuit::server
