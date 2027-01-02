// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/player.hpp>

namespace circuit::gameplay::player {
[[nodiscard]] Attributes attributes(const PlayerInventory&, const GameData*, const contracts::ItemStack* hand);

// Takes over the attribute modifiers of the items in the equipment slots.
void wear(const PlayerInventory&, PlayerAvatar&, const GameData*);

template <class F>
void enchanted(const GameData* data, const PlayerInventory& inv, const PlayerAvatar& p, F f, const contracts::ItemStack* hand = nullptr) {
    if (!data || !data->enchantments_of) return;
    for (std::size_t i = 0; i < equipment::slot_count; ++i) {
        const auto slot = static_cast<equipment::Slot>(i);
        const auto& stack = hand && slot == equipment::Slot::mainhand ? *hand : inv.slots[equipment::inventory_slot(slot, p.held)];
        if (stack.empty()) continue;
        for (const auto& [id, level] : data->enchantments_of(stack.components, false)) {
            const auto it = data->enchantment_effects.find(id);
            if (it != data->enchantment_effects.end() && (it->second.slots & enchantments::slot_bit(slot)))
                f(i, it->second, level);
        }
    }
}

// The immediate projectile, the attacker and a damage predicate's
// entity type are distinct. Only a resolved living source sets a clock.
struct LivingSource {
    entity::Uuid id{};
    bool human{};
    std::string_view kind{};
    damage::Change armor_adjustment{};
    bool smash{};

    static LivingSource player(contracts::PlayerKey key) noexcept { return {{key.hi, key.lo}, true}; }
    static LivingSource mob(entity::Uuid id, std::string_view kind = {}) noexcept { return {id, false, kind}; }
    static LivingSource shooter(RuleContext& ctx, contracts::PlayerKey key) {
        if (key != contracts::PlayerKey{} && ctx.presence_of(key)) return player(key);
        return {};
    }
};

living::Hit hit(RuleContext&, PlayerInventory&, PlayerAvatar&, Harm, float amount, bool direct = false, double fall_distance = 0,
                std::optional<contracts::BlockPos> source = {}, std::string_view projectile_owner = {},
                LivingSource actor = {});
// Whether a wound without a source would land now. Nothing changes.
[[nodiscard]] bool vulnerable(RuleContext&, const PlayerInventory&, const PlayerAvatar&, Harm, float amount);
// The slot of a raised shield between the player and a point.
[[nodiscard]] std::optional<std::uint8_t> guard_against(RuleContext&, const PlayerInventory&, contracts::Vec3 from);
// The wear of a shield that stops a wound of this strength.
void wear_guard(RuleContext&, PlayerInventory&, std::uint8_t slot, float amount);
void damage_slot(RuleContext&, PlayerInventory&, std::uint8_t slot, std::int32_t amount);
std::int32_t wear(RuleContext&, const contracts::ItemStack&, std::int32_t amount);
bool can_crit(RuleContext&, const PlayerAvatar&);
} // namespace circuit::gameplay::player
