// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "mount.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/entity_loader.hpp>
#include <circuit/gameplay/population_traits.hpp>
#include <set>

// `summon` with data. The host reads the bodies, the rules place them.
namespace circuit::gameplay::operation {
using namespace contracts;

Planned summon(RuleContext& ctx, const SummonData& op) {
    const auto* loader = ctx.entity_loader();
    if (!loader) return refused(OperationFault::unsupported);
    if (!ctx.chunk_generation(chunk_of(block_of(op.at)))) return refused(OperationFault::unloaded);
    auto random = std::make_shared<LevelRandom>(ctx.preview_level_random());
    auto loaded = (*loader)(ctx.bundle(), op, {ctx.dimension(), ctx.now(), [&](std::int32_t bound) { return random->next_int(bound); }});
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
    // Seats are taken in the order of the data.
    for (std::size_t i = 1; i < loaded->size(); ++i) {
        const auto& hull = (*loaded)[loaded->at(i).vehicle].body;
        std::size_t before{};
        for (std::size_t j = 1; j < i; ++j) before += (*loaded)[j].vehicle == loaded->at(i).vehicle;
        const bool fits = hull.is_vehicle() ? detail::boats::seats_another(hull, loaded->at(i).body, before) :
            !before && detail::mounts::valid_jockey(hull, loaded->at(i).body);
        if (!fits) return refused(OperationFault::unsupported);
    }
    Plan plan{true, 1, {}, loaded->size()};
    plan.apply = [&ctx, random, bodies = std::make_shared<std::vector<LoadedEntity>>(std::move(*loaded))] {
        ctx.random_draws([&](LevelRandom& stream) { return stream = *random, 0; });
        std::vector<EntityId> ids;
        for (const auto& [body, vehicle] : *bodies) {
            const auto id = body.uuid == entity::Uuid{} ? ctx.spawn_entity(body) : ctx.claim_entity(body);
            detail::record_spawn(ctx, id, *ctx.entity(id));
            ids.push_back(id);
            if (ids.size() == 1) continue;
            const auto hull = ids[vehicle];
            if (ctx.entity(hull)->is_vehicle()) {
                if (const auto seat = detail::boats::seat_creature(ctx, hull, id)) (*seat)();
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
