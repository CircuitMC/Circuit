// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include "command_feedback.hpp"
#include "ignition.hpp"
#include "avatar.hpp"
#include <algorithm>
#include <bit>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using net::ConnId;
namespace {
constexpr auto level = DimensionId::overworld;

Vec3 unpack(const TraceRecord& e) { return {bits_double(e.a), bits_double(e.b), bits_double(e.c)}; }
protocol::WirePosition wire_pos(BlockPos pos) { return {pos.x, pos.y, pos.z}; }

// A trace has only a component fingerprint. Keep complete components from
// the live stack when available, even if its count changed in this tick.
ItemStack payload(std::uint64_t value, ItemStack stack = {}) {
    stack.item = static_cast<std::uint16_t>(value >> 8);
    stack.count = static_cast<std::uint8_t>(value);
    stack.damage = static_cast<std::uint16_t>(value >> 24);
    if (pack_stack(stack) != value) stack.components = {};
    return stack;
}

std::optional<Entity> appearance(const runtime::Engine& engine, const TraceRecord& e, Vec3 pos, Vec3 velocity) {
    // A transient appearance can carry a UUID and components that are in
    // neither the trace nor the final world. Read the instant of appearance.
    if (auto at_birth = engine.appearance(e.dimension, {e.a})) return at_birth;
    auto live = engine.entity(e.dimension, {e.a});
    // A load records the old number instead of the kind, which comes from
    // the live entity. The payload is the state at the instant of return.
    if (e.kind == TraceKind::entity_loaded && !live) return std::nullopt;
    Entity entity = live.value_or(Entity{});
    entity.id = {e.a};
    entity.position = pos;
    entity.velocity = velocity;
    if (e.kind == TraceKind::entity_spawned && entity.kind != static_cast<EntityKind>(e.c))
        entity.set_kind(static_cast<EntityKind>(e.c));
    const auto value = e.kind == TraceKind::entity_spawned ? e.b : e.c;
    switch (entity.kind) {
    case EntityKind::item: entity.item().stack = payload(value, entity.item().stack); break;
    case EntityKind::primed_tnt: entity.tnt().fuse = static_cast<std::int32_t>(value); break;
    case EntityKind::experience_orb: entity.orb().experience = static_cast<std::int32_t>(value); break;
    case EntityKind::falling_block: entity.falling().carried = gameplay::BlockState::decode(static_cast<std::uint32_t>(value)).value(); break;
    case EntityKind::boat: entity.boat().variant = static_cast<std::uint8_t>(value); break;
    default: break;
    }
    return entity;
}
} // namespace

std::int32_t EntityView::allocate(ConnId id) {
    auto& observer = observers_.at(slot(id));
    if (observer.id != id || observer.next > INT32_MAX) throw std::overflow_error("no player network ID");
    return shared_last_ ? allocate_shared() : static_cast<std::int32_t>(observer.next++);
}

std::vector<EntityId> EntityView::visible(ConnId id) const {
    const auto it = observers_.find(slot(id));
    std::vector<EntityId> ids;
    if (it != observers_.end() && it->second.id == id)
        for (const auto& [_, entity] : it->second.visible) ids.push_back(entity);
    return ids;
}

void EntityView::announce(DimensionId dimension, const Entity& entity, net::Outbox& out, bool born,
                          std::vector<BirthUpdate>* family, const Entity* reward) {
    for (auto id : chunks_.watchers({dimension, chunk_of(block_of(entity.position))})) {
        auto& observer = observers_.at(slot(id));
        if (!in_range(observer.camera, entity)) continue;
        auto [it, added] = observer.candidates.try_emplace(entity.id);
        if (added) subscribers_[{dimension, entity.id}].insert(id);
        if (reward) {
            // Reserve identities in simulation order, then deliver the
            // orb's bundle immediately before the newborn's bundle.
            if (!it->second.number) it->second.number = number_for(observer, {dimension, entity.id});
            auto [orb, fresh] = observer.candidates.try_emplace(reward->id);
            if (fresh) subscribers_[{dimension, reward->id}].insert(id);
            display(observer, orb->second, *reward, out, true, nullptr, family);
        }
        display(observer, it->second, entity, out, born, nullptr, family);
    }
}

std::optional<EntityView::Removal> EntityView::retire(Target target, net::Outbox& out, std::optional<ConnId> deferred) {
    shared_numbers_.erase(target);
    const auto audience = subscribers_.find(target);
    if (audience == subscribers_.end()) return {};
    std::optional<Removal> later;
    for (auto id : audience->second) {
        auto& observer = observers_.at(slot(id));
        const auto& c = observer.candidates.at(target.second);
        if (c.visible) {
            if (id == deferred) later.emplace(id, c.number);
            else out.send(id, wire_.remove_entities({c.number}));
            observer.visible.erase(c.number);
        }
        observer.candidates.erase(target.second);
    }
    subscribers_.erase(audience);
    return later;
}

void EntityView::animal_event(Target target, net::Outbox& out, std::size_t& staged, std::int8_t status,
                              std::optional<std::int32_t> damage_type) const {
    const auto audience = subscribers_.find(target);
    if (audience == subscribers_.end()) return;
    net::Frame damage, effect;
    std::int32_t previous{};
    for (auto id : audience->second) {
        const auto number = network_id(id, target);
        if (!number || observers_.at(slot(id)).candidates.at(target.second).animal == AnimalState::none) continue;
        if (previous != *number) {
            if (damage_type) damage = out.share(wire_.damage_event(*number, *damage_type));
            if (status) effect = out.share(wire_.entity_event(*number, status));
            previous = *number;
        }
        const auto send = [&](const net::Frame& frame) {
            out.send(id, frame);
            if (++staged == 4096) {
                out.flush();
                staged = 0;
            }
        };
        if (damage) send(damage);
        if (effect) send(effect);
    }
}

void EntityView::stack(Target target, std::uint64_t packed, net::Outbox& out) {
    const auto audience = subscribers_.find(target);
    if (audience == subscribers_.end()) return;
    for (auto id : audience->second) {
        auto& c = observers_.at(slot(id)).candidates.at(target.second);
        if (!c.visible) continue;
        const auto item = payload(packed, c.stack);
        c.stack = item;
        const auto wire_item = tables_.item_id(mapping_.item_name(item.item)).value();
        out.send(id, wire_.item_metadata(c.number, {wire_item, item.count, item.damage, item.components}));
    }
}

void Sessions::restore(const gameplay::WorldDump& state) {
    if (!players_.empty() || published_) throw std::logic_error("restore requires a fresh session set");
    if (scores_) scores_.emplace(bundle_.protocol, state.scores.image());
    else if (!state.scores.empty()) throw std::invalid_argument("inactive session scoreboard");
    if ((!scores_ && !state.bossbars.empty()) || !bars_.restore(state.bossbars.image()))
        throw std::invalid_argument("inactive or malformed session boss bars");
    for (auto world : level_order) {
        if (!projects(world)) continue;
        for (const auto& event : state.level(world).block_events)
            queued_[{world, event.pos, static_cast<std::uint64_t>(event.block), event.event}].push_back(event.param);
    }
    for (const auto& t : state.tickets) {
        next_ticket_ = std::max(next_ticket_, std::uint64_t{t.id} + 1);
        // A restored column can have multiple permanent tickets. Remove its
        // entire group without touching temporary loads or other dimensions.
        if (t.dimension == level && t.type == TicketType::forced && !t.radius && t.level == 31 && !t.expires)
            forced_[t.center].push_back(t.id);
    }
    game_rules_ = state.game_rules;
    if (config_.use_spawn_radius) spawn_radius_ = gameplay::game_rule_value(bundle_, game_rules_, "spawnRadius");
    published_ = state.time;
    weather_ = state.weather;
}

void Sessions::ordered(const runtime::Engine& engine, net::Outbox& out, const Observe& observe, PickupRemovals& after_slots,
                       std::span<const PistonAction> pistons) {
    const auto& events = engine.events();
    auto send = [&](const std::vector<ConnId>& ids, const net::Bytes& bytes) {
        if (!ids.empty()) out.send(ids, out.share(bytes));
    };
    std::optional<ConnId> clicking, closing;
    std::optional<std::pair<DimensionId, BlockPos>> powering;
    struct HandAction {
        ConnId id;
        std::uint8_t slot;
        bool dropped;
    };
    std::optional<HandAction> hand;
    struct ItemPickup {
        std::optional<ConnId> collector;
        EntityId item{};
        bool changed_slot{};
    };
    ItemPickup pickup{};
    std::size_t animal_frames{};
    std::vector<EntityView::BirthUpdate> family;
    std::size_t newborn = events.size(), reward = events.size();
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& e = events[i];
        if (observe) observe(e);
        if (e.kind == TraceKind::command_applied || e.kind == TraceKind::command_rejected) {
            clicking.reset();
            hand.reset();
            closing.reset();
            pickup = {};
        }
        const auto level = e.dimension;
        if (!projects(level)) continue;
        const auto pos = e.pos;
        const Vec3 center{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
        using enum TraceKind;
        switch (e.kind) {
        case command_applied:
        case command_rejected: {
            const auto action = actions_.extract(e.a);
            if (action.empty()) break;
            const auto& a = action.mapped();
            if (!find(a.id)) break;
            auto& client = clients_.at(a.id);
            if (client.pending_wear.through == e.a) client.pending_wear = {};
            if (client.pending_hands && client.pending_hands->through == e.a) {
                client.pending_hands.reset();
                // Drag state can change without a slot event.
                client.refresh_hands = true;
            }
            // A point count is validated against the level at execution.
            // A successful command also acknowledges an unchanged balance.
            if (a.experience_command) {
                if (e.kind == command_applied) client.experience = true;
            } else if (a.mobile_summon) {
                // The ground can change after parsing. A denied spawn has
                // no predicted inventory or block changes to correct.
                if (e.kind == command_rejected)
                    out.send(a.id, wire_.system_chat(command_feedback::red_line(
                        command_feedback::translated("commands.summon.failed"))));
            } else if (e.kind == command_rejected) {
                if (!a.use_on && players_.at(a.id).dimension == level)
                    for (auto at : a.correct) correct(engine, out, a.id, at);
                if (a.click && a.click->window && client.window) client.window->resync = true;
                else if (a.correct.empty() && !a.collected && !a.hand) client.resync = true;
            } else if (a.closing != Action::Closing::none) {
                closing = a.id;
                // A client closing an external window already shows an empty
                // cursor in its own menu. A later click in this tick can
                // replace this prediction and still needs reconciliation.
                if (a.closing == Action::Closing::empty_cursor &&
                    (!client.cursor.empty() || client.dirty.contains(player_slots) || client.predictions.contains(player_slots)))
                    client.predictions[player_slots] = server::WireStack{};
            } else if (a.hand) {
                hand = HandAction{a.id, *a.hand, a.dropped};
            } else if (a.collected) {
                client.collected_orb |= a.orb;
                for (const auto& [id, other] : clients_) {
                    const auto number = view_.network_id(id, {level, *a.collected});
                    if (!number || (a.id != id && !other.others.contains(a.id))) continue;
                    out.send(id, wire_.take_item_entity(*number, a.id == id ? players_.at(a.id).number : other.others.at(a.id), a.count));
                    if (id == a.id && !a.orb && !client.window && !client.resync && !(client.avatar && client.avatar->fruit))
                        pickup = ItemPickup{id, *a.collected};
                }
            } else if (a.creative_slot) {
                // The sender already displays the accepted creative slot.
                // A later change in the same tick can still supersede it.
                const auto& [slot, value] = *a.creative_slot;
                client.predictions[slot] = value;
                if (slot >= 1 && slot <= 4) ++client.grid_resends;
            } else if (a.click) {
                clicking = a.id;
                const auto& click = *a.click;
                if (click.window) {
                    if (!client.window || click.window != client.window->id) break;
                    auto& w = *client.window;
                    if (click.unknown || click.state != w.state) w.resync = true;
                    for (const auto& [slot, prediction] : click.changed) {
                        if (slot < 0 || static_cast<std::size_t>(slot) >= w.remote.size()) w.resync = true;
                        else w.remote[slot] = prediction;
                    }
                    w.carried = click.carried;
                    break;
                }
                if (click.unknown || click.state != client.state) client.resync = true;
                for (const auto& [slot, prediction] : click.changed) {
                    if (slot < 0 || slot >= player_slots) client.resync = true;
                    else client.predictions[slot] = prediction;
                }
                client.predictions[player_slots] = click.carried;
            }
            break;
        }
        case entity_spawned: case entity_loaded: {
            if (i + 2 >= events.size() || events[i + 1].kind != entity_spawn_position ||
                events[i + 2].kind != entity_spawn_velocity || events[i + 1].dimension != level || events[i + 2].dimension != level)
                throw std::logic_error("incomplete entity spawn");
            if (i == reward) break; // Already delivered, but observe() still visits every record.
            const auto entity = appearance(engine, e, unpack(events[i + 1]), unpack(events[i + 2]));
            if (!entity) break;
            if (i != newborn) {
                view_.announce(level, *entity, out, e.kind == entity_spawned);
                break;
            }
            // Only a sibling spawn in this exact birth root can be the reward.
            std::optional<Entity> orb;
            if (i + 5 < events.size()) {
                const auto& add = events[i + 3];
                if (add.kind == entity_spawned && add.c == static_cast<std::uint64_t>(EntityKind::experience_orb) &&
                    add.dimension == level && add.key.tick == e.key.tick && add.key.phase == e.key.phase &&
                    add.key.root == e.key.root && add.key.level == e.key.level && add.a == e.a + 1 &&
                    events[i + 4].kind == entity_spawn_position && events[i + 5].kind == entity_spawn_velocity &&
                    events[i + 4].dimension == level && events[i + 5].dimension == level &&
                    unpack(events[i + 4]) == entity->position) {
                    // The engine snapshots the orb when assigning its identity.
                    // Its birth trace follows launch and has the outgoing velocity.
                    const auto launch = unpack(events[i + 5]);
                    orb = appearance(engine, add, entity->position, launch);
                    if (orb) {
                        orb->velocity = launch;
                        reward = i + 3;
                    }
                }
            }
            view_.announce(level, *entity, out, true, &family, orb ? &*orb : nullptr);
            break;
        }
        case animal_void_hurt: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            if (e.key.phase != Phase::entities || e.key.root != e.a || !e.a || e.c > 10 || e.c <= e.b ||
                e.b != (e.c > 4 ? e.c - 4 : 0)) throw std::logic_error("invalid animal injury");
            const auto& registry = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
            const auto type = server::registry_index(registry, "minecraft:damage_type", "minecraft:out_of_world");
            view_.animal_event({level, {e.a}}, out, animal_frames, e.b == 0 ? 3 : 0, type);
            break;
        }
        case entity_removed: {
            if (e.b == static_cast<std::uint64_t>(gameplay::RemovalReason::fell_out_of_world) &&
                bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
                view_.animal_event({level, {e.a}}, out, animal_frames, 60);
            // Hoppers and orbs use the same removal reason. Only a full
            // item pickup with an owner slot change delays a packet.
            std::optional<ConnId> deferred;
            if (pickup.changed_slot && e.key.phase == Phase::commands && e.a == pickup.item.value &&
                e.b == static_cast<std::uint64_t>(gameplay::RemovalReason::picked_up)) {
                deferred = pickup.collector;
                pickup = {};
            }
            if (auto later = view_.retire({level, {e.a}}, out, deferred)) after_slots.push_back(*later);
            break;
        }
        case animal_bred: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            // Only the parent performing the committed turn gets a status.
            // A load or an ordinary young animal spawn has no such event.
            if (e.key.phase != Phase::entities || e.key.root != e.a || i + 1 >= events.size())
                throw std::logic_error("misplaced birth");
            const auto& child = events[i + 1];
            auto next = e.key;
            ++next.seq;
            if (child.kind != entity_spawned || child.key != next || child.dimension != level ||
                child.a != e.b || child.pos != e.pos || !e.a || !e.b || !e.c || e.a == e.c || e.a == e.b || e.c == e.b)
                throw std::logic_error("unlinked birth");
            newborn = i + 1;
            view_.love_started({level, {e.a}}, out, animal_frames);
            break;
        }
        case animal_love_started:
            // Subscribers joining after a frozen group must not inherit
            // its transient status when the complete trace is delivered.
            if (avatars() && config_.chunk_projection == ChunkProjection::current &&
                (!prefix_ || i >= prefix_->records))
                view_.love_started({level, {e.a}}, out, animal_frames);
            break;
        case entity_stack_changed:
            view_.stack({level, {e.a}}, e.c, out);
            break;
        case level_event: {
            const bool destroyed = e.a == 2001;
            if (ignition::level_effect(e) && avatars() && config_.chunk_projection == ChunkProjection::current) break;
            const auto data = destroyed ? ignition::destroyed(palette(), e.b) : static_cast<int>(e.b);
            send(nearby(center, 64, level), wire_.level_event(static_cast<int>(e.a), wire_pos(pos), data));
            break;
        }
        case explosion:
            send(nearby(unpack(e), 64, level), wire_.explosion(unpack(e)));
            break;
        case sound_played: {
            if (avatars() && config_.chunk_projection == ChunkProjection::current && ignition::sound(e)) break;
            auto ids = nearby(center, 16, level);
            if (auto except = online_.find({e.b, e.c}); except != online_.end()) std::erase(ids, except->second);
            const auto bits = static_cast<std::uint32_t>(e.a >> 32);
            const auto sound = static_cast<SoundEvent>(e.a & 255);
            const auto packet = wire_.sound(sound, pos, bits ? std::bit_cast<float>(bits) : 1.0f,
                                            static_cast<std::int64_t>(sound_seed_++));
            // The cycle's powers are inputs of the next simulation tick.
            // Their packets precede the ambient sound of that cycle.
            if (powering == std::pair{level, pos} && (sound == SoundEvent::beacon_ambient || sound == SoundEvent::beacon_activate)) {
                for (const auto id : ids) AvatarView::of(clients_.at(id).avatar).beacon_sounds.push_back(packet);
            } else send(ids, packet);
            break;
        }
        case block_event_queued:
            queued_[{level, pos, e.a, e.b}].push_back(static_cast<std::uint8_t>(e.c));
            break;
        case block_event_executed: {
            const auto it = queued_.find({level, pos, e.a, e.b});
            std::optional<std::uint8_t> param;
            if (it != queued_.end()) {
                param = it->second.front();
                it->second.pop_front();
                if (it->second.empty()) queued_.erase(it);
            }
            if (!pistons.empty() && pistons.front().event == i) {
                const auto& action = pistons.front();
                // The open radius starts at the integer cell, independent of
                // column delivery. The block deltas still use their watchers.
                const auto ids = nearby({double(pos.x), double(pos.y), double(pos.z)}, 64, level);
                const bool sticky = e.a == static_cast<std::uint64_t>(gameplay::BlockType::sticky_piston);
                const auto block = tables_.block_id(sticky ? "minecraft:sticky_piston" : "minecraft:piston").value();
                const auto facing = param.value_or(static_cast<std::uint8_t>(action.facing));
                send(ids, wire_.block_event(wire_pos(pos), action.code, facing, block));
                for (const auto& [watchers, frame] : action.after) out.send(watchers, frame);
                pistons = pistons.subspan(1);
                break;
            }
            if (!param || !e.c) break;
            const auto state = engine.block(level, pos);
            if (!state || static_cast<std::uint64_t>(state->type()) != e.a) break;
            std::string name;
            if (state->is(gameplay::BlockType::chest)) name = state->variant() == 1 ? "trapped_chest" : "chest";
            else if (state->is(gameplay::BlockType::ender_chest)) name = "ender_chest";
            else if (state->is(gameplay::BlockType::shulker_box)) {
                const auto& names = gameplay::blocks::shulker_box_names;
                name = names.at(state->variant() % names.size());
            } else break;
            auto ids = nearby(center, 64, level);
            std::erase_if(ids, [&](auto id) { return !view_.columns().watching(id, {level, chunk_of(pos)}); });
            send(ids, wire_.block_event(wire_pos(pos), static_cast<std::uint8_t>(e.b), *param, tables_.block_id("minecraft:" + name).value()));
            break;
        }
        case player_attack: {
            if (i + 1 >= events.size() || events[i + 1].kind != player_strike) throw std::logic_error("missing strike");
            const auto& target = events[i + 1];
            const auto* impulse = i + 2 < events.size() && events[i + 2].kind == player_impulse ? &events[i + 2] : nullptr;
            if (bool(target.c & strike::impulse) != bool(impulse)) throw std::logic_error("missing impulse");
            if (!(target.c & (strike::secondary | strike::thorns))) {
                auto group = std::span{events}.subspan(i);
                avatar_strike(group, out);
                // A batch can interleave multiple hits and swings. Only
                // release the swings attached to this complete strike.
                const auto actor = online_.find({e.a, e.b});
                if (actor == online_.end()) break;
                const auto id = actor->second;
                if (players_.at(id).dimension != level) break;
                auto& a = AvatarView::of(clients_.at(id).avatar);
                const auto pending = a.swings.extract(e.c);
                if (pending.empty()) break;
                if (const auto seen = followers_.find(id); seen != followers_.end())
                    for (auto hand : pending.mapped())
                        for (auto viewer : seen->second) out.send(viewer, wire_.animate(players_.at(id).number, hand));
            }
            break;
        }
        case player_slot_changed: case player_experience_changed: case player_level_reached: {
            auto owner = online_.find({e.a, e.b});
            if (owner == online_.end()) break;
            auto& client = clients_.at(owner->second);
            if (e.kind == player_slot_changed) {
                const auto slot = static_cast<int>(e.c >> 48);
                if (slot <= player_slots && (!prefix_ || !published_slot(client, i, e))) client.dirty.insert(slot);
                if (pickup.collector == owner->second && slot >= 9 && slot < player_slots &&
                    !client.predictions.contains(slot)) pickup.changed_slot = true;
                if (closing == owner->second && e.key.phase == Phase::commands && slot >= 5 && slot < player_slots)
                    client.returned.push_back(e.c);
                if (hand && hand->id == owner->second && hand->slot == slot) {
                    if (hand->dropped) {
                        const auto value = stack(payload(e.c & ((std::uint64_t{1} << 48) - 1), client.items[slot]));
                        if (auto& w = client.window; w && slot >= 9 && slot < offhand_slot) {
                            const auto i = static_cast<std::size_t>(w->leading + slot - 9);
                            if (i < w->remote.size()) w->remote[i] = value;
                        } else client.predictions[slot] = value;
                    } else client.resync = true;
                }
                if (clicking == owner->second) {
                    if (!client.window && slot >= 1 && slot <= 4) ++client.grid_resends;
                    if (client.window && client.window->menu == 12 && slot > table_first && slot < table_first + table_slots)
                        ++client.grid_resends;
                }
            } else if (e.kind == player_experience_changed) client.experience = true;
            else if (players_.at(owner->second).dimension == level &&
                       (!client.levelup || engine.time() - *client.levelup > 100)) {
                client.levelup = engine.time();
                const auto volume = static_cast<float>(std::min<std::uint64_t>(e.c, 30)) / 30.0f * 0.75f;
                const auto at = players_.at(owner->second).position;
                send(nearby(at, 16, level), wire_.player_sound(server::Wire::PlayerSound::levelup, at, volume, 1,
                                                       static_cast<std::int64_t>(sound_seed_++)));
            }
            break;
        }
        case container_opened: {
            const auto owner = online_.find({e.a, e.b});
            if (owner != online_.end() && players_.at(owner->second).dimension == level)
                open_window(players_.at(owner->second), pos, engine, out);
            break;
        }
        case recipe_used: case recipe_ghost:
            recipe_event(e, out);
            break;
        case beacon_effects: {
            if (!e.b) break;
            const auto range = 10.0 * e.a + 10;
            for (const auto& [id, p] : players_) {
                if (p.dimension != level) continue;
                const auto at = p.position;
                if (at.x + 0.3 <= pos.x - range || at.x - 0.3 >= pos.x + 1 + range ||
                    at.z + 0.3 <= pos.z - range || at.z - 0.3 >= pos.z + 1 + range ||
                    at.y + 1.8 <= pos.y - range || at.y >= pos.y + 1.0 + range + bundle_.shape(level).height) continue;
                const auto duration = static_cast<int>((9 + e.a * 2) * 20);
                const auto apply = [&](std::uint64_t effect, int amplifier) {
                    if (avatars()) {
                        auto& a = AvatarView::of(clients_.at(id).avatar);
                        if (p.profile.game_mode == 3 || !a.previous || a.previous->living.dead) return;
                        powering = {level, pos};
                        admit(PlayerEffect{p.key(), static_cast<std::uint8_t>(effect - 1), amplifier, duration, false, true}, {id});
                    } else out.send(id, wire_.update_mob_effect(p.number, static_cast<int>(effect - 1), amplifier, duration, 7));
                };
                apply(e.b, e.a >= 4 && e.b == e.c);
                if (e.a >= 4 && e.c && e.c != e.b) apply(e.c, 0);
            }
            break;
        }
        default: break; // Final state and caller-owned systems consume the remaining records.
        }
    }
    view_.finish_births(family, out);
}

} // namespace circuit::view
