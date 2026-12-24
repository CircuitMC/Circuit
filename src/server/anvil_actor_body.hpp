// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_animals.hpp"
#include "anvil_effects.hpp"
#include "anvil_living_fields.hpp"

namespace circuit::server::anvil::living_nbt {

template<class Mob, class State>
void write_body(Tag& out, const Mob& m, const State& v, std::uint8_t restored, bool stand = false) {
    auto& angles = out.set("Rotation", Tag::list(TagType::float_));
    angles.push(Tag::float_(m.yaw));
    angles.push(Tag::float_(m.pitch));
    out.set("Fire", Tag::short_(m.activity.arrow_fire ? static_cast<std::int16_t>(m.activity.arrow_fire) :
                               v.cooled ? -1 : 0));
    out.set("Health", Tag::float_(m.health));
    out.set("HurtTime", Tag::short_(m.hurt_time ? m.hurt_time : restored));
    out.set("DeathTime", Tag::short_(m.death_time));
    if (!stand) {
        out.set("LeftHanded", Tag::boolean(m.left_handed));
        out.set("PersistenceRequired", Tag::boolean(m.persistent));
    }
    out.set("Invulnerable", Tag::boolean(m.invulnerable));
    if (m.no_ai) out.set("NoAI", Tag::boolean(true));
    if (m.no_gravity) out.set("NoGravity", Tag::boolean(true));
    if (m.silent) out.set("Silent", Tag::boolean(true));
    if (m.glowing) out.set("Glowing", Tag::boolean(true));
}

template<class Mob, class State>
void read_body(const Tag& source, Mob& m, State& v, std::uint8_t& restored) {
    const auto number = [&](std::string_view key) {
        const auto* value = source.find(key);
        return value ? value->integer() : 0;
    };
    const auto& angles = source.find("Rotation")->items();
    m.yaw = m.head_yaw = static_cast<float>(angles[0].real());
    m.pitch = static_cast<float>(angles[1].real());
    m.health = static_cast<float>(source.find("Health")->real());
    const auto hurt = static_cast<std::uint8_t>(number("HurtTime"));
    if (m.health <= 0.f) m.hurt_time = hurt;
    else restored = hurt;
    m.death_time = static_cast<std::uint8_t>(number("DeathTime"));
    v.cooled = number("Fire") == -1;
    if (number("Fire") > 0) m.activity.arrow_fire = static_cast<std::uint16_t>(number("Fire"));
    m.no_ai = number("NoAI") != 0;
    m.no_gravity = number("NoGravity") != 0;
    m.silent = number("Silent") != 0;
    m.invulnerable = number("Invulnerable") != 0;
    m.glowing = number("Glowing") != 0;
    m.left_handed = number("LeftHanded") != 0;
    m.persistent = number("PersistenceRequired") != 0;
}

inline bool write_life(Tag& out, const gameplay::Entity& e) {
    out.set("Air", Tag::short_(static_cast<std::int16_t>(e.air)));
    if (e.frozen_ticks) out.set("TicksFrozen", Tag::int_(e.frozen_ticks));
    out.set("PortalCooldown", Tag::int_(0));
    out.set("AbsorptionAmount", Tag::float_(0));
    out.set("FallFlying", Tag::boolean(false));
    livestock::write_attacker(out, e);
    if (!e.animal_effects().empty()) {
        auto& active = out.set("active_effects", Tag::list(TagType::compound));
        for (const auto& effect : e.animal_effects()) {
            auto record = livestock::effect_record(effect);
            if (!record) return false;
            active.push(std::move(*record));
        }
    }
    return true;
}

inline bool read_life(const Tag& source, gameplay::Entity& e, const contracts::VersionBundle& bundle) {
    if (const auto active = source.find("active_effects")) {
        if (active->type() != TagType::list || active->items().size() > gameplay::effects::count) return {};
        std::vector<gameplay::effects::Effect> effects;
        for (const auto& effect : active->items()) {
            auto parsed = saved_effects::read_levels(effect);
            if (!parsed) return {};
            effects.push_back(std::move(*parsed));
        }
        if (!e.set_splash_effects(std::move(effects))) return {};
    }
    return livestock::read_attacker(source, e, bundle);
}
} // namespace circuit::server::anvil::living_nbt
