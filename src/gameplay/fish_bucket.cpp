// SPDX-License-Identifier: AGPL-3.0-only
#include "fish_bucket.hpp"
#include "sensor.hpp"
#include "fish_spawn.hpp"
#include "creeper.hpp"
#include "internal.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/rng.hpp>
#include <circuit/contracts/game_mode.hpp>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using contracts::ErrorCode;
using contracts::TraceKind;
using contracts::Vec3;

struct Exchange {
    Collection use;
    std::uint8_t selected;
    Vec3 origin;
    float yaw, pitch;
    ItemStack output;
    bool overflow;

    void apply(RuleContext& ctx, bool capture) const {
        auto& inventory = ctx.player(use.player);
        if (!use.survival) {
            // Each creative capture supplies a new result if it fits.
            // Full inventories still capture the fish without a drop.
            if (capture) (void)add_to_player(ctx, inventory, output, selected);
            return;
        }
        auto rest = exchange_container(ctx, inventory, use.slot, selected, output);
        if (!rest.empty()) {
            const auto seed = Rng::derive_seed({ctx.now(), use.admission, use.player.hi, use.player.lo, output.item});
            drop_from_hand(ctx, origin, yaw, pitch, seed, std::move(rest));
        }
    }
};

std::optional<Exchange> exchange(RuleContext& ctx, Collection use, ItemStack output) {
    const auto* inv = ctx.peek_player(use.player);
    if (!inv || !inv->avatar) return {};
    const auto& a = *inv->avatar;
    if (a.sleeping_at || a.awaiting_credits || a.living.dead || a.living.health <= 0 ||
        a.dimension != ctx.dimension() || a.held > 8 || use.survival != survival_like(a.game_mode) ||
        (!use.survival && a.game_mode != 1)) return {};
    const auto selected = static_cast<std::uint8_t>(contracts::hotbar_first + a.held);
    if (use.slot != selected && use.slot != contracts::offhand_slot) return {};
    const bool overflow = use.survival && inv->slots[use.slot].count > 1 && !player_has_room(*inv, output, selected);
    const Vec3 origin{use.eye.x, use.eye.y - .3f, use.eye.z};
    if (overflow && (!ctx.world().contains_position_y(origin.y) ||
                     !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(origin))))) return {};
    return Exchange{use, selected, origin, a.yaw, a.pitch, std::move(output), overflow};
}
}

ContainerPlan plan_capture(RuleContext& ctx, Collection use, const Entity& fish) {
    const auto* data = ctx.data();
    const bool amphibian = bucket_amphibian(fish.kind);
    if (!data || fish.returns) return std::unexpected(ErrorCode::not_usable);
    if (amphibian) {
        if (!data->fill_amphibian_bucket || !(fish.mob().health > 0.f)) return std::unexpected(ErrorCode::not_usable);
    } else if (!data->fill_fish_bucket || !fish.fish_family() || !fish.supports_fish(ctx.bundle()) ||
               fish.fish().health <= 0) return std::unexpected(ErrorCode::not_usable);
    const auto output = amphibian ? data->fill_amphibian_bucket(fish) :
        data->fill_fish_bucket(fish.kind, fish.fish(), fish.animal_name());
    if (!output || output->count != 1 || fish_bucket_kind(output->item) != fish.kind)
        return std::unexpected(ErrorCode::not_usable);
    auto delivery = exchange(ctx, use, *output);
    if (!delivery || (delivery->overflow && (!ctx.final_ids() || !ctx.can_spawn_linked(1))))
        return std::unexpected(ErrorCode::not_usable);
    const auto cue = fish.kind == EntityKind::axolotl ? TraceKind::axolotl_captured :
                     fish.kind == EntityKind::tadpole ? TraceKind::tadpole_captured : TraceKind::fish_captured;
    const bool silent = amphibian ? fish.mob().silent : fish.fish().silent;
    return [&ctx, id = fish.id, at = fish.position, silent, cue, delivery = std::move(*delivery),
            owner = use.player, filled = *output] {
        ctx.credit(owner, {"minecraft:filled_bucket", {}, contracts::block_of(at), filled});
        projectile_sound(ctx, cue, id, at, silent ? 0.f : 1.f);
        delivery.apply(ctx, true);
        ctx.record(TraceKind::entity_removed, contracts::block_of(at), id.value,
                   static_cast<std::uint64_t>(RemovalReason::picked_up));
        ctx.remove_entity(id);
    };
}

std::optional<FishRelease> prepare_release(RuleContext& ctx, const ItemStack& held, BlockPos cell) {
    const auto kind = fish_bucket_kind(held.item);
    const auto* data = ctx.data();
    if (!kind || !data || ctx.bundle().rules->id != contracts::portal_rules)
        return {};
    Entity fish{*kind};
    fish.position = {cell.x + .5, static_cast<double>(cell.y), cell.z + .5};
    if (bucket_amphibian(*kind)) {
        if (!data->load_amphibian_bucket || !data->load_amphibian_bucket(held, fish) || fish.kind != *kind ||
            !fish.supports_animal_name(ctx.bundle()) || entity_payload_fault(fish)) return {};
        return FishRelease{std::move(fish), 0};
    }
    if (!data->load_fish_bucket) return {};
    EntityKind decoded{};
    contracts::ComponentPatch name;
    std::uint32_t missing{};
    if (!data->load_fish_bucket(held, decoded, fish.fish(), name, missing) || decoded != *kind ||
        !fish.fish().from_bucket || !fish.fish().valid(fish_species(*kind)) ||
        !fish.set_animal_name(std::move(name), false) || !fish.supports_animal_name(ctx.bundle()) ||
        !fish.supports_fish(ctx.bundle()))
        return {};
    return FishRelease{std::move(fish), missing};
}

void release_fish(RuleContext& ctx, FishRelease release, contracts::PlayerKey player) {
    auto& [body, missing] = release;
    if (bucket_amphibian(body.kind)) {
        const auto saved = body.mob().equipped().profile;
        prepare_hostile_mob(ctx, body);
        auto& m = body.mob();
        auto& profile = m.edit_equipped().profile;
        profile.age = saved.age;
        profile.data = saved.data;
        const auto yaw = ctx.random_float() * 360.f;
        m.head_yaw = m.yaw = yaw >= 180.f ? yaw - 360.f : yaw;
    } else {
        prepare_fish(ctx, body, missing);
        auto& f = body.fish();
        const auto yaw = ctx.random_float() * 360.f;
        f.head_yaw = f.yaw = yaw >= 180.f ? yaw - 360.f : yaw;
    }
    const auto id = ctx.spawn_entity(body);
    record_spawn(ctx, id, body);
    ctx.record(TraceKind::fish_released, contracts::block_of(body.position), player.hi, player.lo, id.value);
    vibration::block(ctx, vibration::Event::entity_place, contracts::block_of(body.position), player);
}

ContainerPlan plan_release(RuleContext& ctx, Collection use, const ItemStack& held, BlockPos cell) {
    auto release = prepare_release(ctx, held, cell);
    if (!release) return std::unexpected(ErrorCode::not_usable);
    auto delivery = exchange(ctx, use, {items::bucket, 1});
    if (!delivery || !ctx.final_ids() || !ctx.can_spawn_linked(1u + delivery->overflow))
        return std::unexpected(ErrorCode::not_usable);
    const bool hot = ctx.dimension() == contracts::DimensionId::the_nether;
    const auto evaporation = contracts::ContainerUseEvent{
        contracts::ContainerUse::evaporate, use.slot, {cell.x + .5, cell.y + .5, cell.z + .5}}.payload(cell);
    if (hot && !evaporation) return std::unexpected(ErrorCode::out_of_reach);
    return [&ctx, release = std::move(*release), delivery = std::move(*delivery), cell, hot, evaporation] {
        const auto player = delivery.use.player;
        if (hot) ctx.record(TraceKind::container_use, cell, player.hi, player.lo, *evaporation);
        else if (!pour_fluid(ctx, cell, false)) throw std::logic_error("fish bucket lost its destination");
        release_fish(ctx, release, player);
        delivery.apply(ctx, false);
    };
}
} // namespace circuit::gameplay::detail
