// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/enchantment_names.hpp>
#include <algorithm>

namespace circuit::gameplay {
std::optional<std::uint32_t> enchantment_id(const GameData& data, const std::string& name) {
    if (!data.enchanted || !data.enchantments_of) return {};
    const auto sample = data.enchanted({{name, 1}});
    if (!sample) return {};
    const auto found = data.enchantments_of(*sample, false);
    return found.size() == 1 ? std::optional{found.front().first} : std::nullopt;
}

std::optional<std::int32_t> enchantment_limit(const GameData& data, const std::string& name) {
    const auto id = enchantment_id(data, name);
    const auto rules = id ? data.enchantment_rules.find(*id) : data.enchantment_rules.end();
    return rules == data.enchantment_rules.end() ? std::nullopt : std::optional{rules->second.max_level};
}
} // namespace circuit::gameplay

namespace circuit::gameplay::operation {
using namespace contracts;
namespace {
struct Hand {
    bool living{};
    ItemStack stack{};
};

Hand hand_of(const Entity& e) {
    if (e.undead_family()) return {true, e.undead().loadout.get().equipment[0]};
    if (e.kind == EntityKind::ender_dragon) return {true};
    if (animal_species(e.kind) || e.fish_family() || e.kind == EntityKind::endermite) return {true};
    if (!e.has_ground_body()) return {};
    // Spiders and creepers keep no item, nor does any animal here.
    if (e.spider_or_creeper()) return {true};
    return {true, e.mob().equipped().profile.gear[0]};
}

void hold(RuleContext& ctx, EntityId id, const ItemStack& stack) {
    auto& e = *ctx.entity(id);
    if (e.undead_family()) {
        auto profile = e.undead().loadout.get();
        profile.equipment[0] = stack;
        if (!e.undead().loadout.set(std::move(profile))) throw std::logic_error("enchanted item changed after planning");
    } else e.mob().edit_equipped().profile.gear[0] = stack;
}
} // namespace

Planned enchant(RuleContext& ctx, const EnchantAction& op) {
    const auto* data = ctx.data();
    const auto named = data && data->with_enchantments ? enchantment_id(*data, op.enchantment) : std::nullopt;
    if (!named) return std::unexpected(PlacementStatus::unavailable);
    const auto id = *named;
    const auto rules = data->enchantment_rules.find(id);
    if (rules == data->enchantment_rules.end()) return std::unexpected(PlacementStatus::unavailable);
    const auto excludes = [&](std::uint32_t a, std::uint32_t b) {
        const auto entry = data->enchantment_rules.find(a);
        return entry != data->enchantment_rules.end() && std::ranges::binary_search(entry->second.exclusive, b);
    };
    struct Change {
        BoundActor target;
        std::uint8_t slot{};
        ItemStack stack;
    };
    auto changes = std::make_shared<std::vector<Change>>();
    auto fault = OperationFault::enchant_entity;
    std::vector<double> held; // the refused item, which the reply names
    for (const auto& target : op.targets) {
        const CommandActorLevel scope(ctx, target.level);
        Hand hand;
        std::uint8_t slot{};
        if (const auto* body = find_body(ctx, target)) hand = hand_of(*body);
        else if (const auto* user = find_user(ctx, target)) {
            slot = static_cast<std::uint8_t>(hotbar_first + user->avatar->held);
            hand = {true, user->slots[slot]};
        } else return refused(OperationFault::missing);
        if (!hand.living) { fault = OperationFault::enchant_entity; continue; }
        if (hand.stack.empty()) { fault = OperationFault::enchant_empty; continue; }
        auto levels = data->enchantments_of(hand.stack.components, false);
        const bool fits = std::ranges::binary_search(rules->second.supported, hand.stack.item) &&
            std::ranges::none_of(levels, [&](const auto& e) { return e.first == id || excludes(id, e.first) || excludes(e.first, id); });
        if (!fits) {
            fault = OperationFault::enchant_item;
            held = {double(hand.stack.item)};
            continue;
        }
        // Level zero succeeds and leaves the stack without the enchantment.
        if (op.level > 0) {
            levels.insert(std::ranges::lower_bound(levels, id, {}, [](const auto& e) { return e.first; }), {id, op.level});
            auto patch = data->with_enchantments(hand.stack.components, false, levels, false,
                                                 data->repair_cost_of ? data->repair_cost_of(hand.stack.components) : 0);
            if (!patch) return std::unexpected(PlacementStatus::unavailable);
            hand.stack.components = std::move(*patch);
        }
        changes->push_back({target, slot, std::move(hand.stack)});
    }
    if (changes->empty()) {
        auto plan = refused(fault, std::move(held));
        plan.work = op.targets.size();
        return plan;
    }
    Plan plan{true, static_cast<std::int32_t>(changes->size()), {0, {double(rules->second.max_level)}}, op.targets.size()};
    plan.apply = [&ctx, changes] {
        for (const auto& change : *changes) {
            const CommandActorLevel scope(ctx, change.target.level);
            if (change.target.id.value) {
                hold(ctx, change.target.id, change.stack);
                continue;
            }
            auto& user = ctx.player({change.target.high, change.target.low});
            user.slots[change.slot] = change.stack;
            detail::record_slot(ctx, user, change.slot);
        }
    };
    return plan;
}
} // namespace circuit::gameplay::operation
