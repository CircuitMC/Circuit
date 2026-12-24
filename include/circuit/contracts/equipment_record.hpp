// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/equipped.hpp>
#include <type_traits>

namespace circuit::contracts {

// The actor kind selects the variant before this walk. A checkpoint and
// a recorded summon share field order, but have different scalar codecs.
// A missing item has no serialized stack and cannot hide a nonempty patch.
template<class Profile, class Field>
bool equipment_record(Profile& e, Field&& field) {
    constexpr bool reading = !std::is_const_v<Profile>;
    const auto group = [&](auto&... fields) { return (field(fields) && ...); };
    const auto site = [&](auto& point) {
        bool present = point.has_value();
        if (!field(present)) return false;
        if (!present) return true;
        if constexpr (reading) point.emplace();
        auto dimension = static_cast<std::uint8_t>(point->dimension);
        if (!field(dimension) || !valid_dimension(dimension)) return false;
        if constexpr (reading) point->dimension = static_cast<DimensionId>(dimension);
        auto& p = point->position;
        return group(p.x, p.y, p.z);
    };
    std::uint8_t slots{};
    if constexpr (!reading) {
        for (unsigned i = 0; i < e.gear.size(); ++i)
            if (!e.gear[i].empty()) slots |= static_cast<std::uint8_t>(1U << i);
    }
    if (!field(slots)) return false;
    for (unsigned i = 0; i < e.gear.size(); ++i)
        if ((slots & (1U << i)) && (!field(e.gear[i]) || e.gear[i].empty())) return false;
    for (auto& x : e.drop) if (!field(x)) return false;
    auto count = static_cast<std::uint8_t>(e.inventory.size());
    const auto* mount = std::get_if<MountData>(&e.data);
    const bool pack = mount && pack_species(mount->species);
    if (!field(count) || count > (pack ? 15 : 8)) return false;
    if constexpr (reading) e.inventory.resize(count);
    for (auto& x : e.inventory) {
        if (pack) {
            bool present = !x.empty();
            if (!field(present)) return false;
            if (!present) continue;
        }
        if (!field(x) || x.empty()) return false;
    }
    count = static_cast<std::uint8_t>(e.attributes.size());
    if (!field(count) || count > gear_attributes.size()) return false;
    if constexpr (reading) e.attributes.resize(count);
    for (auto& attr : e.attributes) {
        auto tag = static_cast<std::uint8_t>(attr);
        if (!field(tag) || tag >= gear_attributes.size()) return false;
        if constexpr (reading) attr = static_cast<GearAttribute>(tag);
    }
    if (!group(e.love_cause, e.age, e.forced_age, e.love, e.pickup)) return false;
    if (auto* m = std::get_if<MountData>(&e.data)) {
        if (!group(m->owner, m->maximum, m->speed, m->jump, m->last_pose,
                   m->variant, m->temper, m->tame, m->bred, m->eating)) return false;
        if (m->species == GroundSpecies::skeleton_horse) return group(m->trap, m->trap_age);
        if (llama_species(m->species) && !field(m->strength)) return false;
        return m->species != GroundSpecies::trader_llama || field(m->despawn);
    }
    const auto location = [&](auto& target) {
        bool present = target.has_value();
        if (!field(present)) return false;
        if (!present) return true;
        if constexpr (reading) target.emplace();
        return group(target->x, target->y, target->z);
    };
    if (auto* w = std::get_if<WitherData>(&e.data)) return field(w->invulnerable);
    if (auto* g = std::get_if<SnowGolemData>(&e.data)) return field(g->pumpkin);
    if (auto* s = std::get_if<ShulkerData>(&e.data)) return group(s->face, s->peek, s->color, s->covered);
    if (auto* h = std::get_if<ElderHome>(&e.data)) return location(h->center) && field(h->radius);
    if (auto* c = std::get_if<CreakingData>(&e.data))
        return location(c->home) && group(c->recoil,c->crumbling,c->probe,c->trapped,c->active,c->frozen);
    if (auto* f = std::get_if<PhantomData>(&e.data)) return field(f->size) && location(f->anchor);
    if (auto* w = std::get_if<wildlife::Data>(&e.data)) return wildlife::record(*w, field);
    if (auto* r = std::get_if<RaiderData>(&e.data))
        return location(r->patrol) && group(r->raid, r->wave, r->spell, r->attack, r->stun, r->roar,
                                              r->can_join, r->leader, r->patrolling, r->johnny);
    if (auto* v = std::get_if<VexData>(&e.data)) {
        bool limited = v->life.has_value();
        if (!field(v->owner) || !location(v->bound) || !field(limited)) return false;
        if (!limited) return true;
        if constexpr (reading) v->life.emplace();
        return field(*v->life);
    }
    if (auto* h = std::get_if<HappyGhastData>(&e.data)) {
        if (!group(h->still, h->radius)) return false;
        return !h->radius || group(h->home.x, h->home.y, h->home.z);
    }
    if (auto* s = std::get_if<StandData>(&e.data)) {
        for (auto& limb : s->pose) for (auto& x : limb) if (!field(x)) return false;
        return group(s->disabled, s->small, s->arms, s->no_base, s->marker, s->invisible, s->legacy_speed);
    }
    if (auto* a = std::get_if<AllayData>(&e.data))
        return field(a->liked_player) && site(a->note_block) && group(a->duplication, a->note_ticks, a->pickup_delay,
            a->cage_speed, a->can_duplicate);
    if (std::holds_alternative<std::monostate>(e.data)) return true;
    auto* n = std::get_if<NetherData>(&e.data);
    return n && site(n->home) && group(n->overworld, n->immune, n->cannot_hunt, n->baby);
}

} // namespace circuit::contracts
