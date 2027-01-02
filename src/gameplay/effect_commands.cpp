// SPDX-License-Identifier: AGPL-3.0-only
#include "effect_commands.hpp"
#include "focus.hpp"
#include "internal.hpp"
#include "player_internal.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <format>

namespace circuit::gameplay::detail::effect_commands {
namespace {
using enchantments::Effects;
using enchantments::Party;

constexpr std::size_t limit = 1024; // waiting at once

template <class F>
void equipped(const GameData& data, const Actor& who, F f) {
    if (who.player) {
        if (who.player->avatar) player::enchanted(&data, *who.player, *who.player->avatar, [&](std::size_t, const Effects& e, int level) { f(e, level); });
        return;
    }
    const auto& body = *who.body;
    if (!data.enchantments_of || (!body.undead_family() && !equipped_kind(body.kind))) return;
    for (std::size_t i = 0; i < equipment::slot_count; ++i) {
        const auto& stack = body.undead_family() ? body.undead().loadout.get().equipment[i] : body.mob().equipped().profile.gear[i];
        if (stack.empty() || stack.components.empty()) continue;
        for (const auto& [id, level] : data.enchantments_of(stack.components, false)) {
            const auto it = data.enchantment_effects.find(id);
            if (it != data.enchantment_effects.end() && (it->second.slots & enchantments::slot_bit(static_cast<equipment::Slot>(i)))) f(it->second, level);
        }
    }
}

void queue(RuleContext& ctx, const enchantments::Script& script, int level, const Actor& owner, const Actor& target) {
    auto* waiting = ctx.effect_commands();
    if (!waiting) return;
    const auto id = owner.uuid();
    enchantments::ScriptCall call{level, id, "player", 0.6f, 1.8f, [&] { return ctx.random_float(); }};
    if (target.body) {
        const auto box = entity_box(*target.body);
        call.category = focus::monster(*target.body) ? "hostile" : "neutral";
        call.width = static_cast<float>(box.max_x - box.min_x);
        call.height = static_cast<float>(box.max_y - box.min_y);
    }
    for (auto& line : script(call)) {
        if (waiting->size() >= limit) return;
        waiting->push_back({std::format("execute as {} at @s run {}", target.uuid(), line), ctx.dimension(), contracts::block_of(target.at())});
    }
}
} // namespace

std::string Actor::uuid() const { return player ? contracts::uuid_text(player->player.hi, player->player.lo) : body->uuid.text(); }
contracts::Vec3 Actor::at() const { return player ? player->avatar->position : body->position; }
std::string_view Actor::kind() const { return player ? "minecraft:player" : entity_kind_name(body->kind); }

void after_attack(RuleContext& ctx, Actor attacker, Actor victim, std::string_view damage_type) {
    const auto* data = ctx.data();
    if (!data || !data->enchantment_commands) return;
    const std::function<float()> draw = [&] { return ctx.random_float(); };
    enchantments::DamageContext test{damage_type, true, victim.kind(), attacker.kind(), attacker.kind(), 0, &draw};
    for (const auto side : {Party::victim, Party::attacker}) {
        const auto& owner = side == Party::victim ? victim : attacker;
        equipped(*data, owner, [&](const Effects& effects, int level) {
            test.level = level;
            for (const auto& event : effects.attack_scripts)
                if (event.enchanted == side && (!event.requirement || event.requirement->matches(test)))
                    queue(ctx, event.script, level, owner, event.affected == Party::victim ? victim : attacker);
        });
    }
}

void each_tick(RuleContext& ctx, std::span<const EntityId> bodies) {
    const auto* data = ctx.data();
    if (!data || !data->enchantment_commands) return;
    const auto run = [&](const Actor& who) {
        equipped(*data, who, [&](const Effects& effects, int level) {
            for (const auto& script : effects.tick) queue(ctx, script, level, who, who);
        });
    };
    for (const auto& presence : ctx.presences())
        if (const auto* inv = ctx.peek_player(presence.player); inv && inv->avatar && !inv->avatar->living.dead) run(Actor{*inv});
    for (const auto id : bodies)
        if (const auto* body = ctx.peek_entity(id)) run(Actor{*body});
}
} // namespace circuit::gameplay::detail::effect_commands
