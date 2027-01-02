// SPDX-License-Identifier: AGPL-3.0-only
// The writes of `/attribute` (commands/talk_attributes).
#include "world_operation.hpp"
#include <circuit/gameplay/creature_attributes.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>

namespace circuit::gameplay::operation {
using namespace contracts;

namespace {
Planned creature(RuleContext& ctx, const SetAttribute& op, const Entity& body) {
    using enum SetAttribute::Write;
    if (!body.living_body()) return refused(OperationFault::attribute_entity);
    const auto protocol = ctx.bundle().protocol;
    const auto own = own_attribute(body, op.attribute, protocol);
    if (!own) return refused(OperationFault::attribute_none);
    auto next = std::make_shared<Entity>(body);
    if (op.write == base_set || op.write == base_reset) {
        if (!write_base(*next, op.attribute, op.write == base_set ? std::optional(op.amount) : std::nullopt))
            return refused(OperationFault::full);
    } else {
        const auto now = read_attribute(body, op.attribute, protocol, ctx.data());
        const bool present = std::ranges::contains(now->modifiers, op.modifier, &AttributeModifier::id);
        const auto& saved = body.saved_attributes();
        if (op.write == modifier_add) {
            if (present) return refused(OperationFault::modifier_present);
            auto list = saved.with_modifier(op.attribute, {op.modifier, op.amount, op.operation, false});
            if (!list || !write_attributes(*next, std::move(*list))) return refused(OperationFault::full);
        } else {
            if (!present) return refused(OperationFault::modifier_none);
            const auto* entry = saved.find(op.attribute);
            const auto it = entry ? std::ranges::find(entry->modifiers, op.modifier, &AttributeModifier::id) : decltype(entry->modifiers.begin()){};
            // An effect, a bonus or an item that gives it is still there.
            if (!entry || it == entry->modifiers.end() || it->derived) return refused(OperationFault::unsupported);
            if (!write_attributes(*next, saved.without_modifier(op.attribute, op.modifier))) return refused(OperationFault::full);
        }
    }
    Plan plan{true, 1};
    if (op.write == base_reset) plan.reply.numbers = {own_attribute(*next, op.attribute, protocol).value_or(*own)};
    plan.apply = [&ctx, target = op.target, next] {
        const CommandActorLevel scope(ctx, target.level);
        if (creature_size(*next) > 1.f) ctx.scaled_body();
        *ctx.entity(target.id) = std::move(*next);
    };
    return plan;
}
} // namespace

Planned set_attribute(RuleContext& ctx, const SetAttribute& op) {
    using enum SetAttribute::Write;
    const CommandActorLevel scope(ctx, op.target.level);
    if (const auto* body = find_body(ctx, op.target)) return creature(ctx, op, *body);
    const auto* user = find_user(ctx, op.target);
    if (!user) return refused(OperationFault::missing);
    const auto attribute = attributes::by_key(op.attribute);
    if (!attribute || !attributes::available(*attribute, ctx.bundle().protocol)) return refused(OperationFault::attribute_none);

    auto next = std::make_shared<LivingState>(user->avatar->living);
    auto& saved = next->attributes;
    const auto change = [&](std::optional<SavedAttributes> list) {
        if (list) saved = std::move(*list);
        return list.has_value();
    };
    if (op.write == base_set || op.write == base_reset) {
        if (!change(saved.with_base(op.attribute, op.write == base_set ? std::optional(op.amount) : std::nullopt)))
            return refused(OperationFault::full);
    } else {
        const auto name = living::modifier_name(op.modifier);
        const auto current = player::attributes(*user, ctx.data())[static_cast<std::size_t>(*attribute)].modifiers;
        const bool present = std::ranges::contains(current, name, &attributes::Modifier::id);
        if (op.write == modifier_add) {
            if (present) return refused(OperationFault::modifier_present);
            if (!change(saved.with_modifier(op.attribute, {op.modifier, op.amount, op.operation, false})))
                return refused(OperationFault::full);
        } else {
            if (!present) return refused(OperationFault::modifier_none);
            const auto before = saved;
            saved = saved.without_modifier(op.attribute, op.modifier);
            bool found = saved != before;
            for (auto& worn : next->worn)
                if (worn.attribute == *attribute && !worn.silent && worn.modifier.id == name) found = worn.silent = true;
            // What an effect, an enchantment or the kind of an item gives is
            // not stored and cannot be taken away.
            if (!found) return refused(OperationFault::unsupported);
        }
    }
    Plan plan{true, 1};
    if (op.write == base_reset) plan.reply.numbers = {attributes::base(*attribute)};
    plan.apply = [&ctx, target = op.target, next] {
        const CommandActorLevel scope(ctx, target.level);
        auto& player = ctx.player({target.high, target.low});
        living::finish_tick(*next); // a lower maximum cuts at once
        player.avatar->living = std::move(*next);
        player.profile.enter();
    };
    return plan;
}
} // namespace circuit::gameplay::operation
