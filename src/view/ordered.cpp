// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "hatching.hpp"
#include "throwable.hpp"
#include "spawner.hpp"
#include "../server/server_data.hpp"
#include "command_feedback.hpp"
#include "ignition.hpp"
#include "avatar.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/cauldron_contact.hpp>
#include <circuit/contracts/splash_extinguish.hpp>
#include <circuit/contracts/container_use.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/contracts/equippable.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/throwable.hpp>
#include <circuit/gameplay/wool.hpp>
#include <circuit/protocol/components.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace circuit::view {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using net::ConnId;
namespace {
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
                          std::vector<BirthUpdate>* family, const Entity* reward, const Shooter& shooter, float first_head) {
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
        display(observer, it->second, entity, out, born, nullptr, family, false, shooter, first_head);
    }
}

std::optional<EntityView::Removal> EntityView::retire(Target target, net::Outbox& out, std::optional<ConnId> deferred) {
    forget_projectile(target);
    if (const auto hit = embedded_.find(target); hit != embedded_.end()) {
        expiry_.erase({hit->second.due, target});
        embedded_.erase(hit);
    }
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

void EntityView::dye_sound(Target target, std::optional<ConnId> dyer, std::int64_t seed,
                           net::Outbox& out, std::size_t& staged) const {
    const auto audience = subscribers_.find(target);
    if (audience == subscribers_.end()) return;
    for (auto viewer : audience->second) {
        if (viewer == dyer) continue;
        const auto number = network_id(viewer, target);
        if (!number) continue;
        const auto& observer = observers_.at(slot(viewer));
        const auto& animal = observer.candidates.at(target.second);
        if (animal.animal == AnimalState::none) continue;
        // Commands run before movement. The prior appearance preserves
        // the fractional sound origin even if the sheep then walks away.
        const auto from = animal.position;
        const auto to = observer.camera.position;
        const auto x = from.x - to.x, y = from.y - to.y, z = from.z - to.z;
        if (x * x + y * y + z * z >= 16 * 16) continue;
        out.send(viewer, wire_.sheep_dye_sound(*number, seed));
        if (++staged == 4096) {
            out.flush();
            staged = 0;
        }
    }
}

void Sessions::dye_sound(EntityView::Target target, PlayerKey dyer, net::Outbox& out, std::size_t& staged) {
    const auto actor = online_.find({dyer.hi, dyer.lo});
    std::optional<ConnId> except;
    if (actor != online_.end()) except = actor->second;
    view_.dye_sound(target, except, static_cast<std::int64_t>(sound_seed_++), out, staged);
}

void Sessions::read_dye(std::span<const TraceRecord> events, CoatChanges& changes, const CoatChanges* prior) {
    if (events.size() < 2) throw std::logic_error("missing sheep color");
    const auto& dye = events[0];
    const auto& color = events[1];
    auto key = dye.key;
    if (key.phase != Phase::commands || key.seq == UINT32_MAX || !dye.a)
        throw std::logic_error("misplaced dye action");
    ++key.seq;
    if (color.kind != TraceKind::sheep_wool_changed || color.key != key ||
        color.dimension != dye.dimension || color.pos != dye.pos || color.a != dye.a ||
        color.b > 15 || color.c > 15 || color.b == color.c)
        throw std::logic_error("unlinked sheep color");
    const EntityView::Target target{dye.dimension, {dye.a}};
    auto [it, first] = changes.try_emplace(target, color.c);
    if (first && prior) {
        if (const auto old = prior->find(target); old != prior->end()) it->second = old->second;
    }
    if (it->second != color.c) throw std::logic_error("discontinuous sheep color");
    it->second = static_cast<std::uint8_t>(color.b);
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
    if (!storage_.restore(state.command_storage.image())) throw std::invalid_argument("malformed command storage");
    for (auto world : level_order) {
        if (!projects(world)) continue;
        for (const auto& event : state.level(world).block_events)
            queued_[{world, event.pos, static_cast<std::uint64_t>(event.block), event.event}].push_back(event.param);
    }
    for (const auto& t : state.tickets) {
        next_ticket_ = std::max(next_ticket_, std::uint64_t{t.id} + 1);
        // A restored column can have multiple permanent tickets. Remove its
        // entire group without touching temporary loads or other dimensions.
        if (projects(t.dimension) && t.type == TicketType::forced && !t.radius && t.level == 31 && !t.expires)
            forced_.at(std::to_underlying(t.dimension))[t.center].push_back(t.id);
    }
    game_rules_ = state.game_rules;
    if (config_.use_spawn_radius) spawn_radius_ = gameplay::game_rule_value(bundle_, game_rules_, "spawnRadius");
    published_ = state.time;
    weather_ = state.weather;
}

void Sessions::ordered(const runtime::Engine& engine, net::Outbox& out, const Observe& observe, PickupRemovals& after_slots,
                       std::span<const PistonAction> pistons, const CageUpdates& cages,
                       const EntityView::Shooter& shooter) {
    const auto& events = engine.events();
    auto send = [&](const std::vector<ConnId>& ids, const net::Bytes& bytes) {
        if (!ids.empty()) out.send(ids, out.share(bytes));
    };
    std::optional<ConnId> clicking, closing;
    std::optional<std::pair<DimensionId, BlockPos>> powering;
    struct HandAction {
        ConnId id;
        std::uint8_t slot;
        bool dropped, using_other_hand;
        std::optional<ItemCooldown> cooldown;
    };
    std::optional<HandAction> hand;
    std::optional<std::pair<ConnId, ItemCooldown>> shot_timer;
    std::size_t receipt_end{};
    const auto start_cooldown = [&](ConnId id, std::optional<ItemCooldown>& timer) {
        if (!timer) return;
        clients_.at(id).avatar->cooldowns.start(id, std::move(*timer), wire_, out);
        timer.reset();
    };
    const auto equipment_receipt = [&](ConnId id, Client& client, const AvatarView::EquipmentUse& use,
                                       std::optional<ItemCooldown>& timer) {
        const auto& p = players_.at(id);
        const auto& item = use.worn();
        const auto component = equippable(item.components);
        const auto range = component ? component->equip_sound.range.value_or(16.f) : 16.f;
        const auto audience = nearby(p.position, range, p.dimension);
        if (!audience.empty())
            send(audience, wire_.equipment_sound(item, p.position, static_cast<std::int64_t>(sound_seed_++)));

        start_cooldown(id, timer);
        // Overflow first spawns the returned item. The ordinary hand
        // reconciliation then supplies the full menu after its bundle.
        if (use.overflow || !client.initialized || client.resync || client.window || !client.dirty.empty() ||
            !client.hidden_slots.empty() || !client.predictions.empty()) return false;
        for (const auto& change : use.changes)
            if (client.items[change.slot] != change.before) return false;
        for (const auto& change : use.changes) client.items[change.slot] = change.after;
        client.refresh_hands = true;
        const auto next = [&] { return client.state = (client.state + 1) & 32767; };
        if (use.full) {
            std::vector<server::WireStack> slots;
            slots.reserve(player_slots);
            for (const auto& stack_item : client.items) slots.push_back(stack(stack_item));
            send_contents(id, client, 0, next(), std::move(slots), stack(client.cursor), out);
        } else {
            // Creative copies leave the hand untouched. The server sends
            // each changed slot in inventory order, including a returned piece.
            for (std::uint8_t i = 5; i < player_slots; ++i)
                if (std::ranges::find(use.changes, i, &AvatarView::EquipmentUse::Change::slot) != use.changes.end())
                    if (!send_slot(id, client, 0, next(), i, stack(client.items[i]), out)) client.postponed.insert(i);
        }
        return true;
    };
    // An accepted direct fill or pour sends a menu per debit, even if
    // several glasses are filled before the next tick. Recreate the
    // typed result from the action, never from a component fingerprint.
    const auto container_receipt = [&](const TraceRecord& event, std::size_t index) {
        if (!hand || hand->dropped || hand->using_other_hand || bundle_.rules->id != portal_rules ||
            config_.chunk_projection != ChunkProjection::current) return;
        const auto& actor = players_.at(hand->id);
        if (actor.dimension != event.dimension || actor.key() != PlayerKey{event.a, event.b}) return;
        const auto use = container_use_data(event);
        if (!use || use->slot != hand->slot) return;
        auto& client = clients_.at(hand->id);
        if (!client.initialized || client.resync || client.window || !client.dirty.empty() ||
            !client.hidden_slots.empty() || !client.predictions.empty()) return;

        using namespace gameplay::items;
        auto rest = client.items[hand->slot];
        if (rest.empty()) return;
        ItemStack filled{};
        switch (use->action) {
        case ContainerUse::bottle_water: {
            if (rest.item != glass_bottle) return;
            const auto* codec = protocol::ComponentCodec::for_protocol(bundle_.protocol);
            if (!codec) return;
            auto water = codec->with_potion({}, 0, {});
            if (!water) return;
            filled = {potion, 1, 0, std::move(*water)};
            break;
        }
        case ContainerUse::take_water: case ContainerUse::take_lava: case ContainerUse::take_snow:
            if (rest.item != bucket) return;
            filled = {use->action == ContainerUse::take_water ? water_bucket :
                      use->action == ContainerUse::take_lava ? lava_bucket : powder_snow_bucket, 1};
            break;
        case ContainerUse::pour_water: case ContainerUse::pour_lava: case ContainerUse::evaporate:
            if (rest.item != (use->action == ContainerUse::pour_lava ? lava_bucket : water_bucket)) return;
            filled = {bucket, 1};
            break;
        default: return;
        }
        const bool returns = --rest.count != 0;
        if (!returns) rest = filled;
        std::optional<std::uint8_t> received;
        std::size_t end{};
        for (auto j = index + 1; j < events.size(); ++j) {
            const auto& e = events[j];
            if (e.key.phase != event.key.phase || e.key.root != event.key.root || e.dimension != event.dimension) break;
            if (e.kind != TraceKind::player_slot_changed) continue;
            if (e.a != event.a || e.b != event.b) return;
            const auto slot = e.c >> 48;
            const auto packed = e.c & ((std::uint64_t{1} << 48) - 1);
            if (!end) {
                if (slot != hand->slot || pack_stack(rest) != packed) return;
            } else {
                if (!returns || received || slot < 9 || slot >= player_slots || slot == hand->slot) return;
                const auto& before = client.items[slot];
                if (!before.empty()) {
                    if (!before.same_kind(filled) || before.count == 255) return;
                    filled.count += before.count;
                }
                if (pack_stack(filled) != packed) return;
                received = static_cast<std::uint8_t>(slot);
            }
            end = j + 1;
        }
        if (!end) return;
        client.items[hand->slot] = std::move(rest);
        if (received) client.items[*received] = std::move(filled);
        client.refresh_hands = true;
        std::vector<server::WireStack> slots;
        slots.reserve(player_slots);
        for (const auto& item : client.items) slots.push_back(stack(item));
        client.state = (client.state + 1) & 32767;
        send_contents(hand->id, client, 0, client.state, std::move(slots), stack(client.cursor), out);
        receipt_end = end;
        hand.reset();
    };
    // A throw sends one complete window between the projectile bundle
    // and its first movement. Only apply the recorded one-item debit to
    // a known menu image. Mixed or predicted changes use reconciliation.
    const auto throw_receipt = [&](Client& client, const TraceRecord& event, std::size_t index) {
        if (!hand || hand->dropped || !client.initialized || client.resync || client.window ||
            !client.dirty.empty() || !client.hidden_slots.empty() || !client.predictions.empty() || index < 4 ||
            bundle_.rules->id != portal_rules ||
            config_.chunk_projection != ChunkProjection::current) return false;
        const auto kind = events[index - 4].kind;
        auto key = events[index - 4].key;
        key.seq += 4;
        if (event.key != key || event.dimension != events[index - 4].dimension) return false;
        auto remaining = client.items[hand->slot];
        if (remaining.empty()) return false;
        switch (kind) {
        case TraceKind::entity_spawned: {
            // Direct source use sends a full hand receipt. An item applied
            // to a face or a parent keeps the normal slot update instead.
            const auto group = std::span{events}.subspan(index - 4, 4);
            const auto egg = gameplay::spawn_egg_kind(remaining.item);
            if (!egg || !spawn_egg_call(group) || group.front().c != std::to_underlying(*egg) ||
                group.back().b != event.a || group.back().c != event.b) return false;
            break;
        }
        case TraceKind::egg_throw_sound:
            if (!gameplay::throwable_egg(remaining.item, bundle_.protocol)) return false;
            break;
        case TraceKind::snowball_throw_sound:
            if (remaining.item != gameplay::items::snowball) return false;
            break;
        case TraceKind::pearl_throw_sound:
            if (remaining.item != gameplay::items::ender_pearl) return false;
            break;
        case TraceKind::splash_throw_sound:
            if (remaining.item != gameplay::items::splash_potion) return false;
            break;
        case TraceKind::bottle_throw_sound:
            if (remaining.item != gameplay::items::experience_bottle) return false;
            break;
        default: return false;
        }
        if (!--remaining.count) remaining = {};
        if (pack_stack(remaining) != (event.c & ((std::uint64_t{1} << 48) - 1))) return false;
        if (hand->using_other_hand) {
            // While drinking, the server defers the other hand's change
            // to the normal slot updates and keeps the active use intact.
            client.dirty.insert(hand->slot);
            return true;
        }
        client.items[hand->slot] = remaining;
        client.refresh_hands = true;
        std::vector<server::WireStack> slots;
        slots.reserve(player_slots);
        for (const auto& item : client.items) slots.push_back(stack(item));
        client.state = (client.state + 1) & 32767;
        send_contents(hand->id, client, 0, client.state, std::move(slots), stack(client.cursor), out);
        return true;
    };
    struct ItemPickup {
        std::optional<ConnId> collector;
        EntityId item{};
        bool changed_slot{};
    };
    ItemPickup pickup{};
    const TraceRecord* shearing{};
    CoatChanges dyes;
    std::size_t animal_frames{};
    const auto send_animal = [&](ConnId to, const net::Bytes& bytes) {
        out.send(to, bytes);
        if (++animal_frames == 4096) {
            out.flush();
            animal_frames = 0;
        }
    };
    std::vector<EntityView::BirthUpdate> family, grants;
    const auto finish_grants = [&] {
        view_.finish_births(grants, out);
        grants.clear();
    };
    // A fatal impact is announced before loot. Finish that same root
    // after its item appearances, even when the loot table yielded none.
    std::optional<EntityView::Target> fatal_impact;
    std::uint64_t fatal_root{};
    bool fatal_mite{};
    const TraceRecord* fatal_lava{};
    const auto lava_sound = [&](const TraceRecord& wound) {
        const auto coord = [](std::uint64_t v) { return std::bit_cast<std::int32_t>(std::uint32_t(v)) / 8.; };
        const Vec3 point{coord(wound.b >> 32), coord(wound.c >> 32), coord(wound.b)};
        const auto ids = nearby(point, 16, wound.dimension);
        if (ids.empty()) return;
        using Category = server::Wire::SoundCategory;
        const auto category = (wound.c & 255U) == 0 ? Category::hostile : Category::neutral;
        const auto seed = static_cast<std::int64_t>(sound_seed_++);
        const auto pitch = 2.f + .4f * gameplay::LevelRandom(seed).next_float();
        send(ids, wire_.player_sound(server::Wire::PlayerSound::generic_burn, point, .4f, pitch, seed, category));
    };
    const auto finish_impact = [&] {
        view_.animal_event(*fatal_impact, out, animal_frames, 3);
        if (fatal_lava) lava_sound(*fatal_lava);
        fatal_lava = nullptr;
        fatal_impact.reset();
        fatal_mite = false;
    };
    const bool current_projection = bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current;
    const auto release_swings = [&](const TraceRecord& e) {
        // A batch can interleave multiple hits and swings. Only
        // release the swings attached to this complete strike.
        const auto actor = online_.find({e.a, e.b});
        if (actor == online_.end()) return;
        const auto id = actor->second;
        if (players_.at(id).dimension != e.dimension) return;
        auto& a = AvatarView::of(clients_.at(id).avatar);
        const auto pending = a.swings.extract(e.c);
        if (pending.empty()) return;
        if (const auto seen = followers_.find(id); seen != followers_.end())
            for (auto hand : pending.mapped())
                for (auto viewer : seen->second) out.send(viewer, wire_.animate(players_.at(id).number, hand));
    };
    // A sweep comprises several contacts. Deliver the death animation of
    // each victim after its own drops, then the attacker's feedback once.
    std::span<const TraceRecord> melee;
    std::optional<EntityView::Target> melee_death;
    bool mite_reward{};
    const auto finish_melee = [&](const TraceRecord* next) {
        using enum TraceKind;
        const auto& source = melee.front();
        const bool same = next && next->dimension == source.dimension && next->key.phase == Phase::commands &&
                          next->key.root == source.key.root;
        if (same && next->kind != player_attack && next->kind != player_slot_changed &&
            next->kind != command_applied && next->kind != command_rejected) return;
        if (melee_death) {
            view_.animal_event(*melee_death, out, animal_frames, 3);
            melee_death.reset();
            mite_reward = false;
        }
        if (same && next->kind == player_attack && next->a == source.a &&
            next->b == source.b && next->c == source.c) return;
        const bool broken = same && next->kind == player_slot_changed &&
            next->a == source.a && next->b == source.b && !std::uint8_t(next->c) &&
            (next->c >> 48) >= hotbar_first && (next->c >> 48) < offhand_slot;
        melee_finish(melee, broken, out);
        release_swings(source);
        melee = {};
    };
    const bool pearls = avatars() && bundle_.rules->id == portal_rules &&
                        config_.chunk_projection == ChunkProjection::current;
    const TraceRecord* pearl{};
    const TraceRecord* landed{};
    std::size_t cage_effect = events.size();
    std::size_t hatch = 0, hatch_end = 0, bottle_end = 0;
    std::size_t newborn = events.size(), reward = events.size();
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& e = events[i];
        if (fatal_impact && (e.dimension != fatal_impact->first || e.key.phase != Phase::entities ||
                             e.key.root != fatal_root || e.kind == TraceKind::arrow_hit_sound ||
                             // A splash can kill several animals in one root.
                             // Finish each victim after its own drops.
                             e.kind == TraceKind::animal_arrow_sound || e.kind == TraceKind::splash_hit ||
                             (e.kind == TraceKind::player_splash_source && i + 1 < events.size() &&
                              events[i + 1].kind == TraceKind::player_hurt)))
            finish_impact();
        if (!grants.empty() && (e.key.phase != Phase::commands || e.kind == TraceKind::entity_removed))
            finish_grants();
        if (!melee.empty()) finish_melee(&e);
        if (observe) observe(e);
        if (e.kind == TraceKind::command_applied || e.kind == TraceKind::command_rejected) {
            shearing = nullptr;
            clicking.reset();
            hand.reset();
            shot_timer.reset();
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
            auto timer = client.avatar ? client.avatar->cooldowns.resolve(e.a) : std::optional<ItemCooldown>{};
            if (e.kind == command_rejected) timer.reset();
            if (client.pending_wear.through == e.a) client.pending_wear = {};
            if (client.pending_hands && client.pending_hands->through == e.a) {
                client.pending_hands.reset();
                // Drag state can change without a slot event.
                client.refresh_hands = true;
            }
            if (client.avatar && !client.avatar->equipment_uses.empty()) {
                auto use = client.avatar->equipment_uses.extract(e.a);
                if (!use.empty() && use.mapped().confirmed && players_.at(a.id).dimension == level &&
                    equipment_receipt(a.id, client, use.mapped(), timer)) {
                    receipt_end = i + 1 + use.mapped().changes.size();
                    break;
                }
            }
            if (timer && timer->trigger == ItemCooldown::Trigger::direct &&
                !(a.hand && current_projection && i + 4 < events.size() &&
                  spawn_egg_call(std::span{events}.subspan(i + 1, 4))))
                start_cooldown(a.id, timer);
            if (a.replace_slot) {
                // Compare against the last visible stack at execution. A frozen
                // publication before the verdict must not consume this check.
                if (e.kind == command_applied && !client.window)
                    client.hidden_slots.try_emplace(a.replace_slot, client.items[a.replace_slot]);
                break;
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
            } else if (timer && timer->trigger == ItemCooldown::Trigger::bow) {
                // Draw durability and ammunition have their own slot updates.
                // Only a shot sound completes this use.
                shot_timer.emplace(a.id, std::move(*timer));
            } else if (a.hand) {
                hand = HandAction{a.id, *a.hand, a.dropped, a.using_other_hand, std::move(timer)};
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
        case egg_hatched:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                hatch = i;
                hatch_end = i + hatch_impact(std::span{events}.subspan(i), bundle_.protocol);
            }
            break;
        case spawn_egg_sound: case spawn_egg_child: {
            if (!current_projection) break;
            if (i < 3 || !spawn_egg_appearance(std::span{events}.subspan(i - 3, 4)))
                throw std::logic_error("unlinked spawn egg feedback");
            const auto& spawn = events[i - 3];
            const auto at = unpack(events[i - 2]);
            const auto velocity = unpack(events[i - 1]);
            const auto body = appearance(engine, spawn, at, velocity);
            if (!body || body->id.value != spawn.a || std::to_underlying(body->kind) != spawn.c ||
                body->position != at || velocity != Vec3{} || body->velocity != velocity ||
                !within_border(at) || !bundle_.shape(level).contains_position_y(at.y) || block_of(at) != pos)
                throw std::logic_error("inconsistent spawn egg appearance");
            const auto species = gameplay::animal_species(body->kind);
            const PlayerKey key{e.b, e.c};
            if (e.kind == spawn_egg_sound) {
                if (species ? body->animal().timers.age != 0 || !body->animal().activity.walking() :
                              body->kind != EntityKind::endermite)
                    throw std::logic_error("unsupported spawn egg call");
                view_.announce(level, *body, out, true, &family);
                spawn_egg_call_sound(species, at, level, out);
                if (hand && hand->cooldown && hand->cooldown->trigger == ItemCooldown::Trigger::direct) {
                    if (players_.at(hand->id).key() != key) throw std::logic_error("foreign spawn egg timer");
                    start_cooldown(hand->id, hand->cooldown);
                }
                break;
            }
            if (!species || body->animal().timers.age >= 0 || body->animal().hatched ||
                body->animal().activity.origin != gameplay::animal::BreedOrigin::born)
                throw std::logic_error("unsupported spawn egg child");
            // The child has zero body yaw. Sample the observed small initial
            // head offset from a copy of its stream, shared by all observers.
            auto random = gameplay::LevelRandom::from_state(body->own_random);
            const auto head = random.next_float() * (2.f * std::numbers::pi_v<float>);
            view_.announce(level, *body, out, true, &family, nullptr, {}, head);
            const auto owner = online_.find({key.hi, key.lo});
            if (owner == online_.end() || players_.at(owner->second).dimension != level) break;
            const auto id = owner->second;
            const auto swing = wire_.animate(players_.at(id).number, e.a ? 3 : 0);
            out.send(id, swing);
            if (const auto seen = followers_.find(id); seen != followers_.end())
                for (const auto viewer : seen->second) out.send(viewer, swing);
            break;
        }
        case entity_spawned: case entity_loaded: {
            if (current_projection && i + 3 < events.size() &&
                spawn_egg_appearance(std::span{events}.subspan(i, 4))) break; // Sent with its feedback.
            if (i + 2 >= events.size() || events[i + 1].kind != entity_spawn_position ||
                events[i + 2].kind != entity_spawn_velocity || events[i + 1].dimension != level || events[i + 2].dimension != level)
                throw std::logic_error("incomplete entity spawn");
            if (i == reward) break; // Already delivered, but observe() still visits every record.
            auto entity = appearance(engine, e, unpack(events[i + 1]), unpack(events[i + 2]));
            if (e.kind == entity_spawned && e.c == std::to_underlying(EntityKind::endermite)) {
                if (!entity || entity->kind != EntityKind::endermite || entity->position != unpack(events[i + 1]) ||
                    entity->velocity != unpack(events[i + 2]))
                    throw std::logic_error("inconsistent endermite appearance");
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            if (i < bottle_end || ((mite_reward || fatal_mite) && e.kind == entity_spawned &&
                                   e.c == std::to_underlying(EntityKind::experience_orb))) {
                if (!entity || entity->kind != EntityKind::experience_orb ||
                    gameplay::entity_payload(*entity) != e.b || entity->position != unpack(events[i + 1]))
                    throw std::logic_error("inconsistent experience orb appearance");
                // The birth snapshot predates launch. The third record
                // carries the actual impulse for both kinds of reward.
                entity->velocity = unpack(events[i + 2]);
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            if (i < hatch_end) {
                if (!entity || entity->kind != EntityKind::chicken || !entity->animal().hatched ||
                    entity->animal().timers.age >= 0 ||
                    std::to_underlying(entity->animal().variant) != events[hatch].c)
                    throw std::logic_error("inconsistent chick appearance");
                // Establish the number before another egg can hit this chick.
                // Defer the repeated metadata until after the egg breaks.
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            if (!entity) break;
            if (i != newborn) {
                if (e.kind == entity_spawned && e.key.phase == Phase::commands && i + 3 < events.size() &&
                    events[i + 3].kind == player_give) {
                    auto key = e.key;
                    for (std::size_t j = 1; j <= 4; ++j) {
                        ++key.seq;
                        if (i + j >= events.size() || events[i + j].key != key || events[i + j].dimension != level)
                            throw std::logic_error("unlinked grant appearance");
                    }
                    const auto& grant = events[i + 3];
                    const auto& sound = events[i + 4];
                    const PlayerKey receiver{grant.b, grant.c};
                    if (entity->kind != EntityKind::item || grant.a != e.a || sound.kind != give_feedback ||
                        (sound.a ? entity->item_owner().has_value() : entity->item_owner() != receiver))
                        throw std::logic_error("inconsistent grant appearance");
                    view_.announce(level, *entity, out, true, &grants);
                    const auto user = online_.find({receiver.hi, receiver.lo});
                    if (!sound.a || user == online_.end()) break;
                    const auto to = user->second;
                    const auto& player = players_.at(to);
                    if (player.dimension != level) break;
                    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(sound.a));
                    send(nearby(player.position, 16, level),
                         wire_.player_sound(server::Wire::PlayerSound::item_pickup, player.position, .2f, pitch,
                                            static_cast<std::int64_t>(sound.b)));
                    // Each successful portion publishes its own slot changes
                    // before the next item appears. A later change to any
                    // slot is reconciled with the final authoritative value.
                    auto& client = clients_.at(to);
                    if (client.window || client.resync) break;
                    auto first = i;
                    while (first && events[first - 1].kind == player_slot_changed &&
                           events[first - 1].key.root == e.key.root && events[first - 1].key.phase == Phase::commands)
                        --first;
                    for (; first < i; ++first) {
                        const auto& slot = events[first];
                        const auto index = static_cast<int>(slot.c >> 48);
                        if (slot.a != receiver.hi || slot.b != receiver.lo || index < 9 || index > offhand_slot)
                            throw std::logic_error("foreign grant slot");
                        const auto packed = slot.c & ((std::uint64_t{1} << 48) - 1);
                        const auto value = payload(packed, entity->item().stack);
                        if (!value.same_kind(entity->item().stack) || pack_stack(value) != packed)
                            throw std::logic_error("inconsistent grant stack");
                        client.state = (client.state + 1) & 32767;
                        if (!send_slot(to, client, 0, client.state, index, stack(value), out)) client.postponed.insert(index);
                        client.hidden_slots[index] = value;
                    }
                    break;
                }
                if (e.kind == entity_spawned && e.key.phase == Phase::commands &&
                    player_throw(*entity) &&
                    bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                    view_.announce(level, *entity, out, true, &grants, nullptr, shooter);
                    if (hand && entity->kind == EntityKind::ender_pearl &&
                        entity->ender_pearl().thrown->owner != players_.at(hand->id).key())
                        throw std::logic_error("unlinked pearl admission");
                    if (hand && hand->cooldown && hand->cooldown->trigger == ItemCooldown::Trigger::projectile)
                        start_cooldown(hand->id, hand->cooldown);
                    break;
                }
                // A successful cage attempt emits a spawn triple followed
                // by its own level event. A reload is never an attempt.
                if (current_projection && e.kind == entity_spawned && e.key.phase == Phase::block_entities &&
                    gameplay::animal_species(entity->kind) && entity->animal().activity.from_spawner()) {
                    auto next = e.key;
                    for (std::size_t j = 1; j <= 3; ++j) {
                        ++next.seq;
                        if (i + j >= events.size() || events[i + j].key != next || events[i + j].dimension != level)
                            throw std::logic_error("unlinked spawner appearance");
                    }
                    const auto& effect = events[i + 3];
                    if (effect.kind != level_event || effect.a != 2004 || effect.b || effect.c)
                        throw std::logic_error("missing spawner effect");
                    cage_effect = i + 3;
                    view_.announce(level, *entity, out, true, &family);
                } else view_.announce(level, *entity, out, e.kind == entity_spawned, nullptr, nullptr, shooter);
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
        case player_spawn_block: case player_sleep:
            break; // delivered with the player's pose
        case animal_landing_particles: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            const Vec3 at{bits_double(e.a), double(pos.y), bits_double(e.b)};
            const auto count = static_cast<std::uint32_t>(e.c);
            const auto support = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.c >> 32));
            if (e.key.phase != Phase::entities || !within_border(at) || block_of(at) != pos ||
                !count || count > 375 || !support)
                throw std::logic_error("invalid landing particles");
            const auto state = palette().wire(*support);
            if (state <= 0) throw std::logic_error("unmapped landing surface");
            // Normal particles measure from the center of the receiver's
            // feet block. The camera index uses exact feet, so allow one
            // extra block for the initial lookup.
            auto audience = nearby(at, 33, level);
            std::erase_if(audience, [&](ConnId viewer) {
                const auto p = players_.at(viewer).position;
                const double x = std::floor(p.x) + .5 - at.x;
                const double y = std::floor(p.y) + .5 - at.y;
                const double z = std::floor(p.z) + .5 - at.z;
                return x*x + y*y + z*z >= 32 * 32;
            });
            if (!audience.empty()) send(audience, wire_.landing_particles(at, state, static_cast<int>(count)));
            break;
        }
        case animal_fall_hurt:
        case animal_void_hurt: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            const bool impact = e.kind == animal_fall_hurt;
            const auto before = read_animal_health(e.c);
            const auto after = impact ? read_fall_health(e.b, e.c) : read_animal_health(e.b);
            if (e.key.phase != Phase::entities || e.key.root != e.a || !e.a || !before || !*before || !after ||
                (!impact && *after != std::max(0.f, *before - 4.f))) throw std::logic_error("invalid animal injury");
            const auto& registry = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
            const auto type = server::registry_index(registry, "minecraft:damage_type",
                                                      impact ? "minecraft:fall" : "minecraft:out_of_world");
            const EntityView::Target target{level, {e.a}};
            view_.animal_event(target, out, animal_frames, !impact && *after == 0 ? 3 : 0, type);
            if (impact && *after == 0) {
                fatal_impact = target;
                fatal_root = e.key.root;
            }
            break;
        }
        case cauldron_contact: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            using enum cauldron_event::Action;
            const auto action = cauldron_event::action(e);
            if (action == neutral_extinguished || action == hostile_extinguished || action == creature_ignited) {
                if (e.key.phase != Phase::entities || e.key.root != e.a || !e.a || e.b)
                    throw std::logic_error("invalid animal cauldron contact");
                view_.defer_fire_flag({level, {e.a}}, e.key.tick, action != creature_ignited);
            }
            if (action != item_destroyed) break;
            // An ambient burn follows the item's removal. It is absent
            // when the ordinary fire pulse consumed its last health.
            const auto at = cauldron_event::origin(e);
            const auto ids = nearby(at, 16, level);
            if (!ids.empty()) {
                const auto seed = static_cast<std::int64_t>(sound_seed_++);
                const auto pitch = 2.f + .4f * gameplay::LevelRandom(seed).next_float();
                send(ids, wire_.player_sound(server::Wire::PlayerSound::generic_burn, at, .4f, pitch, seed,
                                             server::Wire::SoundCategory::ambient));
            }
            break;
        }
        case entity_removed: {
            if (pearl && e.a == pearl->a && pearl_follows(*pearl, e)) {
                if (landed) {
                    const auto at = unpack(*landed);
                    send(nearby(at, 16, level), wire_.player_sound(server::Wire::PlayerSound::pearl_teleport, at, 1, 1,
                                                                  static_cast<std::int64_t>(sound_seed_++)));
                }
                pearl = landed = nullptr;
            }
            const bool impact = e.b == static_cast<std::uint64_t>(gameplay::RemovalReason::hurt) &&
                e.key.phase == Phase::entities && e.key.root == e.a &&
                (e.c == std::to_underlying(EntityKind::cow) || e.c == std::to_underlying(EntityKind::sheep) ||
                 e.c == std::to_underlying(EntityKind::pig) || e.c == std::to_underlying(EntityKind::chicken) ||
                 e.c == std::to_underlying(EntityKind::endermite));
            if ((impact || e.b == static_cast<std::uint64_t>(gameplay::RemovalReason::fell_out_of_world)) &&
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
        case sheep_grazing:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                if (e.key.phase != Phase::entities || e.key.root != e.a || !e.a || e.b || e.c)
                    throw std::logic_error("misplaced grazing event");
                view_.animal_event({level, {e.a}}, out, animal_frames, 10);
            }
            break;
        case sheep_dyed:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                read_dye(std::span{events}.subspan(i), dyes);
                if (!prefix_ || i >= prefix_->records)
                    dye_sound({level, {e.a}}, {e.b, e.c}, out, animal_frames);
            }
            break;
        case sheep_wool_changed:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current &&
                (!i || events[i - 1].kind != sheep_dyed || events[i - 1].dimension != level))
                throw std::logic_error("orphan sheep color");
            break;
        case sheep_sheared: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            // Every committed cut starts with at least one wool drop.
            // Its launch point preserves the fractional position before
            // the sheep can move again later in the same tick.
            if (i + 2 >= events.size()) throw std::logic_error("missing wool drop");
            const auto& wool = events[i + 1];
            const auto& launch = events[i + 2];
            auto next = e.key;
            ++next.seq;
            if (wool.kind != entity_spawned || wool.dimension != level || wool.key != next ||
                wool.c != static_cast<std::uint64_t>(EntityKind::item) ||
                !gameplay::wool::one_piece(wool.b))
                throw std::logic_error("unlinked wool drop");
            ++next.seq;
            if (launch.kind != entity_spawn_position || launch.dimension != level || launch.key != next)
                throw std::logic_error("unlinked wool position");
            auto feet = unpack(launch);
            feet.y -= 1;
            const bool dispenser = !e.b && !e.c;
            const auto seed = static_cast<std::int64_t>(sound_seed_++);
            for (auto id : nearby(feet, 16, level)) {
                if (const auto number = view_.network_id(id, {level, {e.a}}))
                    send_animal(id, wire_.shear_sound(*number, dispenser, seed));
            }
            if (!dispenser && e.key.phase == Phase::commands) shearing = &e;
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
        case spawner_reset: {
            if (!current_projection) break;
            if (e.a != 1 || e.c || (e.b == 0 ? e.key.phase != Phase::block_entities :
                e.b == 1 ? e.key.phase != Phase::block_events : e.b != 2 || e.key.phase != Phase::commands))
                throw std::logic_error("misplaced spawner action");
            if (e.b == 1) {
                // A queued action fires in the next event phase. Its
                // radius is independent of the subscribed columns.
                const auto block = tables_.block_id("minecraft:spawner").value();
                send(nearby({double(pos.x), double(pos.y), double(pos.z)}, 64, level),
                     wire_.block_event(wire_pos(pos), 1, 0, block));
                break;
            }
            const auto update = cages.find({level, pos});
            if (update == cages.end() || update->second.event != i || update->second.viewers.empty()) break;
            const auto state = engine.block(level, pos);
            const auto entity = engine.block_entity(level, pos);
            if (!state || !gameplay::is_passive_spawner(*state) || !entity || !*entity || !(*entity)->spawner) break;
            const auto& ids = update->second.viewers;
            send(ids, wire_.block_update(wire_pos(pos), palette().wire(*state)));
            send(ids, wire_.block_entity_data(wire_pos(pos), 9, spawner_data(*(*entity)->spawner)));
            break;
        }
        case level_event: {
            const bool destroyed = e.a == 2001;
            if (ignition::level_effect(e) && avatars() && config_.chunk_projection == ChunkProjection::current) break;
            const auto data = destroyed ? ignition::destroyed(palette(), e.b) : static_cast<int>(e.b);
            send(nearby(center, 64, level), wire_.level_event(static_cast<int>(e.a), wire_pos(pos), data));
            if (i == cage_effect) view_.animal_event({level, {events[i - 3].a}}, out, animal_frames, 20);
            break;
        }
        case explosion: {
            const auto origin = unpack(e);
            auto audience = nearby(origin, 64, level);
            // Leave the main cursor alone so observers also see every
            // target and impulse. A blocked hit sends three zeroes,
            // distinct from an explosion outside the player's radius.
            std::map<ConnId, Vec3> pushes;
            for (auto j = i + 1; j < events.size() && events[j].kind == player_blast; j += 2) {
                const auto& target = events[j];
                if (j + 1 == events.size() || events[j + 1].kind != player_impulse ||
                    target.dimension != level || events[j + 1].dimension != level)
                    throw std::logic_error("incomplete blast impulse");
                const auto who = online_.find({target.a, target.b});
                if (who != online_.end()) pushes.emplace(who->second, unpack(events[j + 1]));
            }
            if (!pushes.empty()) {
                std::erase_if(audience, [&](ConnId id) {
                    const auto hit = pushes.find(id);
                    if (hit == pushes.end()) return false;
                    out.send(id, wire_.explosion(origin, hit->second));
                    return true;
                });
            }
            send(audience, wire_.explosion(origin));
            break;
        }
        case arrow_faded:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
                view_.fade_shot({level, {e.a}}, out, animal_frames);
            break;
        case animal_arrow_sound:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                animal_arrow_feedback(std::span{events}.subspan(i), shooter, out, animal_frames);
                // The burn sound also follows a stronger contact during
                // protection, when there is no second hurt sound.
                const bool lava = events[i + 1].kind == animal_lava_hurt;
                if (e.c & 256U) {
                    fatal_impact = EntityView::Target{level, {e.a}};
                    fatal_root = e.key.root;
                    fatal_mite = (e.c & 255U) == 0;
                    if (lava) fatal_lava = &e;
                } else if (lava) lava_sound(e);
            }
            break;
        case endermite_attack:
        case player_splash_source:
        case player_arrow_source:
            if (avatars() && bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
                direct_hit(engine, std::span{events}.subspan(i), shooter, out);
            break;
        case player_bow_broken: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            if (e.key.phase != Phase::commands || e.c < hotbar_first || e.c > offhand_slot)
                throw std::logic_error("invalid broken bow hand");
            const auto owner = online_.find({e.a, e.b});
            if (owner == online_.end()) break;
            const auto actor = owner->second;
            const auto& player = players_.at(actor);
            if (player.dimension != level) break;
            const auto event = wire_.entity_event(player.number, e.c == offhand_slot ? 48 : 47);
            send_animal(actor, event);
            if (const auto seen = followers_.find(actor); seen != followers_.end())
                for (auto id : seen->second) send_animal(id, event);
            break;
        }
        case pearl_hit:
            if (pearls) {
                pearl = &e;
                landed = nullptr;
            }
            break;
        case pearl_arrival: {
            if (!pearls) break;
            const auto key = pearl_owner(pearl, e);
            const auto at = unpack(e);
            if (landed || !within_border(at) || std::abs(at.y) > 4096. || block_of(at) != pos)
                throw std::logic_error("invalid pearl destination");
            landed = &e;
            const auto who = online_.find({key.hi, key.lo});
            if (who == online_.end()) break;
            auto& p = players_.at(who->second);
            auto& c = clients_.at(p.id);
            // A cross-level respawn already carried this relocation.
            if (p.dimension != level || c.transfer_slot) break;
            if (c.teleport == INT32_MAX) throw std::overflow_error("teleport number exhausted");
            p.awaiting_position = true;
            out.send(p.id, wire_.player_position(++c.teleport, at, 0, 0, 504));
            break;
        }
        case player_hurt: {
            if (!pearls || static_cast<gameplay::Harm>(e.c & 255) != gameplay::Harm::ender_pearl) break;
            if (!landed || !pearl_follows(*landed, e) || pearl->b != e.a || pearl->c != e.b)
                throw std::logic_error("unmatched pearl injury");
            const auto who = online_.find({e.a, e.b});
            if (who == online_.end()) break;
            auto& p = players_.at(who->second);
            if (p.dimension == level) avatar_damage(p, unpack(*landed), e.c, pos, out);
            break;
        }
        case animal_splash_effect:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                const splash_effect::level effect{e.c};
                if (e.key.phase != Phase::entities || !e.key.root || !e.a || e.a == e.key.root || e.b > 1 ||
                    effect.id() >= gameplay::effects::count || (e.c & 0xfff00000u))
                    throw std::logic_error("invalid animal splash effect");
                view_.splash_effect({level, {e.a}}, e.key.tick + e.b);
            }
            break;
        case player_splash_effect: {
            if (!avatars() || bundle_.rules->id != portal_rules ||
                config_.chunk_projection != ChunkProjection::current) break;
            const auto who = online_.find({e.a, e.b});
            if (who == online_.end()) break;
            const auto& p = players_.at(who->second);
            if (p.dimension != level) break;
            auto& view = AvatarView::of(clients_.at(p.id).avatar);
            const splash_effect::level effect{e.c};
            view.other_hit = true;
            // Instant health and saturation only change the vitals sent
            // after projectile removal. Neither occupies an effect slot.
            if (effect.id() == 5 || effect.id() == 22) break;
            view.splash_shown.set(effect.id());
            const auto bits = static_cast<std::uint8_t>((effect.ambient() ? 1 : 0) | (effect.particles() ? 2 : 0) |
                                                        (effect.icon() ? 4 : 0) | (effect.added() ? 8 : 0));
            out.send(p.id, wire_.update_mob_effect(p.number, effect.id(), effect.amplifier(), effect.duration(), bits));
            if (!effect.added()) break;
            using Sound = server::Wire::PlayerSound;
            static const auto bad = gameplay::effects::id("bad_omen"), trial = gameplay::effects::id("trial_omen"),
                              raid = gameplay::effects::id("raid_omen");
            if (effect.id() == bad || effect.id() == trial || effect.id() == raid) {
                const auto sound = effect.id() == bad ? Sound::bad_omen :
                                   effect.id() == trial ? Sound::trial_omen : Sound::raid_omen;
                send(nearby(p.position, 16, level), wire_.player_sound(sound, p.position, 1, 1,
                     static_cast<std::int64_t>(sound_seed_++)));
            }
            break;
        }
        case splash_extinguished: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            using Subject = splash_extinguish::Subject;
            using Category = server::Wire::SoundCategory;
            const auto subject = splash_extinguish::subject(e);
            if (e.key.phase != Phase::entities || !e.key.root || subject == Subject{})
                throw std::logic_error("invalid splash quench");
            if (subject != Subject::player) {
                view_.defer_fire_flag({level, {e.a}}, e.key.tick, true);
                if (bundle_.protocol == 769) break;
            }
            const auto at = splash_extinguish::origin(e);
            auto listeners = nearby(at, 16, level);
            if (bundle_.protocol == 769) {
                if (auto who = online_.find({e.a, e.b}); who != online_.end()) std::erase(listeners, who->second);
            }
            if (listeners.empty()) break;
            const auto category = subject == Subject::player ? Category::player :
                                  subject == Subject::hostile ? Category::hostile : Category::neutral;
            const auto seed = static_cast<std::int64_t>(sound_seed_++);
            gameplay::LevelRandom draw(seed);
            const float first = draw.next_float();
            const float pitch = 1.6f + (first - draw.next_float()) * .4f;
            send(listeners, wire_.player_sound(server::Wire::PlayerSound::extinguish_fire, at, .7f, pitch, seed, category));
            break;
        }
        case splash_hit:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                if (e.key.phase != Phase::entities || !e.a || e.a != e.key.root || (e.b != 2002 && e.b != 2007) ||
                    e.c > UINT32_MAX)
                    throw std::logic_error("invalid splash impact");
                const auto color = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(e.c));
                const Vec3 at{double(pos.x), double(pos.y), double(pos.z)};
                send(nearby(at, 64, level), wire_.level_event(static_cast<std::int32_t>(e.b), wire_pos(pos), color));
            }
            break;
        case bottle_hit:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                bottle_end = i + bottle_awards(std::span{events}.subspan(i));
                // Measure from the event coordinates, even when the
                // displaced orbs land in the neighboring cell on 1.21.8.
                const Vec3 at{double(pos.x), double(pos.y), double(pos.z)};
                send(nearby(at, 64, level), wire_.level_event(2002, wire_pos(pos), -13083194));
            }
            break;
        case egg_hit: case snowball_hit:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                if (e.key.phase != Phase::entities || !e.a || e.key.root != e.a || std::uint32_t(e.c) > 2)
                    throw std::logic_error("misplaced projectile impact");
                view_.burst_throw({level, {e.a}}, out, animal_frames);
            }
            break;
        case splash_throw_sound:
        case pearl_throw_sound: case bottle_throw_sound: case egg_throw_sound: case snowball_throw_sound:
        case arrow_shot_sound: case arrow_hit_sound: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            const bool hit = e.kind == arrow_hit_sound;
            const auto coord = [](std::uint64_t n) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(n)); };
            const auto x = coord(e.b >> 32), z = coord(e.b), y = coord(e.c >> 32);
            const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.c));
            const auto listeners = nearby({x / 8., y / 8., z / 8.}, 16, level);
            if (!hit && e.kind != arrow_shot_sound) {
                const bool egg = e.kind == egg_throw_sound;
                const bool bottle = e.kind == bottle_throw_sound;
                const bool pearl = e.kind == pearl_throw_sound;
                const bool splash = e.kind == splash_throw_sound;
                const auto projectile = splash ? EntityKind::splash :
                                        pearl ? EntityKind::ender_pearl : bottle ? EntityKind::experience_bottle :
                                        egg ? EntityKind::egg : EntityKind::snowball;
                auto key = e.key;
                ++key.seq;
                if (e.key.phase != Phase::commands || !e.a || i + 1 >= events.size() ||
                    events[i + 1].kind != entity_spawned || events[i + 1].key != key ||
                    events[i + 1].dimension != level || events[i + 1].a != e.a ||
                    events[i + 1].c != std::to_underlying(projectile))
                    throw std::logic_error("unlinked projectile throw");
                const auto seed = static_cast<std::int64_t>(sound_seed_++);
                if (splash) send(listeners, wire_.splash_sound(x, y, z, pitch, seed));
                else if (pearl) send(listeners, wire_.pearl_sound(x, y, z, pitch, seed));
                else if (bottle) send(listeners, wire_.bottle_sound(x, y, z, pitch, seed));
                else if (egg) send(listeners, wire_.egg_sound(x, y, z, pitch, seed));
                else send(listeners, wire_.snowball_sound(x, y, z, pitch, seed));
                break;
            }
            send(listeners, wire_.arrow_sound(hit, x, y, z, pitch, static_cast<std::int64_t>(sound_seed_++)));
            if (!hit) {
                if (shot_timer) {
                    const auto id = shot_timer->first;
                    clients_.at(id).avatar->cooldowns.start(id, std::move(shot_timer->second), wire_, out);
                    shot_timer.reset();
                }
                view_.finish_shot({level, {e.a}}, out);
            }
            break;
        }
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
            if (i + 1 >= events.size()) throw std::logic_error("missing strike");
            const auto& target = events[i + 1];
            if (target.kind == animal_strike || target.kind == endermite_hurt) {
                if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
                const auto group = std::span{events}.subspan(i);
                const bool secondary = target.c & strike::secondary;
                if (secondary != !melee.empty() || (secondary && !(melee[1].c & strike::sweep)))
                    throw std::logic_error("unpaired animal sweep");
                melee_contact(group, shooter, out, animal_frames);
                if (!secondary) melee = group;
                if (target.c & strike::killed) {
                    melee_death = EntityView::Target{level, {target.a}};
                    mite_reward = target.kind == endermite_hurt;
                }
                break;
            }
            if (target.kind != player_strike) throw std::logic_error("missing strike");
            const auto* impulse = i + 2 < events.size() && events[i + 2].kind == player_impulse ? &events[i + 2] : nullptr;
            if (bool(target.c & strike::impulse) != bool(impulse)) throw std::logic_error("missing impulse");
            if (!(target.c & (strike::secondary | strike::thorns))) {
                auto group = std::span{events}.subspan(i);
                avatar_strike(group, out);
                release_swings(e);
            }
            break;
        }
        case container_use:
            container_receipt(e, i);
            break;
        case player_slot_changed: case player_experience_changed: case player_level_reached: {
            auto owner = online_.find({e.a, e.b});
            if (owner == online_.end()) break;
            auto& client = clients_.at(owner->second);
            if (e.kind == player_slot_changed) {
                if (i < receipt_end) break;
                const auto slot = static_cast<int>(e.c >> 48);
                if (shearing && shearing->dimension == level && shearing->key.phase == e.key.phase &&
                    shearing->key.root == e.key.root && shearing->b == e.a && shearing->c == e.b) {
                    shearing = nullptr;
                    // Breakage belongs to viewers of the player, independent
                    // of the audible range around the sheep.
                    const auto actor = owner->second;
                    if (slot >= hotbar_first && slot <= offhand_slot && players_.at(actor).dimension == level &&
                        (e.c & ((std::uint64_t{1} << 48) - 1)) == pack_stack({})) {
                        const auto event = wire_.entity_event(players_.at(actor).number, slot == offhand_slot ? 48 : 47);
                        send_animal(actor, event);
                        if (const auto seen = followers_.find(actor); seen != followers_.end())
                            for (auto id : seen->second) send_animal(id, event);
                    }
                }
                if (hand && hand->id == owner->second && hand->slot == slot && throw_receipt(client, e, i)) {
                    hand.reset();
                    break;
                }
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
    if (!melee.empty()) finish_melee(nullptr);
    if (fatal_impact) finish_impact();
    if (!grants.empty()) finish_grants();
    view_.finish_births(family, out);
}

} // namespace circuit::view
