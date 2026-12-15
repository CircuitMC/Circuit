// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/food.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>

namespace circuit::view {
namespace {
using namespace contracts;
namespace input = server::intent;

std::uint8_t raised_shield(const Sessions::Player& p, const AvatarView& a) {
    if (!a.use || !a.use->shield || a.use->ticks - a.use->left < 5 || a.shield_wait) return 255;
    return a.use->slot == offhand_slot || a.use->slot == hotbar_first + p.held ? a.use->slot : 255;
}
} // namespace

bool Sessions::avatar_action(Player& p, const server::Intent& intent, net::Outbox&, const runtime::Engine& engine) {
    auto& client = clients_.at(p.id);
    auto& a = AvatarView::of(client.avatar);
    const bool dead = a.previous && a.previous->living.dead;
    if (const auto* command = std::get_if<input::ClientCommand>(&intent)) {
        if (!command->action && dead && a.spawn && !a.respawning) {
            a.respawning = true;
            auto eye = p.position;
            eye.y += 1.62;
            admit(CloseContainer{p.key(), eye, {}, true, client.window ? std::optional{client.window->pos} : std::nullopt}, {p.id});
            client.window.reset();
            admit(PlayerRespawn{p.key(), spawn_point(*a.spawn, engine)}, {p.id});
        }
        return true;
    }
    if (dead) return true;
    if (const auto* f = std::get_if<input::Flying>(&intent)) {
        a.flying = p.profile.game_mode == 3 || (f->flying && p.profile.game_mode == 1);
        return true;
    }
    if (const auto* swing = std::get_if<input::Swing>(&intent)) {
        if (swing->hand != 0 && swing->hand != 1) return true;
        a.charge = 0;
        if (a.swing && engine.time() - *a.swing < 4) return true;
        a.swing = engine.time();
        a.animation = swing->hand ? 3 : 0;
        return true;
    }
    if (const auto* attack = std::get_if<input::Attack>(&intent)) {
        if (p.awaiting_position || p.profile.game_mode == 3 || client.correction) return true;
        for (const auto& [id, number] : client.others) {
            if (number != attack->entity) continue;
            const auto& target = players_.at(id);
            const auto slot = raised_shield(target, AvatarView::of(clients_.at(id).avatar));
            admit(PlayerAttack{p.key(), target.key(), a.charge, slot, client.sprinting}, {p.id});
            a.charge = 0;
            break;
        }
        return true;
    }
    if (const auto* dig = std::get_if<input::Dig>(&intent); dig && dig->status == 5) {
        a.use.reset();
        return true;
    }
    const auto* use = std::get_if<input::Use>(&intent);
    if (!use || (use->hand != 0 && use->hand != 1)) return false;
    const auto slot = use->hand ? offhand_slot : static_cast<std::uint8_t>(hotbar_first + p.held);
    const auto& item = client.items[slot];
    if (item.empty()) return false;
    static const auto shield = gameplay::items::by_name("minecraft:shield").value();
    const auto* food = gameplay::food::of(item.item);
    if (!food && item.item != shield) return false;
    client.hit.reset();
    client.acknowledgements.push_back(use->sequence);
    if (p.awaiting_position || p.profile.game_mode == 3 || a.use) return true;
    if (item.item == shield) {
        if (!a.shield_wait) a.use.emplace(AvatarView::Use{item, slot, 72000, 72000, true});
        return true;
    }
    if (food->special == gameplay::food::Special::teleport && a.fruit_wait) return true;
    if (food->food() && !food->always && p.profile.game_mode == 0 && (!a.previous || a.previous->food == 20))
        return true;
    a.use.emplace(AvatarView::Use{item, slot, food->ticks, food->ticks, false});
    return true;
}

void Sessions::avatar_prepare(Player& p, const runtime::Engine&) {
    auto& client = clients_.at(p.id);
    auto& a = AvatarView::of(client.avatar);
    if (a.charge < INT32_MAX) ++a.charge;
    if (!a.use || a.use->admission) return;
    auto& use = *a.use;
    const auto& stack = client.items[use.slot];
    if (p.profile.game_mode == 3 || stack.empty() || stack.item != use.stack.item ||
        (use.slot != offhand_slot && use.slot != hotbar_first + p.held)) {
        a.use.reset();
        return;
    }
    use.stack = stack;
    if (use.left > 0) --use.left;
    if (use.shield) return;
    a.played_use = gameplay::food::use_sound(use.ticks, use.left);
    if (use.left > 0) return;
    auto eye = p.position;
    eye.y += p.sneaking ? 1.27 : 1.62;
    const auto* game = config_.data ? config_.data->game.get() : nullptr;
    using enum gameplay::food::Special;
    const auto special = gameplay::food::of(stack.item)->special;
    use.with_components = game && game->item_effects_of && (special == stew || special == potion || special == ominous);
    const auto result = commands_.admit(ConsumeItem{p.key(), use.slot, stack, p.profile.game_mode == 1, eye, use.with_components},
                                        DimensionId::overworld);
    if (!result) throw std::overflow_error("item use admission failed");
    use.admission = *result;
}
} // namespace circuit::view
