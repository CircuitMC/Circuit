// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "../gameplay/player_spawn.hpp"
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/bow.hpp>
#include <circuit/gameplay/food.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rng.hpp>
#include <circuit/gameplay/throwable.hpp>
#include <algorithm>
#include <cmath>
#include <utility>

namespace circuit::view {
namespace {
using namespace contracts;
namespace input = server::intent;

std::uint8_t raised_shield(const Sessions::Player& p, const AvatarView& a) {
    if (!a.use || !a.use->shield || a.use->ticks - a.use->left < 5 || a.shield_wait) return 255;
    if (a.cooldowns.blocks(a.use->stack)) return 255;
    return a.use->slot == offhand_slot || a.use->slot == hotbar_first + p.held ? a.use->slot : 255;
}
} // namespace

bool Sessions::request_respawn(Player& p, const runtime::Engine& engine) {
    auto& a = *clients_.at(p.id).avatar;
    const auto& point = a.previous->respawn;
    if (point && gameplay::detail::can_load_spawn(bundle_, *point)) {
        const auto dim = point->dimension;
        const auto at = point->position;
        if (!projects(dim)) return false;
        // Only the committed simulation decides if a point is blocked.
        // Load the column first, including neighbours for a bed or anchor.
        const auto ready = [&](int dx, int dz) {
            const BlockPos cell{at.x + dx, std::clamp(at.y, bundle_.shape(dim).min_y,
                bundle_.shape(dim).min_y + bundle_.shape(dim).height - 1), at.z + dz};
            return !within_border(cell) || static_cast<bool>(engine.block(dim, cell));
        };
        const bool loaded = point->forced ? ready(0, 0) :
            ready(-2, -2) && ready(-2, 2) && ready(2, -2) && ready(2, 2);
        if (!loaded) {
            if (a.waiting_for_spawn || next_ticket_ >= INT32_MAX) return false;
            const AddTicket load{static_cast<std::uint32_t>(next_ticket_), chunk_of(at), 0, TicketType::post_teleport, 32, 5};
            if (!commands_.admit(load, dim)) return false;
            ++next_ticket_;
            a.waiting_for_spawn = engine.time();
            return true;
        }
    }
    a.waiting_for_spawn.reset();
    admit(PlayerRespawn{p.key(), spawn_point(*a.spawn, engine)}, {p.id});
    return true;
}

bool Sessions::avatar_action(Player& p, const server::Intent& intent, net::Outbox& out, const runtime::Engine& engine) {
    auto& client = clients_.at(p.id);
    auto& a = AvatarView::of(client.avatar);
    const bool dead = a.previous && a.previous->living.dead;
    if (std::holds_alternative<input::Wake>(intent)) {
        if (!dead && a.previous && a.previous->sleeping_at && p.dimension == DimensionId::overworld)
            admit(PlayerWake{p.key()}, {p.id});
        return true;
    }
    if (a.previous && a.previous->sleeping_at && std::holds_alternative<input::Move>(intent)) return true;
    if (const auto* command = std::get_if<input::ClientCommand>(&intent)) {
        if (!command->action && a.previous && (dead || a.previous->awaiting_credits) &&
            a.spawn && !a.respawning && !a.waiting_for_spawn) {
            if (dead) {
                auto eye = p.position;
                eye.y += 1.62;
                admit(CloseContainer{p.key(), eye, {}, true, client.window ? std::optional{client.window->pos} : std::nullopt}, {p.id});
                client.window.reset();
            }
            a.respawning = request_respawn(p, engine);
        }
        return true;
    }
    if (const auto* swing = std::get_if<input::Swing>(&intent)) {
        if (swing->hand != 0 && swing->hand != 1) return true;
        // A final swing can arrive in the batch after reflected damage
        // killed the attacker. It is still visible to their observers.
        if (!dead) a.charge = 0;
        // Swings in one input batch precede the start of the animation.
        // During its first half subsequent batches cannot restart it.
        if (a.swing && engine.time() != *a.swing && engine.time() - *a.swing < 4) return true;
        a.swing = engine.time();
        const std::uint8_t hand = swing->hand ? 3 : 0;
        // A later input batch may already have a swing for the preceding
        // tick's hit. Send it before that hit's wear and health updates.
        if (a.attack_admission) a.swings[*a.attack_admission].push_back(hand);
        else if (const auto seen = followers_.find(p.id); seen != followers_.end())
            for (auto viewer : seen->second) out.send(viewer, wire_.animate(p.number, hand));
        return true;
    }
    if (dead) return true;
    if (const auto* f = std::get_if<input::Flying>(&intent)) {
        a.flying = p.profile.game_mode == 3 || (f->flying && p.profile.game_mode == 1);
        return true;
    }
    if (const auto* attack = std::get_if<input::Attack>(&intent)) {
        if (p.awaiting_position || p.profile.game_mode == 3 || client.correction) return true;
        const auto submit = [&](CommandBody hit) {
            // No inventory prediction. Wear is only known after the
            // authoritative hit, which can fail after this admission.
            const auto admission = commands_.admit(std::move(hit), p.dimension);
            if (!admission) throw std::overflow_error("attack admission failed");
            a.attack_admission = *admission;
            if (!a.effects_before_attack) a.effects_before_attack = a.effect_commands.size();
            a.charge = 0;
        };
        for (const auto& [id, number] : client.others) {
            if (number != attack->entity) continue;
            const auto& target = players_.at(id);
            if (target.dimension != p.dimension) return true;
            const auto slot = raised_shield(target, AvatarView::of(clients_.at(id).avatar));
            submit(PlayerAttack{p.key(), target.key(), a.charge, slot, client.sprinting});
            return true;
        }
        if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current ||
            client.awaiting_resume || a.respawning || !a.previous || a.previous->awaiting_credits) return true;
        // Only the observing player can translate this network number.
        // Reach, posture and the actual held item are rechecked in order.
        const auto target = view_.resolve(p.id, attack->entity);
        if (!target || target->first != p.dimension) return true;
        const auto entity = engine.entity(p.dimension, target->second);
        if (entity && gameplay::animal::melee_candidate(*entity, bundle_, p.dimension))
            submit(PlayerAttackAnimal{p.key(), target->second, a.charge, client.sprinting});
        return true;
    }
    if (const auto* dig = std::get_if<input::Dig>(&intent); dig && dig->status == 5) {
        if (a.use && a.use->instrument()) {
            const auto& hand = client.tool(a.use->slot);
            if (hand.empty() || hand.item != a.use->stack.item) a.cancel_instrument();
            else stop_instrument(p, false, out);
            return true;
        }
        if (a.use && a.use->stack.item == gameplay::items::bow) {
            const auto slot = a.use->slot;
            const auto elapsed = static_cast<std::uint16_t>(a.use->ticks - a.use->left);
            a.use.reset();
            if (p.profile.game_mode == 3 || p.awaiting_position || client.correction ||
                (slot != offhand_slot && slot != hotbar_first + p.held)) return true;
            // Starting and releasing within one player tick dirties
            // the hand flags even if the final byte equals the old one.
            if (!elapsed) a.released = slot == offhand_slot ? 2 : 0;
            const auto& held = client.items[slot];
            if (held.empty() || held.item != gameplay::items::bow) return true;
            // The clock counts actual avatar ticks. Multiple input batches
            // and repeated use packets never advance the draw by themselves.
            const auto yaw = client.motion ? client.motion->yaw : p.yaw;
            const auto pitch = client.motion ? client.motion->pitch : p.pitch;
            const auto key = p.key();
            const auto seed = static_cast<std::uint64_t>(config_.hashed_seed);
            const auto stream = gameplay::Rng::derive_seed({seed, key.hi, key.lo, commands_.next_admission()});
            const PlayerBow shot{key, slot, elapsed, std::fmod(yaw, 360.0f), std::clamp(pitch, -90.0f, 90.0f), stream};
            if (config_.chunk_projection == ChunkProjection::current && contracts::use_cooldown(held.components)) {
                Action action{p.id};
                action.hand = slot;
                a.cooldowns.reserve(commands_.next_admission(), held, ItemCooldown::Trigger::bow);
                admit(shot, std::move(action));
            } else if (!commands_.admit(shot, p.dimension)) throw std::overflow_error("bow release admission failed");
            return true;
        }
        a.use.reset();
        return true;
    }
    const auto* use = std::get_if<input::Use>(&intent);
    if (!use || (use->hand != 0 && use->hand != 1)) return false;
    const auto slot = use->hand ? offhand_slot : static_cast<std::uint8_t>(hotbar_first + p.held);
    const auto& tool = client.tool(slot);
    const bool egg = gameplay::throwable_egg(tool.item, bundle_.protocol);
    const bool bottle = tool.item == gameplay::items::experience_bottle;
    const bool pearl = tool.item == gameplay::items::ender_pearl;
    const bool modern = bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current;
    if (modern && a.cooling(tool)) {
        client.hit.reset();
        client.acknowledgements.push_back(use->sequence);
        return true;
    }
    const bool instrument = modern && (tool.item == gameplay::items::goat_horn || tool.item == gameplay::items::spyglass);
    const bool splash = modern && tool.item == gameplay::items::splash_potion;
    if (modern && tool.empty() && client.items[slot].item == gameplay::items::splash_potion) {
        // The previous input may already have thrown the last potion.
        client.acknowledgements.push_back(use->sequence);
        return true;
    }
    const bool thrown = modern && (egg || bottle || pearl || splash || tool.item == gameplay::items::snowball);
    const auto& item = thrown || instrument ? tool : client.items[slot];
    if (item.empty()) return false;
    static const auto shield = gameplay::items::by_name("minecraft:shield").value();
    const auto* food = gameplay::food::of(item.item);
    const bool bow = bundle_.rules->id == portal_rules && item.item == gameplay::items::bow;
    if (!food && item.item != shield && !bow && !thrown && !instrument) return false;
    client.hit.reset();
    client.acknowledgements.push_back(use->sequence);
    if (p.awaiting_position || p.profile.game_mode == 3 ||
        (a.use && !instrument && (!splash || a.use->slot == slot))) return true;
    if (bow || thrown || instrument) {
        if (client.correction || (a.previous && a.previous->sleeping_at)) return true;
        auto current = inventory_at(engine, p.key());
        if (!current || !current->avatar || current->avatar->living.dead) return true;
        if (!std::isfinite(use->yaw) || !std::isfinite(use->pitch)) return true;
        const auto yaw = std::fmod(use->yaw, 360.0f);
        const auto pitch = std::clamp(use->pitch, -90.0f, 90.0f);
        const auto& pending = client.motion;
        if (yaw != (pending ? pending->yaw : p.yaw) || pitch != (pending ? pending->pitch : p.pitch)) {
            const auto moves = a.needs_sneak(p.sneaking, false) ? 2u : 1u;
            if (!commands_.can_admit(moves + thrown)) return true;
            const bool grounded = pending ? pending->on_ground : current->avatar->on_ground;
            request_move(p, input::Move{std::nullopt, std::pair{yaw, pitch}, grounded});
            if (client.correction) return true;
        }
        if (instrument) {
            if (current->slots[slot] == item) start_instrument(p, slot, item, out);
            return true;
        }
        if (thrown) {
            if (!commands_.can_admit(1)) return true;
            const auto key = p.key();
            const auto seed = static_cast<std::uint64_t>(config_.hashed_seed);
            const auto stream = gameplay::Rng::derive_seed({seed, key.hi, key.lo, commands_.next_admission()});
            Action action{p.id};
            action.hand = slot;
            a.cooldowns.reserve(commands_.next_admission(), item, ItemCooldown::Trigger::projectile);
            if (splash) {
                const auto admission = commands_.next_admission();
                action.using_other_hand = a.use.has_value();
                admit(PlayerSplash{key, slot, yaw, pitch, stream}, std::move(action));
                if (survival_like(p.profile.game_mode)) {
                    auto& remaining = project_hands(p.id, admission).slots[slot];
                    if (remaining && !remaining->empty() && !--remaining->count) *remaining = {};
                }
            } else if (pearl) admit(PlayerPearl{key, slot, yaw, pitch, stream}, std::move(action));
            else if (egg) admit(PlayerEgg{key, slot, yaw, pitch, stream}, std::move(action));
            else if (bottle) admit(PlayerBottle{key, slot, yaw, pitch, stream}, std::move(action));
            else admit(PlayerSnowball{key, slot, yaw, pitch, stream}, std::move(action));
            return true;
        }
        current->avatar->held = p.held;
        if (gameplay::can_draw_bow(*current, slot, p.profile.game_mode == 1,
                                    config_.data ? config_.data->game.get() : nullptr))
            a.use.emplace(AvatarView::Use{item, slot, UINT16_MAX, UINT16_MAX, false});
        return true;
    }
    if (item.item == shield) {
        if (!a.shield_wait) a.use.emplace(AvatarView::Use{item, slot, 72000, 72000, true});
        return true;
    }
    if (food->special == gameplay::food::Special::teleport && a.fruit_wait) return true;
    if (food->food() && !food->always && survival_like(p.profile.game_mode) && (!a.previous || a.previous->food == 20))
        return true;
    a.use.emplace(AvatarView::Use{item, slot, food->ticks, food->ticks, false});
    return true;
}

void Sessions::avatar_prepare(Player& p, const runtime::Engine&) {
    auto& client = clients_.at(p.id);
    auto& a = AvatarView::of(client.avatar);
    // The states below are submitted again on every tick. A full queue skips one.
    if (a.needs_sneak(p.sneaking, p.profile.game_mode == 3)) (void)commands_.admit(PlayerSneak{p.key()}, p.dimension);
    a.sneak_submitted = false;
    if ((!a.previous || !a.previous->living.dead) && a.charge < INT32_MAX) ++a.charge;
    if (!a.use || a.use->admission || a.use->instrument()) return;
    auto& use = *a.use;
    const auto& stack = client.items[use.slot];
    if (p.profile.game_mode == 3 || stack.empty() || stack.item != use.stack.item ||
        (use.slot != offhand_slot && use.slot != hotbar_first + p.held)) {
        a.use.reset();
        return;
    }
    use.stack = stack;
    if (use.left > 0) --use.left;
    if (use.shield) {
        // A projectile may hit on any tick without a new player input.
        // Submit the actual hand only for this tick, after the raise delay.
        if (bundle_.rules->id == portal_rules) {
            const auto slot = raised_shield(p, a);
            if (slot != 255) (void)commands_.admit(PlayerShield{p.key(), slot}, p.dimension);
        }
        return;
    }
    if (use.stack.item == gameplay::items::bow) return;
    a.played_use = gameplay::food::use_sound(use.ticks, use.left);
    if (use.left > 0) return;
    // The stack is part of the command. Finish on a later tick when the
    // current one has no room for it.
    if (!commands_.can_admit(1) || !reserve_payload(stack.components.value_bytes())) return;
    auto eye = p.position;
    eye.y += p.sneaking ? 1.27 : 1.62;
    const auto* game = config_.data ? config_.data->game.get() : nullptr;
    using enum gameplay::food::Special;
    const auto special = gameplay::food::of(stack.item)->special;
    use.with_components = game && game->item_effects_of && (special == stew || special == potion || special == ominous);
    const auto result = commands_.admit(ConsumeItem{p.key(), use.slot, stack, p.profile.game_mode == 1, eye, use.with_components},
                                        p.dimension);
    if (!result) throw std::overflow_error("item use admission failed");
    use.admission = *result;
}
} // namespace circuit::view
