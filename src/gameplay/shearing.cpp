// SPDX-License-Identifier: AGPL-3.0-only
#include "shearing.hpp"
#include "item_wear.hpp"
#include "internal.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/wool.hpp>

namespace circuit::gameplay::detail {
namespace {
// Big-endian halves of the sequence name's MD5. One draw per successful
// shear, including dispensers and worlds with doMobLoot disabled.
const std::string sequence{"minecraft:shearing/sheep"};
constexpr SequenceIdHash hash{0x3f8780693c33d3ecULL, 0x51afb3b735791d35ULL};
} // namespace

std::optional<Shearing> plan_shearing(RuleContext& ctx, const Entity& e, const ItemStack& tool) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !ctx.final_ids() || e.kind != EntityKind::sheep ||
        !can_contact_animal(e, ctx.bundle().rules->id, ctx.dimension()) ||
        e.animal().timers.age < 0 || e.animal().sheared ||
        tool.item != items::shears || tool.count != 1 || !item_wear::fits(tool, ctx.bundle().protocol) ||
        !ctx.world().contains_position_y(e.position.y + 1.0)) return {};
    // A missing counter or an unbreakable marker prevents wear, not use.
    // Other components can change wool loot or consume a different stream.
    for (const auto& added : tool.components.added()) if (added.type < 1 || added.type > 4) return {};
    for (const auto removed : tool.components.removed()) if (removed < 1 || removed > 4) return {};
    auto next = ctx.preview_random_sequence(sequence, hash);
    if (!next) return {};
    const auto wool = 1u + static_cast<unsigned>(next->next_int(3));
    if (!ctx.can_spawn_linked(wool)) return {};
    return Shearing{e.id, e.position, e.own_random, *next, wool};
}

void shear(RuleContext& ctx, const Shearing& cut, contracts::PlayerKey actor) {
    auto& coat = ctx.entity(cut.sheep)->animal();
    const auto fleece = wool::items_by_color.at(coat.wool_color);
    coat.sheared = true;
    ctx.random_sequence(sequence, hash) = cut.next;
    ctx.record(contracts::TraceKind::sheep_sheared, contracts::block_of(cut.feet), cut.sheep.value, actor.hi, actor.lo);
    // The motion distribution and random source are not pinned. Draw
    // locally from a copy, independent of the sheep and loot streams.
    auto launch = LevelRandom::from_state(cut.seed);
    const auto spread = [&] {
        const double a = launch.next_double();
        return (a - launch.next_double()) * 0.2;
    };
    for (unsigned i = 0; i < cut.wool; ++i) {
        Entity drop;
        drop.position = {cut.feet.x, cut.feet.y + 1.0, cut.feet.z};
        drop.item().stack = {fleece, 1};
        drop.item().pickup_delay = 10;
        drop.item().fire = ctx.bundle().schema.content_release == "1.21.4" ? -1 : 0;
        drop.item().rotation.yaw = launch.next_float() * 360.0f;
        drop.velocity = {spread(), 0.2 + launch.next_double() * 0.05, spread()};
        keep_random(drop, launch);
        record_spawn(ctx, ctx.spawn_entity(drop), drop);
    }
}
} // namespace circuit::gameplay::detail
