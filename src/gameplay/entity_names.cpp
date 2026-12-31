// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include <circuit/contracts/instrument.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::gameplay::detail {

// A valid egg can be unnamed. The caller must already have resolved any
// entity_data field before counting it among the supported components.
std::optional<contracts::ComponentPatch> animal_item_name(const ItemStack& item, int protocol, bool configured_egg) {
    if (item.empty() || item.damage || item.count > items::max_stack(item)) return {};
    const auto& patch = item.components;
    if (patch.empty()) return contracts::ComponentPatch{};
    const auto removed = contracts::removes_use_cooldown(patch);
    if (patch.protocol() != protocol || patch.removed().size() != static_cast<std::size_t>(removed)) return {};
    const auto fields = patch.added();
    std::size_t allowed = 0;
    if (!fields.empty() && fields.front().type == 0) {
        const auto& tag = fields.front().value;
        if (tag.empty() || tag.front() != std::byte{10}) return {};
        ++allowed;
    }
    contracts::ComponentPatch name;
    if (allowed < fields.size() && fields[allowed].type == AnimalName::custom_name) {
        const auto& field = fields[allowed++];
        name = contracts::ComponentPatch::make(protocol, {field}, {}, {});
        if (!AnimalName::valid_text(name)) return {};
        protocol::Reader in(field.value);
        const auto node = protocol::nbt::read_network(in);
        if (!node || protocol::nbt::canonical(*node) != *node) return {};
    }
    if (!removed && contracts::use_cooldown(patch)) ++allowed;
    if (configured_egg) ++allowed;
    if (allowed != fields.size()) return {};
    return name;
}

contracts::Result<std::function<void()>> plan_name_tag(RuleContext& ctx, contracts::PlayerKey player,
                                                       std::uint8_t slot, const Entity& target,
                                                       const ItemStack& held, bool creative) {
    const auto name = animal_item_name(held, ctx.bundle().protocol);
    // A plain tag still counts as a hand interaction with the unemployed
    // villager and the untamed horse in progress/interaction_items.
    if (name && held.components.empty() &&
        ((target.kind == EntityKind::villager && !target.resident().sleeping &&
          target.resident().profile.data.job == contracts::Profession::none) ||
         (target.kind == EntityKind::horse && !std::get<contracts::MountData>(target.mob().equipped().profile.data).tame)))
        return [] {};
    if (!name || name->empty()) return std::unexpected(contracts::ErrorCode::not_usable);
    auto next = target;
    auto traits = next.animal_traits();
    if (animal_species(next.kind) && !traits.persistent) {
        traits.persistent = true;
        if (!next.set_animal_traits(traits)) return std::unexpected(contracts::ErrorCode::not_usable);
    }
    if (next.fish_family()) next.fish().persistent = true;
    if (next.has_ground_body()) next.hostile_mob().persistent = true;
    if (next.undead_family()) next.undead().persistent = true;
    if (!next.set_animal_name(*name, target.animal_name_visible(),
                              !next.fish_family() && !next.undead_family() && !next.has_ground_body()))
        return std::unexpected(contracts::ErrorCode::not_usable);
    const bool changed = target != next;
    return [&ctx, player, slot, next = std::move(next), changed, creative] {
        if (changed) *ctx.entity(next.id) = next;
        // Repeating the same label still spends one tag in survival.
        if (creative) return;
        auto& inventory = ctx.player(player);
        auto& stack = inventory.slots[slot];
        if (!--stack.count) stack = {};
        record_slot(ctx, inventory, slot);
    };
}

} // namespace circuit::gameplay::detail
