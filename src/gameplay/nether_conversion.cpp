// SPDX-License-Identifier: AGPL-3.0-only
#include "equipped_life.hpp"
#include "internal.hpp"
#include "leash.hpp"
#include "boat.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <bit>
#include <stdexcept>

namespace circuit::gameplay::detail::equipped {
namespace {
using namespace contracts;

Entity transformed(const Entity& old, bool legacy, LevelRandom& random) {
    const auto& src = old.mob();
    const auto& a = src.equipped();
    const auto& p = a.profile;
    const bool boar = old.kind == EntityKind::hoglin;
    Entity next{boar ? EntityKind::zoglin : EntityKind::zombified_piglin};
    next.position = old.position;
    next.velocity = old.velocity;
    if (old.animal_display().present() && !next.set_animal_name(old.animal_name(), old.animal_name_visible()))
        throw std::logic_error("invalid converted nether name");
    const auto inherit = [&](auto& dst) {
        dst.yaw = src.yaw;
        dst.head_yaw = src.head_yaw;
        dst.pitch = src.pitch;
        dst.no_gravity = src.no_gravity;
        dst.invulnerable = src.invulnerable;
        dst.silent = src.silent;
        dst.persistent = src.persistent;
        dst.left_handed = src.left_handed;
    };
    const auto hurt = src.hurt_time ? src.hurt_time : a.restored_hurt;
    if (boar) {
        auto& m = next.mob();
        inherit(m);
        m.tags = src.tags;
        auto& b = m.edit_equipped();
        b.cooled = legacy;
        b.restored_hurt = hurt;
        auto& q = b.profile;
        q.gear = p.gear;
        q.drop = p.drop;
        if (p.young()) {
            std::get<NetherData>(q.data).baby = true;
            q.attributes.push_back(GearAttribute::damage);
        }
    } else {
        auto& z = next.zombie();
        inherit(z);
        z.baby = p.young();
        z.can_pick_up_loot = p.pickup;
        z.restored_hurt = hurt;
        UndeadProfile gear;
        if (legacy) gear.drop_chances.fill(.085f);
        for (std::size_t i = 0; i < gear.equipment.size(); ++i) {
            if (p.gear[i].empty()) continue;
            gear.equipment[i] = p.gear[i];
            gear.drop_chances[i] = p.drop[i] + 0.f; // a stored -0 becomes 0
        }
        if (!z.loadout.set(std::move(gear)) || !next.set_projectile_tags(src.tags))
            throw std::logic_error("invalid converted piglin gear or tags");
    }
    LivingState state;
    state.effects = old.animal_effects();
    living::give(state, gameplay::effects::id("nausea").value(), {0, 200});
    if (!next.set_splash_effects(std::move(state.effects))) throw std::logic_error("invalid converted effects");
    keep_random(next, LevelRandom{random.next_long()});
    return next;
}

void replace(RuleContext& ctx, const Entity& old) {
    const auto& a = old.mob().equipped();
    const auto pos = block_of(old.position);
    const auto boat = ctx.vehicle_of(old.id);
    auto random = own_random(old);
    float pitch{};
    if (!old.mob().silent) {
        const auto first = random.next_float();
        pitch = (first - random.next_float()) * .2f + (a.profile.young() ? 1.5f : 1.f);
    }
    auto next = transformed(old, ctx.bundle().protocol == 769, random);
    next.last_tick = ctx.now();
    leads::carry(old, next);
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1U + static_cast<unsigned>(a.profile.inventory.size())) ||
        entity_payload_fault(next)) throw std::overflow_error("cannot reserve nether conversion");
    leads::let_go(ctx, old);
    const auto fresh = ctx.spawn_entity(next);
    record_spawn(ctx, fresh, next);
    if (boat.value) {
        auto& seats = ctx.entity(boat)->vehicle_ride().edit().seats;
        for (auto& s : seats) if (s.creature == old.id) {
            ctx.bind_vehicle(old.id, {});
            s.creature = fresh;
            ctx.bind_vehicle(fresh, boat);
            break;
        }
    }
    ctx.record(TraceKind::entity_removed, pos, old.id.value, static_cast<std::uint64_t>(RemovalReason::despawned));
    ctx.remove_entity(old.id);
    ctx.record(TraceKind::nether_conversion, pos, old.id.value, fresh.value,
               std::to_underlying(ground_species(old.kind)) | (std::uint64_t{std::bit_cast<std::uint32_t>(pitch)} << 32));
    // Inventory stacks are released at the old feet. Only worn and
    // held items follow a converting creature into its new identity.
    for (const auto& item : a.profile.inventory) {
        const auto x = random.next_double() * .2 - .1;
        const auto z = random.next_double() * .2 - .1;
        spawn_dropped(ctx, pos, old.position, {x, .2, z}, item, 10, {});
    }
}
} // namespace

bool convert(RuleContext& ctx, Entity& body) {
    if (body.kind != EntityKind::piglin && body.kind != EntityKind::piglin_brute &&
        body.kind != EntityKind::hoglin) return false;
    auto& m = body.mob();
    if (!m.health || m.no_ai) return false;
    auto& n = std::get<contracts::NetherData>(m.edit_equipped().profile.data);
    if (ctx.dimension() == contracts::DimensionId::the_nether || n.immune) {
        n.overworld = 0;
        return false;
    }
    if (n.overworld < 300) {
        ++n.overworld;
        return false;
    }
    const Entity old = body;
    replace(ctx, old);
    return true;
}
} // namespace circuit::gameplay::detail::equipped
