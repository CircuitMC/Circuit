// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "../gameplay/boat.hpp"
#include "../gameplay/mount.hpp"
#include "../gameplay/player_spawn.hpp"
#include "pick.hpp"
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/bow.hpp>
#include <circuit/gameplay/bundle.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/food.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rng.hpp>
#include <circuit/gameplay/throwable.hpp>
#include <circuit/gameplay/trident.hpp>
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

// Shields are an input of each tick and follow the packets of the players.
// A command among those packets already meets the shields that are up.
void Sessions::raise_guards(const runtime::Engine& engine) {
    if (!avatars() || bundle_.rules->id != portal_rules || ticking_.frozen || guards_raised_ == engine.time()) return;
    guards_raised_ = engine.time();
    for (const auto& [id, p] : players_) {
        const auto& avatar = clients_.at(id).avatar;
        if (!avatar || !avatar->previous || avatar->previous->living.dead) continue;
        if (const auto slot = raised_shield(p, *avatar); slot != 255) (void)commands_.admit(PlayerShield{p.key(), slot}, p.dimension);
    }
}

bool Sessions::request_respawn(Player& p, const runtime::Engine& engine) {
    auto& a = *clients_.at(p.id).avatar;
    const auto home = world_home(*a.spawn, engine);
    const bool find_home = !home.loaded && !a.waiting_for_spawn;
    const auto& point = a.previous->respawn;
    if (point && gameplay::detail::can_load_spawn(bundle_, *point)) {
        const auto dim = point->dimension;
        const auto at = point->position;
        if (!projects(dim)) return false;
        // Only the committed simulation decides if a point is blocked.
        // Load the column first, including neighbours for a bed or anchor.
        const auto& shape = bundle_.shape(dim);
        const int y = std::clamp(at.y, shape.min_y, shape.min_y + shape.height - 1);
        const auto center = engine.block(dim, {at.x, y, at.z});
        const auto ready = [&](int dx, int dz) {
            const BlockPos cell{at.x + dx, y, at.z + dz};
            return !within_border(cell) || static_cast<bool>(engine.block(dim, cell));
        };
        const bool neighbors = !point->forced || (center && y == at.y && gameplay::detail::spawn_uses_neighbors(dim, *center));
        const bool loaded = center && (!neighbors || (ready(-2, -2) && ready(-2, 2) && ready(2, -2) && ready(2, 2)));
        if (!loaded) {
            if (a.waiting_for_spawn || next_ticket_ >= INT32_MAX) return false;
            const AddTicket load{static_cast<std::uint32_t>(next_ticket_), chunk_of(at), 0, TicketType::post_teleport, 32, 5};
            if (!commands_.admit(load, dim)) return false;
            ++next_ticket_;
            if (find_home) (void)load_landing(home);
            a.waiting_for_spawn = engine.time();
            return true;
        }
    }
    if (find_home && load_landing(home)) {
        a.waiting_for_spawn = engine.time();
        return true;
    }
    a.waiting_for_spawn.reset();
    admit(PlayerRespawn{p.key(), spawn_point(home.loaded ? home.feet : *a.spawn, engine)}, {p.id});
    await_client(p);
    return true;
}

bool Sessions::avatar_action(Player& p, const server::Intent& intent, net::Outbox& out, const runtime::Engine& engine) {
    auto& client = clients_.at(p.id);
    auto& a = AvatarView::of(client.avatar);
    const bool dead = a.previous && a.previous->living.dead;
    if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current &&
        a.previous && a.previous->vehicle.value && !dead && !client.awaiting_resume && !a.respawning) {
        const auto boat = a.previous->vehicle;
        const auto body = cart_image(engine, {p.dimension, boat});
        const bool mount = body && gameplay::detail::mounts::rideable(body->kind);
        const bool rail = body && body->kind == gameplay::EntityKind::minecart;
        // Minecart translation is integrated by the world on every tick.
        if (rail && (std::holds_alternative<input::MoveVehicle>(intent) ||
                     std::holds_alternative<input::VehicleInventory>(intent) ||
                     std::holds_alternative<input::PaddleBoat>(intent))) return true;
        using Ride = PlayerBoat::Action;
        using Mount = PlayerMount::Action;
        if (const auto* jump = std::get_if<input::MountJump>(&intent)) {
            if (mount && !p.awaiting_position)
                admit(PlayerMount{p.key(), boat, jump->release ? Mount::release : Mount::jump, jump->strength}, {p.id});
            return true;
        }
        if (const auto* move = std::get_if<input::MoveVehicle>(&intent)) {
            if (p.awaiting_position) return true;
            if (mount) {
                PlayerMount command{p.key(), boat, Mount::move, static_cast<std::uint8_t>(move->on_ground),
                                    move->position, move->yaw, move->pitch};
                Action feedback{p.id};
                feedback.boat_move = boat;
                if (command.valid()) admit(command, std::move(feedback));
                else if (body->kind == gameplay::EntityKind::pig) {
                    const auto pose = body->animal_traits();
                    out.send(p.id, wire_.move_vehicle(body->position, pose.body_yaw(body->animal().activity.yaw), pose.pitch));
                } else out.send(p.id, wire_.move_vehicle(body->position, body->mob().yaw, body->mob().pitch));
                return true;
            }
            PlayerBoat command{p.key(), boat, Ride::move, static_cast<std::uint8_t>(move->on_ground),
                               0, move->position, move->yaw, move->pitch};
            Action feedback{p.id};
            feedback.boat_move = boat;
            if (command.valid()) admit(command, std::move(feedback));
            else {
                const auto current = cart_image(engine, {p.dimension, boat});
                if (current && current->kind == gameplay::EntityKind::boat)
                    out.send(p.id, wire_.move_vehicle(current->position, current->boat().yaw,
                                                      current->boat().fittings.pitch));
            }
            return true;
        }
        if (const auto* paddle = std::get_if<input::PaddleBoat>(&intent)) {
            const auto flags = static_cast<std::uint8_t>((paddle->left ? 1 : 0) | (paddle->right ? 2 : 0));
            if (!mount) admit(PlayerBoat{p.key(), boat, Ride::paddles, flags}, {p.id});
            return true;
        }
        if (std::holds_alternative<input::VehicleInventory>(intent)) {
            Action feedback{p.id};
            if (!mount) feedback.cart = boat;
            if (mount) admit(PlayerMount{p.key(), boat, Mount::open}, std::move(feedback));
            else admit(PlayerBoat{p.key(), boat, Ride::open}, std::move(feedback));
            return true;
        }
        if (const auto* key = std::get_if<input::Sneak>(&intent);
            rail && key && !key->sneaking && key->directions)
            admit(PlayerBoat{p.key(), boat, Ride::rail_input, *key->directions}, {p.id});
        if (const auto* sneak = std::get_if<input::Sneak>(&intent); sneak && sneak->sneaking) {
            if (mount) admit(PlayerMount{p.key(), boat, Mount::leave}, {p.id});
            else admit(PlayerBoat{p.key(), boat, Ride::leave}, {p.id});
        }
    }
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
                eye.y += gameplay::player::tall(1.62, {0, a.scale()});
                admit(CloseContainer{p.key(), eye, {}, true, client.window ? client.window->location() : std::nullopt}, {p.id});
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
    if (std::holds_alternative<input::Glide>(intent)) {
        if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current &&
            !p.awaiting_position && !a.flying && !client.correction && p.profile.game_mode != 3 &&
            commands_.can_admit(1))
            commands_.admit(PlayerGlide{p.key()}, p.dimension).value();
        return true;
    }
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
        // No client offers these targets. The closing connection removes the player.
        const auto refuse = [&] {
            out.kick(p.id, "translate:multiplayer.disconnect.invalid_entity_attacked");
            return true;
        };
        if (attack->entity == p.number) return refuse();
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
        if (const auto fence = view_.knot(p.id, attack->entity)) {
            submit(PlayerUseAnimal{p.key(), {}, 0, true, false, {}, fence, true});
            return true;
        }
        if (const auto limb = view_.resolve_dragon(p.id, attack->entity)) {
            if (limb->first.first == p.dimension)
                submit(PlayerAttackAnimal{p.key(), limb->first.second, a.charge, client.sprinting, limb->second});
            return true;
        }
        const auto target = view_.resolve(p.id, attack->entity);
        if (!target || target->first != p.dimension) return true;
        const auto entity = cart_image(engine, *target);
        if (entity && (entity->kind == gameplay::EntityKind::item || entity->kind == gameplay::EntityKind::experience_orb ||
                       entity->kind == gameplay::EntityKind::arrow || entity->kind == gameplay::EntityKind::trident)) {
            const Vec3 eye{p.position.x, p.position.y + (p.sneaking ? 1.27 : 1.62), p.position.z};
            return beyond(eye, gameplay::entity_bounds(*entity)) < 36 ? refuse() : true;
        }
        if (entity && entity->kind == gameplay::EntityKind::boat)
            submit(PlayerBoat{p.key(), target->second, PlayerBoat::Action::strike, 0, a.charge});
        else if (entity && entity->kind == gameplay::EntityKind::minecart)
            submit(PlayerCart{p.key(), target->second, 0, true, a.charge});
        else if (entity && (entity->hanging() || entity->kind == gameplay::EntityKind::interaction ||
                       entity->kind == gameplay::EntityKind::end_crystal ||
                       entity->kind == gameplay::EntityKind::fireball || entity->wind_charge() ||
                       entity->kind == gameplay::EntityKind::shulker_bullet ||
                       gameplay::animal::melee_candidate(*entity, bundle_, p.dimension)))
            submit(PlayerAttackAnimal{p.key(), target->second, a.charge, client.sprinting});
        return true;
    }
    const auto can_hold_trident = [&](gameplay::PlayerInventory& current, std::uint8_t slot) {
        if (!current.avatar || current.avatar->living.dead || current.avatar->sleeping_at ||
            a.trident_pending || current.slots[slot] != client.tool(slot)) return false;
        current.avatar->held = p.held;
        const auto action = gameplay::trident_use(current, slot, config_.data ? config_.data->game.get() : nullptr);
        if (!action || !action->riptide) return action.has_value();
        const auto feet = client.motion ? client.motion->position : p.position;
        const auto pose = a.movement_pose(p.sneaking);
        const bool raining = engine.globals().weather.rain_visible();
        const auto biome = raining ? engine.biome_at(p.dimension, contracts::block_of(feet)) : std::string_view{};
        return gameplay::trident_wet(bundle_, p.dimension, feet, pose, raining, biome,
            engine.overworld_sea_level().value_or(bundle_.world.min_y + 1),
            [&](BlockPos cell) {
                return engine.block(p.dimension, cell).value_or(gameplay::BlockState::unloaded_sentinel());
            }, engine.overworld_weather(biome));
    };
    if (const auto* dig = std::get_if<input::Dig>(&intent); dig && dig->status == 5) {
        if (a.use && a.use->brush()) {
            a.release_hand();
            return true;
        }
        if (a.use && a.use->trident()) {
            const auto slot = a.use->slot;
            const auto elapsed = a.use->ticks - a.use->left;
            a.release_hand();
            if (elapsed < 10 || p.profile.game_mode == 3 || p.awaiting_position || client.correction ||
                !commands_.can_admit(1) || (slot != offhand_slot && slot != hotbar_first + p.held)) return true;
            auto current = inventory_at(engine, p.key());
            const auto& held = client.tool(slot);
            if (!current || held.item != gameplay::items::trident || a.cooling(held) ||
                !can_hold_trident(*current, slot)) return true;
            // The last movement before release can change both the launch axis and water contact.
            const auto yaw = client.motion ? client.motion->yaw : p.yaw;
            const auto pitch = client.motion ? client.motion->pitch : p.pitch;
            const auto key = p.key();
            const auto next = commands_.next_admission();
            const auto stream = gameplay::Rng::derive_seed({static_cast<std::uint64_t>(config_.hashed_seed),
                                                            key.hi, key.lo, next});
            const auto duration = static_cast<std::uint16_t>(std::min<int>(elapsed, UINT16_MAX));
            Action action{p.id};
            action.hand = slot;
            a.cooldowns.reserve(next, held, ItemCooldown::Trigger::trident);
            admit(PlayerTrident{key, slot, duration, std::fmod(yaw, 360.f), std::clamp(pitch, -90.f, 90.f), stream},
                  std::move(action));
            a.trident_pending = next;
            return true;
        }
        if (a.use && a.use->crossbow) {
            release_crossbow(p, out);
            return true;
        }
        if (a.use && a.use->bag) {
            a.release_hand();
            return true;
        }
        if (a.use && a.use->instrument()) {
            const auto& hand = client.tool(a.use->slot);
            if (hand.empty() || hand.item != a.use->stack.item) a.release_hand();
            else finish_timed_use(p, false, out);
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
    const bool wind = tool.item == gameplay::items::wind_charge;
    const bool modern = bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current;
    if (modern && a.cooling(tool)) {
        client.hit.reset();
        client.acknowledgements.push_back(use->sequence);
        return true;
    }
    if (modern && (tool.item == gameplay::items::carrot_on_a_stick ||
                   tool.item == gameplay::items::warped_fungus_on_a_stick) && a.previous && a.previous->vehicle.value) {
        client.hit.reset();
        client.acknowledgements.push_back(use->sequence);
        if (!p.awaiting_position && !client.awaiting_resume && !a.respawning && !a.previous->awaiting_credits)
            admit(PlayerMount{p.key(), a.previous->vehicle, PlayerMount::Action::boost,
                              static_cast<std::uint8_t>(use->hand)}, {p.id});
        return true;
    }
    if (modern && gameplay::detail::boats::item(tool.item)) {
        client.hit.reset();
        client.acknowledgements.push_back(use->sequence);
        PlayerBoat command{p.key(), {}, PlayerBoat::Action::place, slot, 0, {}, use->yaw, use->pitch};
        if (command.valid() && !p.awaiting_position && !client.awaiting_resume && a.previous &&
            !a.respawning && !a.previous->awaiting_credits) admit(command, {p.id});
        return true;
    }
    const bool crossbow = modern && tool.item == gameplay::items::crossbow;
    const bool brush = modern && tool.item == gameplay::items::brush;
    const bool trident = modern && tool.item == gameplay::items::trident;
    const bool rod = modern && tool.item == gameplay::items::fishing_rod;
    const bool bag = modern && gameplay::bundles::item(tool.item);
    const bool instrument = modern && (tool.item == gameplay::items::goat_horn || tool.item == gameplay::items::spyglass);
    const auto potion = [](std::uint16_t index) {
        return index == gameplay::items::splash_potion || index == gameplay::items::lingering_potion;
    };
    const bool splash = modern && potion(tool.item);
    if (modern && tool.empty() && potion(client.items[slot].item)) {
        // The previous input may already have thrown the last potion.
        client.acknowledgements.push_back(use->sequence);
        return true;
    }
    // A takeoff requested earlier in this input batch may already be
    // active when the use is applied. The simulation decides from that
    // player's actual pose, selected slot and equipment.
    const bool boost = modern && tool.item == gameplay::items::firework_rocket && !gameplay::food::modified(tool);
    const bool thrown = modern && (egg || bottle || pearl || wind || splash || boost || tool.item == gameplay::items::snowball);
    const bool changed_food = modern && (tool.item == gameplay::items::potion ||
                                         client.items[slot].item == gameplay::items::potion ||
                                         gameplay::food::modified(tool) || gameplay::food::modified(client.items[slot]));
    const auto& item = thrown || instrument || bag || crossbow || trident || brush || rod || changed_food ? tool : client.items[slot];
    if (item.empty()) return false;
    static const auto shield = gameplay::items::by_name("minecraft:shield").value();
    const auto* food = gameplay::food::of(item.item);
    const bool bow = bundle_.rules->id == portal_rules && item.item == gameplay::items::bow;
    const bool modified = modern && gameplay::food::modified(item);
    if (!food && item.item != shield && !bow && !thrown && !instrument && !bag && !crossbow && !trident && !brush && !rod) {
        // A food or remainder component on its own confers no consumption
        // action. Leave the original use path available for a book or bucket.
        if (!modified || !std::ranges::any_of(item.components.added(), [&](const auto& field) {
                return wire_.components().type_name(field.type) == "consumable";
            })) return false;
    }
    client.hit.reset();
    client.acknowledgements.push_back(use->sequence);
    if (p.awaiting_position || p.profile.game_mode == 3 ||
        (a.use && !instrument && (!splash || a.use->slot == slot))) return true;
    if (bow || thrown || instrument || bag || crossbow || trident || brush || rod) {
        if (client.correction || (a.previous && a.previous->sleeping_at)) return true;
        auto current = inventory_at(engine, p.key());
        if (!current || !current->avatar || current->avatar->living.dead) return true;
        if (!std::isfinite(use->yaw) || !std::isfinite(use->pitch)) return true;
        const auto yaw = std::fmod(use->yaw, 360.0f);
        const auto pitch = std::clamp(use->pitch, -90.0f, 90.0f);
        const auto& pending = client.motion;
        if (yaw != (pending ? pending->yaw : p.yaw) || pitch != (pending ? pending->pitch : p.pitch)) {
            const auto moves = a.needs_sneak(p.sneaking, false) ? 2u : 1u;
            if (!commands_.can_admit(moves + (thrown || crossbow || rod))) return true;
            const bool grounded = pending ? pending->on_ground : current->avatar->on_ground;
            request_move(p, input::Move{std::nullopt, std::pair{yaw, pitch}, grounded});
            if (client.correction) return true;
        }
        // Only a use on a block starts a brush, where a protected one refuses
        // it. Recorded on both official releases: a use in the air does not.
        if (brush) return true;
        if (trident) {
            if (can_hold_trident(*current, slot)) {
                a.use.emplace(AvatarView::Use{item, slot, 72000, 72000, false});
                a.hand_dirty = true;
            }
            return true;
        }
        if (crossbow) {
            crossbow_input(p, slot, item, *current, yaw, pitch);
            return true;
        }
        if (bag) {
            // An empty bag, even one without bundle_contents, still has
            // a 200-turn use animation. Only a real entry can be dropped.
            if (current->slots[slot] == item && item.count == 1) {
                a.use.emplace(AvatarView::Use{item, slot, 200, 200, false});
                a.use->bag = true;
                a.hand_dirty = true;
            }
            return true;
        }
        if (instrument) {
            if (current->slots[slot] != item) return true;
            if (item.item == gameplay::items::spyglass && p.profile.game_mode != 1 && (!ticking_.frozen || ticking_.steps)) {
                const PlayerUseItem look{p.key(), slot, p.position, yaw, pitch, 4.5, true, {}, true, false, false,
                                         spawn_guard(p, engine)};
                if (!commands_.admit(look, p.dimension)) return true;
            }
            start_instrument(p, slot, item, out);
            return true;
        }
        if (thrown || rod) {
            if (!commands_.can_admit(1)) return true;
            const auto key = p.key();
            const auto seed = static_cast<std::uint64_t>(config_.hashed_seed);
            const auto stream = gameplay::Rng::derive_seed({seed, key.hi, key.lo, commands_.next_admission()});
            Action action{p.id};
            action.hand = slot;
            if (rod) {
                // A second use, even in the same input batch, resolves
                // against the line created by the first command.
                a.cooldowns.reserve(commands_.next_admission(), item, ItemCooldown::Trigger::direct);
                admit(PlayerFishing{key, slot, yaw, pitch, stream}, std::move(action));
                return true;
            }
            a.cooldowns.reserve(commands_.next_admission(), item, ItemCooldown::Trigger::projectile);
            if (splash || boost) {
                const auto admission = commands_.next_admission();
                action.using_other_hand = a.use.has_value();
                if (boost) admit(PlayerBoost{key, slot, stream}, std::move(action));
                else if (item.item == gameplay::items::lingering_potion)
                    admit(PlayerLingering{key, slot, yaw, pitch, stream}, std::move(action));
                else admit(PlayerSplash{key, slot, yaw, pitch, stream}, std::move(action));
                if (survival_like(p.profile.game_mode)) {
                    auto& remaining = project_hands(p.id, admission).slots[slot];
                    if (remaining && !remaining->empty() && !--remaining->count) *remaining = {};
                }
            } else if (pearl) admit(PlayerPearl{key, slot, yaw, pitch, stream}, std::move(action));
            else if (wind) admit(PlayerWindCharge{key, slot, yaw, pitch, stream}, std::move(action));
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
    std::optional<gameplay::food::Use> meal;
    const auto* game = config_.data ? config_.data->game.get() : nullptr;
    // An ordinary drink still uses its historical input. Only the server
    // codec can tell whether the stack needs signed effect durations.
    const bool probe = modern && item.item == gameplay::items::potion && !item.components.empty() &&
                       game && game->consumption_of;
    if (modified || probe) {
        if (!game || !game->consumption_of || item.components.protocol() != bundle_.protocol ||
            client.correction || !a.previous || a.previous->living.dead || a.previous->sleeping_at) return true;
        meal = game->consumption_of(item);
        if (!meal || (modified && !meal->modified)) return true;
        if (!meal->modified) meal.reset();
    }
    if (meal) {
        if (meal->ticks < 0) return true;
        auto holder = std::span<const std::byte>{meal->sound};
        if (!contracts::item_sound(bundle_.protocol, holder) || !holder.empty()) return true;
    }
    const auto special = meal ? meal->special : food->special;
    if (special == gameplay::food::Special::teleport && a.fruit_wait) return true;
    // A food component with zero nutrition can still require hunger.
    const bool needs_hunger = meal ? (meal->food && !meal->always) : (food->food() && !food->always);
    if (needs_hunger && survival_like(p.profile.game_mode) && (!a.previous || a.previous->food == 20)) return true;
    const auto ticks = meal ? meal->ticks : food->ticks;
    a.use.emplace(AvatarView::Use{item, slot, ticks, ticks, false});
    if (meal) a.use->meal = std::make_shared<const gameplay::food::Use>(std::move(*meal));
    return true;
}

void Sessions::avatar_prepare(Player& p, const runtime::Engine& engine) {
    auto& client = clients_.at(p.id);
    auto& a = AvatarView::of(client.avatar);
    // The states below are submitted again on every tick. A full queue skips one.
    if (a.needs_sneak(p.sneaking, p.profile.game_mode == 3)) (void)commands_.admit(PlayerSneak{p.key()}, p.dimension);
    a.sneak_submitted = false;
    if ((!a.previous || !a.previous->living.dead) && a.charge < INT32_MAX) ++a.charge;
    if (!a.use || a.use->admission || a.use->instrument() || a.use->trident()) return;
    if (a.use->brush()) return brush_turn(p, engine);
    if (a.use->bag) return bundle_pulse(p);
    if (a.use->crossbow) {
        if (bundle_.protocol == 772) crossbow_latch(p);
        return;
    }
    auto& use = *a.use;
    const auto& stack = client.items[use.slot];
    if (p.profile.game_mode == 3 || stack.empty() || stack.item != use.stack.item ||
        (use.slot != offhand_slot && use.slot != hotbar_first + p.held)) {
        a.use.reset();
        return;
    }
    // A replacement can keep the same item id but remove consumption or
    // change the duration. It cannot inherit elapsed use from the old hand.
    if (!use.shield && stack.item != gameplay::items::bow &&
        bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current &&
        (use.meal || stack.item == gameplay::items::potion || gameplay::food::modified(stack)) &&
        (stack.components != use.stack.components || stack.damage != use.stack.damage)) {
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
    eye.y += gameplay::player::tall(p.sneaking ? 1.27 : 1.62, scale(p));
    const auto* game = config_.data ? config_.data->game.get() : nullptr;
    using enum gameplay::food::Special;
    const auto special = use.meal ? use.meal->special : gameplay::food::of(stack.item)->special;
    const bool effects = special == stew || special == potion || special == ominous;
    use.with_components = !use.meal && game && game->item_effects_of && effects;
    if (use.meal && !use.meal->component_effects && effects && (!game || !game->item_effects_of)) {
        a.use.reset();
        return;
    }
    const auto result = commands_.admit(ConsumeItem{p.key(), use.slot, stack, p.profile.game_mode == 1, eye,
                                                   use.with_components, bool(use.meal)}, p.dimension);
    if (!result) {
        a.use.reset();
        return;
    }
    use.admission = *result;
}
} // namespace circuit::view
