// SPDX-License-Identifier: AGPL-3.0-only
#include "flower_pot_use.hpp"
#include "statistics.hpp"
#include "sensor.hpp"
#include "cake.hpp"
#include "container_use.hpp"
#include "internal.hpp"
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rng.hpp>

namespace circuit::gameplay {
namespace flower_pot {

std::optional<std::uint16_t> contents(BlockState s) {
    if (!s.is(BlockType::other)) return {};
    const auto type = registry::block_of(s.registry_state());
    if (!type) return {};
    auto name = registry::game_name(*type);
    if (name == "flower_pot") return 0;
    if (!name.starts_with("potted_")) return {};
    name.remove_prefix(7);
    if (name == "azalea_bush") return items::azalea;
    if (name == "flowering_azalea_bush") return items::flowering_azalea;
    return items::by_name("minecraft:" + std::string(name));
}

std::optional<BlockState> state(std::string_view release, std::uint16_t plant) {
    std::string name = "flower_pot";
    if (plant) {
        const auto* item = items::info(plant);
        if (!item || !item->name.starts_with("minecraft:")) return {};
        name = "potted_" + std::string(item->name.substr(10));
        if (plant == items::azalea || plant == items::flowering_azalea) name += "_bush";
    }
    const auto id = registry::find_block(release, name);
    if (!id) return {};
    return BlockState::registered(registry::block(*id).default_state);
}

} // namespace flower_pot

std::optional<contracts::Result<std::function<void()>>> detail::flower_pot_use(
    RuleContext& ctx, const contracts::PlayerUse& use, const PlayerInventory& inv,
    BlockState block, const AvatarPoses* poses, std::uint64_t admission) {
    using contracts::ErrorCode;
    const auto plant = flower_pot::contents(block);
    if (!plant) return {};
    if (!cake::active(ctx, use, inv)) return std::unexpected(ErrorCode::not_usable);
    if (!(use.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    const auto& avatar = *inv.avatar;
    const auto selected = static_cast<std::uint8_t>(contracts::hotbar_first + avatar.held);
    if (use.sneaking && (!inv.slots[selected].empty() || !inv.slots[contracts::offhand_slot].empty())) return {};
    const auto& held = inv.slots[use.slot];
    const auto release = ctx.bundle().schema.content_release;
    const auto filled = held.empty() ? std::nullopt : flower_pot::state(release, held.item);
    if (filled) {
        if (*plant || use.cooling) return std::unexpected(ErrorCode::not_usable);
        return [&ctx, use, pot = *filled] {
            set_block(ctx, use.pos, pot);
            vibration::block(ctx, vibration::Event::block_change, use.pos, use.player);
            statistics::award(ctx, ctx.player(use.player), "minecraft:pot_flower");
            if (use.survival) {
                auto& inventory = ctx.player(use.player);
                auto& hand = inventory.slots[use.slot];
                if (!--hand.count) hand = {};
                record_slot(ctx, inventory, use.slot);
            }
        };
    }
    // Only the ordinary main-hand interaction removes the plant. A
    // different plant cannot swap it and a full hand keeps its item.
    if (!*plant || use.slot != selected) return std::unexpected(ErrorCode::not_usable);
    const auto empty = flower_pot::state(release, 0);
    if (!empty) return std::unexpected(ErrorCode::unsupported);
    const ItemStack recovered{*plant, 1};
    auto origin = avatar.position;
    if (!held.empty() && !player_has_room(inv, recovered, selected)) {
        if (!poses || !ctx.final_ids() || !ctx.can_spawn_linked(1))
            return std::unexpected(ErrorCode::counter_overflow);
        const auto pose = poses->get(use.player).pose.id();
        origin.y += player::tall(pose == 3 || pose == 1 || pose == 4 ? .4f : pose == 5 ? 1.27f : 1.62f, pose);
        origin.y -= .3f;
        if (!entity_level(ctx, origin.y) || !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(origin))))
            return std::unexpected(ErrorCode::out_of_bounds);
    }
    return [&ctx, use, selected, recovered, origin, admission, pot = *empty, yaw = avatar.yaw, pitch = avatar.pitch] {
        auto& inventory = ctx.player(use.player);
        auto& hand = inventory.slots[selected];
        if (hand.empty()) {
            hand = recovered;
            record_slot(ctx, inventory, selected);
        } else if (auto extra = add_to_player(ctx, inventory, recovered, selected); !extra.empty()) {
            const auto seed = Rng::derive_seed({ctx.now(), admission, use.player.hi, use.player.lo, recovered.item});
            drop_from_hand(ctx, origin, yaw, pitch, seed, std::move(extra));
        }
        set_block(ctx, use.pos, pot);
        vibration::block(ctx, vibration::Event::block_change, use.pos, use.player);
    };
}

} // namespace circuit::gameplay
