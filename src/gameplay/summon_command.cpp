// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "mount.hpp"
#include "raid.hpp"
#include "rider_stack.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/entity_loader.hpp>
#include <circuit/gameplay/population_traits.hpp>
#include <set>
#include <utility>

// `summon` with data. The host reads the bodies, the rules place them.
namespace circuit::gameplay::operation {
using namespace contracts;

namespace {
EntityOrigin entity_origin(RuleContext& ctx, LevelRandom& random) {
    return {ctx.dimension(), ctx.now(), [&random](std::int32_t bound) { return random.next_int(bound); },
            [&ctx](entity::Uuid uuid) { return ctx.known_player(uuid); },
            [&ctx](std::int32_t id) {
                const auto* here = detail::raids::level(ctx);
                return here && std::ranges::contains(here->events, id, &Raid::id);
            }};
}
} // namespace

// The place, the identity and the seats are of the live entity. What the edit says about the rest comes from the host.
Planned edit_entity(RuleContext& ctx, const EditEntity& op) {
    const auto* loader = ctx.entity_loader();
    if (!loader || !loader->edit) return refused(OperationFault::unsupported);
    const CommandActorLevel scope(ctx, op.target.level);
    const auto* body = find_body(ctx, op.target);
    if (!body) return refused(OperationFault::missing);
    auto random = ctx.preview_level_random();
    auto next = loader->edit(ctx.bundle(), op, *body, entity_origin(ctx, random));
    if (!next) return refused(next.error());
    if (next->dead) {
        auto end = detail::plan_discard(ctx, body->id);
        if (!end) return refused(OperationFault::unsupported);
        Plan plan{true, op.value};
        plan.apply = [&ctx, op, end = std::move(*end)] {
            const CommandActorLevel scope(ctx, op.target.level);
            end();
        };
        return plan;
    }
    // A rider follows its vehicle.
    if (ctx.vehicle_of(body->id).value) next->body.position = body->position;
    if (const auto fault = admission(ctx, next->body); fault != OperationFault::none) return refused(fault);
    if (!ctx.can_refer(next->body)) return refused(OperationFault::unsupported);
    Plan plan{true, op.value};
    plan.apply = [&ctx, op, next = std::make_shared<Entity>(std::move(next->body))] {
        const CommandActorLevel scope(ctx, op.target.level);
        const auto id = op.target.id;
        const auto to = next->position;
        const auto fallen = next->fall_distance;
        next->position = ctx.peek_entity(id)->position;
        const bool moves = to != next->position;
        *ctx.entity(id) = std::move(*next);
        if (!moves) return;
        relocate(ctx, id, to);
        ctx.entity(id)->fall_distance = fallen;
    };
    return plan;
}

Planned summon(RuleContext& ctx, const SummonData& op) {
    const auto* loader = ctx.entity_loader();
    if (!loader) return refused(OperationFault::unsupported);
    if (!ctx.chunk_generation(chunk_of(block_of(op.at)))) return refused(OperationFault::unloaded);
    auto random = std::make_shared<LevelRandom>(ctx.preview_level_random());
    auto loaded = loader->summon(ctx.bundle(), op, entity_origin(ctx, *random));
    if (!loaded) return refused(loaded.error());
    // The official servers report a stack of nothing as summoned, too.
    if (loaded->empty()) return Plan{true, 1};
    // Only a plain summon draws the look of a new sheep.
    if (auto& lead = loaded->front().body; lead.kind == EntityKind::sheep && op.data == std::string_view("\x0a\0", 2)) {
        const auto biome = ctx.bundle().protocol == 772 ? ctx.biome_at(block_of(op.at)) : std::string_view{};
        lead.animal().wool_color = animal::coat(random->next_int(animal::coat_draws),
                                                biome.empty() ? AnimalVariant::temperate : animal::climate_variant(biome));
    }
    std::set<entity::Uuid> names;
    for (const auto& [body, vehicle] : *loaded)
        if (body.uuid != entity::Uuid{} && (!ctx.can_claim(body.uuid) || !names.insert(body.uuid).second))
            return refused(OperationFault::uuid);
    if (!ctx.can_spawn_linked(static_cast<unsigned>(loaded->size()))) return std::unexpected(PlacementStatus::capacity);
    if (const auto fault = admission(ctx, *loaded); fault != OperationFault::none) return refused(fault);
    Plan plan{true, 1, {}, loaded->size()};
    plan.apply = [&ctx, random, bodies = std::make_shared<std::vector<LoadedEntity>>(std::move(*loaded))] {
        ctx.random_draws([&](LevelRandom& stream) { return stream = *random, 0; });
        std::vector<EntityId> ids;
        for (auto& [body, vehicle] : *bodies) {
            // The host read every body as entity 1. Its stream begins with its own id.
            const bool seeded = std::exchange(body.seeded, false);
            body.own_random = 0;
            const auto id = body.uuid == entity::Uuid{} ? ctx.spawn_entity(body) : ctx.claim_entity(body);
            if (auto& born = *ctx.entity(id); seeded && !born.seeded) {
                born.own_random = animal::birth_random(id);
                born.seeded = true;
            }
            detail::record_spawn(ctx, id, *ctx.entity(id));
            ids.push_back(id);
            if (ids.size() == 1) continue;
            const auto hull = ids[vehicle];
            const auto& carrier = *ctx.entity(hull);
            if (const auto seat = detail::boats::seat_creature(ctx, hull, id)) (*seat)();
            else if (carrier.is_vehicle() || carrier.jockey().value || !carrier.aboard.read().seats.empty() ||
                     !detail::mounts::valid_jockey(carrier, *ctx.entity(id)) || !detail::mounts::adult(carrier)) {
                if (const auto place = detail::stacks::mount(ctx, hull, id)) (*place)();
            } else {
                ctx.entity(hull)->mob().edit_equipped().jockey = id;
                ctx.bind_vehicle(id, hull);
                ctx.relocate_entity(id, detail::mounts::jockey_seat(*ctx.entity(hull)));
            }
        }
    };
    return plan;
}
} // namespace circuit::gameplay::operation
