// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "cart_sound.hpp"
#include "../gameplay/mount.hpp"
#include "../gameplay/boat.hpp"
#include <circuit/gameplay/items.hpp>
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;

namespace {
[[noreturn]] void invalid_cart() { throw std::logic_error("inconsistent frozen minecart receipt"); }
}

std::optional<gameplay::Entity> Sessions::cart_image(const runtime::Engine& engine, EntityView::Target target) const {
    if (prefix_ && engine.time() != prefix_->target) {
        const auto& snapshot = prefix_->snapshot;
        if (snapshot.captured.contains(target)) return std::nullopt;
        if (const auto it = snapshot.carts.find(target); it != snapshot.carts.end()) return it->second;
    }
    return engine.entity(target.first, target.second);
}

void Sessions::check_cart(const Command& command, const MenuNotice& notice,
                          std::span<const gameplay::Entity>& births, CartUpdates& updates,
                          std::set<EntityView::Target>& removed,
                          std::map<EntityView::Target, gameplay::Entity>& spawned) const {
    using enum TraceKind;
    using Kind = gameplay::EntityKind;
    auto events = std::span{notice.events};
    if (events.empty()) invalid_cart();
    const auto level = command.dimension;
    if (events.front().kind == command_rejected) {
        if (events.size() != 1) invalid_cart();
        return;
    }
    // Attacks execute in the player combat dispatcher, which appends the
    // outcome after the action. Planned menu commands emit the outcome first.
    if ((notice.attack ? events.back() : events.front()).kind != command_applied) invalid_cart();
    events = notice.attack ? events.first(events.size() - 1) : events.subspan(1);
    const auto alive = [&](EntityView::Target target) {
        return !removed.contains(target) && (!prefix_ || !prefix_->snapshot.captured.contains(target));
    };
    const auto spawn = [&](Kind kind) -> const gameplay::Entity& {
        if (events.size() < 3 || births.empty()) invalid_cart();
        const auto& birth = events.front();
        const auto& body = births.front();
        const EntityView::Target target{level, body.id};
        const auto same = [&](const TraceRecord& r, TraceKind code, Vec3 v) {
            return r.kind == code && r.pos == birth.pos && r.a == double_bits(v.x) &&
                   r.b == double_bits(v.y) && r.c == double_bits(v.z);
        };
        if (birth.kind != entity_spawned || !birth.a || birth.a == UINT64_MAX ||
            body.kind != kind || body.id.value != birth.a || !body.matches_kind() || !body.supports_cart(bundle_) ||
            gameplay::entity_payload_fault(body) || birth.c != std::to_underlying(kind) ||
            birth.b != gameplay::entity_payload(body) || !within_border(body.position) ||
            !std::isfinite(body.position.y) || birth.pos != block_of(body.position) ||
            !finite(body.velocity) || body.tick_count || body.returns ||
            !same(events[1], entity_spawn_position, body.position) ||
            !same(events[2], entity_spawn_velocity, body.velocity) ||
            !alive(target) || (prefix_ && prefix_->snapshot.spawned.contains(target)) ||
            !spawned.emplace(target, body).second) invalid_cart();
        events = events.subspan(3);
        births = births.subspan(1);
        return body;
    };
    using Ride = PlayerBoat::Action;
    if (const auto* cut = contracts::get_if<PlayerUseAnimal>(&command.body)) {
        if (bundle_.protocol != 772 || cut->sneaking || events.empty() || events.front().kind != mount_equipment ||
            events.front().a != cut->target.value || events.front().b > 1 || events.front().c) invalid_cart();
        const bool worn = events.front().b == 1;
        std::optional<contracts::TraceKind> heard;
        events = events.subspan(1);
        if (!events.empty() && (worn ? events.front().kind == ghast_shear || events.front().kind == armor_shear :
                                       events.front().kind == saddle_shear)) {
            if (events.front().a != cut->target.value) invalid_cart();
            heard = events.front().kind;
            events = events.subspan(1);
        }
        const auto& drop = spawn(Kind::item);
        const bool harness = worn && gameplay::detail::mounts::harness(drop.item().stack.item);
        if (worn) updates[{level, cut->target}].vehicle = harness ? Kind::happy_ghast : Kind::horse;
        if ((heard && worn && (*heard == ghast_shear) != harness) ||
            (!worn && drop.item().stack.item != gameplay::items::saddle) || drop.item().stack.count != 1 ||
            drop.item().pickup_delay != 10 || events.size() > 1) invalid_cart();
        if (!events.empty() && (events.front().kind != player_slot_changed ||
            PlayerKey{events.front().a, events.front().b} != cut->player)) invalid_cart();
        return;
    }
    if (const auto* ride = contracts::get_if<PlayerMount>(&command.body)) {
        using Move = PlayerMount::Action;
        const EntityView::Target target{level, ride->target};
        if (!alive(target)) invalid_cart();
        auto& check = updates[target];
        check.mount = true;
        check.aboard[ride->player] = ride->action != Move::leave;
        if (ride->action == Move::move) {
            if (!events.empty() && events.front().kind == camel_pose) {
                if (events.size() > 2 || events.front().a != ride->target.value || events.front().c ||
                    events.front().b > INT64_MAX || (events.size() == 2 &&
                    (events[1].kind != camel_stand || events[1].a != ride->target.value))) invalid_cart();
                check.pose = static_cast<std::int64_t>(events.front().b);
                check.vehicle = Kind::camel;
                check.pos = events.front().pos;
                return;
            }
            check.ride = *ride;
            check.pos = block_of(ride->position);
            for (const auto& e : events)
                if (e.kind != entity_changed_chunk || e.b == e.c || !e.a ||
                    (e.a == ride->target.value && (e.pos != *check.pos || e.c != pack_chunk(chunk_of(e.pos)))))
                    invalid_cart();
        } else if (ride->action == Move::open || ride->action == Move::leave) {
            if (ride->action == Move::leave && !events.empty() && events.front().kind == goggles_up) {
                if (bundle_.protocol != 772 || events.front().a != ride->target.value ||
                    (check.vehicle && *check.vehicle != Kind::happy_ghast)) invalid_cart();
                check.vehicle = Kind::happy_ghast;
                events = events.subspan(1);
            }
            if (events.size() != 1) invalid_cart();
            const auto& e = events.front();
            if (e.kind != (ride->action == Move::open ? mount_open : mount_leave) ||
                e.a != ride->target.value || PlayerKey{e.b,e.c} != ride->player ||
                (check.pos && *check.pos != e.pos)) invalid_cart();
            check.pos = e.pos;
        } else if (ride->action == Move::boost) {
            if (events.empty() || events.size() > 3) invalid_cart();
            const auto& effect = events.front();
            if ((effect.kind != pig_boost && effect.kind != strider_boost) || effect.a != ride->target.value ||
                effect.b < 140 || effect.b > 980 || effect.c < hotbar_first || effect.c > offhand_slot ||
                (effect.c == offhand_slot) != bool(ride->data) || (check.pos && *check.pos != effect.pos))
                invalid_cart();
            check.rod_boost = static_cast<std::uint16_t>(effect.b);
            const auto type = effect.kind == pig_boost ? Kind::pig : Kind::strider;
            if (check.vehicle && *check.vehicle != type) invalid_cart();
            check.vehicle = type;
            check.pos = effect.pos;
            if (events.size() >= 2 && (events[1].kind != player_slot_changed || events[1].c >> 48 != effect.c ||
                PlayerKey{events[1].a, events[1].b} != ride->player)) invalid_cart();
            if (events.size() == 3 && (events[2].kind != player_bow_broken || events[2].c != effect.c ||
                PlayerKey{events[2].a, events[2].b} != ride->player)) invalid_cart();
        } else if (ride->action == Move::jump) {
            if (events.size() > 1 || (!events.empty() && (events.front().a != ride->target.value ||
                (events.front().kind != horse_jump && events.front().kind != camel_dash)))) invalid_cart();
        } else if (!events.empty()) invalid_cart();
        return;
    }
    const auto* boat = contracts::get_if<PlayerBoat>(&command.body);
    if (boat && boat->action == Ride::place) {
        const auto& hull = spawn(Kind::boat);
        const auto& data = hull.boat();
        auto yaw = std::remainder(boat->yaw, 360.f);
        if (yaw >= 180.f) yaw -= 360.f;
        if (data.yaw != yaw || data.fittings.present() || data.status || data.last_dy ||
            data.ride.read().active() || hull.velocity != Vec3{} || events.size() > 1) invalid_cart();
        if (!events.empty()) {
            const auto& cost = events.front();
            if (cost.kind != player_slot_changed || PlayerKey{cost.a, cost.b} != boat->player ||
                (cost.c >> 48) != boat->data) invalid_cart();
        }
        auto& check = updates[{level, hull.id}];
        check.vehicle = Kind::boat;
        check.kind = data.load.type();
        check.pos = block_of(hull.position);
        check.paddles = 0;
        return;
    }
    // Opening a sealed chest boat reports cargo changes just like a chest cart.
    if (boat && boat->action != Ride::strike && boat->action != Ride::open) {
        const EntityView::Target target{level, boat->target};
        if (!alive(target)) invalid_cart();
        auto& check = updates[target];
        if (boat->action == Ride::rail_input) {
            if (!events.empty() || (check.vehicle && *check.vehicle != Kind::minecart)) invalid_cart();
            check.vehicle = Kind::minecart;
            check.kind = gameplay::CartType::passenger;
            check.rail_input = boat->data;
            check.aboard[boat->player] = true;
            return;
        }
        if (boat->action == Ride::board || boat->action == Ride::leave) check.rail_input.reset();
        if (boat->action != Ride::board && boat->action != Ride::leave) {
            if (check.vehicle && *check.vehicle != Kind::boat) invalid_cart();
            check.vehicle = Kind::boat;
        } else if (check.vehicle && *check.vehicle != Kind::boat && *check.vehicle != Kind::minecart)
            invalid_cart();
        // The boat, or a creature that sits before or behind its middle, comes
        // over another column.
        const auto crosses = [&](const TraceRecord& e, BlockPos hull) {
            if (e.kind != entity_changed_chunk || !e.a || e.b == e.c || e.c != pack_chunk(chunk_of(e.pos)) ||
                std::abs(e.pos.x - hull.x) > 1 || std::abs(e.pos.z - hull.z) > 1 ||
                (e.a == boat->target.value && e.pos != hull)) invalid_cart();
            if (e.a != boat->target.value) check.crossed[e.a] = e.c;
        };
        const auto paddles = [&](const TraceRecord& e, unsigned bits) {
            if (e.kind != boat_paddles || e.a != boat->target.value || e.b > 3 || e.b == e.c ||
                e.c != bits || (check.paddles && *check.paddles != e.b) ||
                (check.pos && *check.pos != e.pos)) invalid_cart();
            check.paddles = static_cast<std::uint8_t>(bits);
            check.pos = e.pos;
        };
        if (boat->action == Ride::paddles) {
            if (events.size() > 1) invalid_cart();
            if (!events.empty()) paddles(events.front(), boat->data);
            else if (check.paddles && *check.paddles != boat->data) invalid_cart();
            check.paddles = boat->data;
            check.aboard[boat->player] = true;
        } else if (boat->action == Ride::move) {
            check.pos = block_of(boat->position);
            check.motion = *boat;
            check.aboard[boat->player] = true;
            std::set<std::uint64_t> crossing;
            for (const auto& event : events) {
                if (!crossing.insert(event.a).second || crossing.size() > 2) invalid_cart();
                crosses(event, *check.pos);
            }
        } else {
            const bool board = boat->action == Ride::board;
            if (!board && events.size() == 2) {
                paddles(events.front(), 0);
                events = events.subspan(1);
            }
            if (events.empty()) invalid_cart();
            const auto& e = events.back();
            if (e.kind != (board ? boat_board : boat_leave) || e.a != boat->target.value ||
                PlayerKey{e.b, e.c} != boat->player || (check.pos && *check.pos != e.pos) ||
                (check.aboard.contains(boat->player) && check.aboard.at(boat->player) == board)) invalid_cart();
            if (events.size() > 1) {
                if (!board || events.size() != 2 || events[0].a == e.a) invalid_cart();
                crosses(events[0], e.pos);
            }
            check.pos = e.pos;
            check.aboard[boat->player] = board;
        }
        return;
    }
    if (const auto* hand = contracts::get_if<PlayerUse>(&command.body)) {
        const auto& body = spawn(Kind::minecart);
        const auto pos = hand->pos;
        const auto& load = body.minecart().load;
        // With the improvements, placement projects the cell center onto
        // the track. On a bend this is the midpoint between two rail ends.
        const bool improved = config_.data && config_.data->game && config_.data->game->minecart_improvements;
        const auto rest = improved ? pos.y + .1 : pos.y + .0625;
        const auto dx = std::abs(body.position.x - (pos.x + .5));
        const auto dz = std::abs(body.position.z - (pos.z + .5));
        const bool straight = dx == 0 && dz == 0 && (body.position.y == rest || body.position.y == rest + .5);
        const bool bend = improved && dx == .25 && dz == .25 && body.position.y == rest;
        if ((!straight && !bend) ||
            body.velocity != Vec3{} || (load && (load->disabled || load->reversed || load->hurt || load->damage ||
            load->type == gameplay::CartType::spawner))) invalid_cart();
        const auto item = load.type() == gameplay::CartType::command ? CartItem::command :
                          load.type() == gameplay::CartType::furnace ? CartItem::furnace :
                          load.type() == gameplay::CartType::tnt ? CartItem::tnt : CartItem::standard;
        if (item != hand->cart_item ||
            (item == CartItem::command && std::get<CommandCart>(load->device) != CommandCart{CommandRecord(CommandMemory{})}) ||
            (item == CartItem::furnace && std::get<FurnaceCart>(load->device) != FurnaceCart{}) ||
            (item == CartItem::tnt && std::get<ExplosiveCart>(load->device) != ExplosiveCart{})) invalid_cart();
        if (hand->survival) {
            if (events.size() != 1 || events.front().kind != player_slot_changed ||
                (events.front().c >> 48) != hand->slot) invalid_cart();
        } else if (!events.empty()) invalid_cart();
        auto& check = updates[{level, body.id}];
        check.vehicle = Kind::minecart;
        check.kind = load.type();
        check.pos = pos;
        return;
    }

    if (const auto* cart = contracts::get_if<PlayerCart>(&command.body); cart || boat) {
        const EntityView::Target target{level, boat ? boat->target : cart->target};
        if (!alive(target)) invalid_cart();
        const auto kind = boat ? Kind::boat : Kind::minecart;
        auto& shape = updates[target].vehicle;
        if (shape && *shape != kind) invalid_cart();
        shape = kind;
        if (cart && cart->stoke) {
            if (events.size() > 1) invalid_cart();
            if (!events.empty()) {
                const auto& changed = events.front();
                const auto slot = changed.c >> 48;
                if (changed.kind != player_slot_changed || PlayerKey{changed.a, changed.b} != cart->player ||
                    (cart->hand ? slot != offhand_slot : slot < hotbar_first || slot >= offhand_slot)) invalid_cart();
            }
            auto& check = updates[target];
            if (check.kind && *check.kind != gameplay::CartType::furnace) invalid_cart();
            check.kind = gameplay::CartType::furnace;
            return;
        }
        if (!notice.attack) {
            auto& check = updates[target];
            check.inventory = true;
            std::size_t next = 0;
            for (const auto& event : events) {
                const auto index = static_cast<std::size_t>(event.b >> 48);
                if (event.kind != (boat ? boat_slot_changed : cart_slot_changed) ||
                    event.a != target.second.value || index < next || index >= 27 ||
                    (event.b & ((1ULL << 48) - 1)) || !event.c || event.c >> 48 ||
                    (check.pos && *check.pos != event.pos) || check.slots.contains(index)) invalid_cart();
                check.pos = event.pos;
                check.slots[index] = event.c;
                next = index + 1;
            }
            return;
        }
        if (events.size() < 2) invalid_cart();
        const auto& swing = events[0];
        const auto& hit = events[1];
        if (swing.kind != player_attack || PlayerKey{swing.a, swing.b} != notice.player ||
            swing.c != command.admission || hit.kind != (boat ? boat_struck : cart_struck) || hit.a != target.second.value ||
            hit.b > UINT32_MAX || hit.c > 2) invalid_cart();
        events = events.subspan(2);
        if (hit.b) {
            const auto damage = std::bit_cast<float>(static_cast<std::uint32_t>(hit.b));
            auto& check = updates[target];
            if (!(damage > 0) || !std::isfinite(damage) || events.size() > 1 ||
                (check.pos && *check.pos != hit.pos)) invalid_cart();
            if (boat && (damage > 40.f || !events.empty())) invalid_cart();
            if (damage > 40.f) {
                if (check.kind && *check.kind != gameplay::CartType::tnt) invalid_cart();
                check.kind = gameplay::CartType::tnt;
                check.primed = true;
            }
            if (!events.empty()) {
                const auto& cue = events.front();
                auto key = hit.key;
                ++key.seq;
                if (damage <= 40.f || !cart_event::priming(cue) || cue.key != key || cue.a != hit.a ||
                    cue.pos != hit.pos || cue.dimension != level) invalid_cart();
            }
            check.damage = damage;
            check.pos = hit.pos;
            return;
        }
        while (!events.empty() && events.front().kind == entity_spawned) spawn(Kind::item);
        if (events.empty() || events.front().kind != entity_removed || events.front().a != target.second.value ||
            events.front().pos != hit.pos || events.front().c ||
            events.front().b != std::to_underlying(gameplay::RemovalReason::hurt) ||
            !removed.insert(target).second) invalid_cart();
        updates.erase(target);
        events = events.subspan(1);
        // A cart puts a creature down beside the track before releasing it.
        // The landing cell can be in the next column.
        if (!boat && !events.empty() && events.front().kind == entity_changed_chunk) {
            const auto& move = events.front();
            if (events.size() < 2 || events[1].kind != boat_release || events[1].b != move.a ||
                move.a == hit.a || move.b == move.c || move.b != pack_chunk(chunk_of(hit.pos)) ||
                move.c != pack_chunk(chunk_of(move.pos)) ||
                std::abs(std::int64_t{move.pos.x} - hit.pos.x) > 1 ||
                std::abs(std::int64_t{move.pos.z} - hit.pos.z) > 1) invalid_cart();
            events = events.subspan(1);
        }
        std::set<PlayerKey> riders;
        std::set<std::uint64_t> creatures;
        bool stopped{};
        while (!events.empty() && events.front().kind != entity_spawned) {
            const auto& e = events.front();
            if (e.a != hit.a || e.pos != hit.pos) invalid_cart();
            if (boat && e.kind == boat_paddles && e.b && e.b <= 3 && !e.c && !stopped) stopped = true;
            else if (e.kind == boat_leave) {
                if (PlayerKey{e.b, e.c} == PlayerKey{} || !riders.emplace(e.b, e.c).second) invalid_cart();
            } else if (e.kind == boat_release) {
                if (!e.b || e.b == hit.a || e.c || !creatures.insert(e.b).second) invalid_cart();
            } else invalid_cart();
            if (riders.size() + creatures.size() > (boat ? 2U : 1U)) invalid_cart();
            events = events.subspan(1);
        }
        if (!events.empty()) spawn(Kind::item);
        if (!events.empty()) invalid_cart();
        return;
    }

    CartUpdate* check{};
    const auto* click = contracts::get_if<ContainerClick>(&command.body);
    if (click) {
        const EntityView::Target target{level, click->cart};
        if (!alive(target)) invalid_cart();
        check = &updates[target];
        check->inventory = true;
    }
    while (!events.empty()) {
        const auto& event = events.front();
        if (event.kind == entity_spawned) {
            spawn(Kind::item);
            continue;
        }
        if (check && ((event.kind >= mount_equipment && event.kind <= camel_saddle) ||
                      event.kind == pack_slot || event.kind == llama_dress)) {
            if (event.a != click->cart.value || (check->pos && *check->pos != event.pos) ||
                (event.kind != mount_equipment && event.kind != horse_saddle &&
                 event.kind != horse_dress && event.kind != camel_saddle &&
                 event.kind != llama_dress && event.kind != pack_slot)) invalid_cart();
            check->mount = true;
            check->pos = event.pos;
            if (event.kind == mount_equipment || event.kind == pack_slot) {
                if (event.c >> 48 || (event.kind == pack_slot ? event.b < 2 || event.b > 16 : event.b > 1))
                    invalid_cart();
                check->slots[event.b] = event.c;
            }
        } else if ((event.kind == cart_slot_changed || event.kind == boat_slot_changed) && check) {
            const auto kind = event.kind == boat_slot_changed ? Kind::boat : Kind::minecart;
            if (check->vehicle && *check->vehicle != kind) invalid_cart();
            check->vehicle = kind;
            if (event.a != click->cart.value || (event.b >> 48) >= 27 || (event.c >> 48) ||
                (check->pos && *check->pos != event.pos)) invalid_cart();
            check->pos = event.pos;
            const auto index = static_cast<std::size_t>(event.b >> 48);
            const auto previous = check->slots.find(index);
            if (previous != check->slots.end() && previous->second != (event.b & ((1ULL << 48) - 1))) invalid_cart();
            check->slots[index] = event.c;
        } else if (event.kind != player_slot_changed || event.c >> 48 > player_slots) invalid_cart();
        events = events.subspan(1);
    }
}

void Sessions::check_carts(const runtime::CommandPrefix& receipt, const CartUpdates& expected) const {
    if (receipt.carts.size() != expected.size()) invalid_cart();
    using Target = EntityView::Target;
    std::map<PlayerKey, Target> riders;
    std::set<PlayerKey> released;
    std::set<Target> creatures, dropped;
    for (const auto& event : receipt.events) {
        if (event.kind == TraceKind::boat_leave || event.kind == TraceKind::mount_leave) released.insert({event.b, event.c});
        if (event.kind == TraceKind::boat_release) dropped.insert({event.dimension, {event.b}});
    }
    for (const auto& [target, body] : receipt.carts) {
        const auto it = expected.find(target);
        if (it == expected.end() || body.id != target.second || !body.matches_kind() ||
            gameplay::entity_payload_fault(body) || !within_border(body.position) ||
            !std::isfinite(body.position.y) || !finite(body.velocity)) invalid_cart();
        const auto& check = it->second;
        if (gameplay::detail::mounts::rideable(body.kind)) {
            const auto passengers = gameplay::detail::mounts::passengers(body);
            const bool pig = body.kind == gameplay::EntityKind::pig;
            if (!gameplay::detail::mounts::mount(body.kind) && check.inventory) invalid_cart();
            if (check.pack_width && gameplay::detail::mounts::columns(body) != *check.pack_width) invalid_cart();
            if (check.pose && (body.kind != gameplay::EntityKind::camel ||
                std::get<MountData>(body.mob().equipped().profile.data).last_pose != *check.pose)) invalid_cart();
            if (check.rod_boost) {
                const auto matches = [&](const auto& state) {
                    return state.boost == *check.rod_boost && state.remaining == *check.rod_boost;
                };
                if (!gameplay::detail::mounts::rod_mount(body.kind) ||
                    !(pig ? matches(body.animal().pig.read()) : matches(body.mob().equipped()))) invalid_cart();
            }
            if ((!check.mount && !check.inventory) || (check.vehicle && *check.vehicle != body.kind) ||
                check.motion || check.paddles ||
                check.damage || check.primed || check.kind || check.edit || body.returns ||
                (check.pos && *check.pos != block_of(body.position))) invalid_cart();
            if (check.ride) {
                const auto& move = *check.ride;
                if (body.position != move.position || body.on_ground != move.data || body.velocity != Vec3{})
                    invalid_cart();
                if (pig) {
                    auto pose = body.animal_traits();
                    const auto yaw = std::fmod(move.yaw, 360.f);
                    if (pose.angles() && (pose.yaw != yaw || pose.pitch != move.pitch)) invalid_cart();
                    if (body.animal().activity.walking() && body.animal().activity.yaw != (yaw < 0 ? yaw + 360.f : yaw))
                        invalid_cart();
                } else if (body.mob().yaw != move.yaw || body.mob().pitch != move.pitch) invalid_cart();
            }
            for (const auto& [index, packed] : check.slots)
                if (index >= gameplay::detail::mounts::slots(body) ||
                    pack_stack(gameplay::detail::mounts::equipped(body, static_cast<unsigned>(index))) != packed)
                    invalid_cart();
            for (auto key : passengers) {
                if (key == PlayerKey{}) continue;
                if (!riders.emplace(key, target).second || !gameplay::detail::mounts::adult(body)) invalid_cart();
                released.erase(key);
                const auto rider = receipt.riders.find(key);
                if (rider == receipt.riders.end() || rider->second.vehicle != body.id ||
                    rider->second.dimension != target.first || rider->second.position != gameplay::detail::mounts::seat(body))
                    invalid_cart();
            }
            for (const auto& [key, aboard] : check.aboard)
                if (std::ranges::contains(passengers, key) != aboard) invalid_cart();
            continue;
        }
        if (check.mount || (body.kind != gameplay::EntityKind::minecart && body.kind != gameplay::EntityKind::boat) ||
            !body.supports_cart(bundle_)) invalid_cart();
        const auto& cart = body.vehicle_load();
        if (check.vehicle && *check.vehicle != body.kind) invalid_cart();
        {
            const bool rail = body.kind == gameplay::EntityKind::minecart;
            const auto& ride = body.vehicle_ride().read();
            if (check.rail_input && (!rail || (ride.seats[0].occupied() && body.minecart().input != *check.rail_input)))
                invalid_cart();
            if (rail && (check.paddles || check.motion ||
                         (!check.aboard.empty() && cart.type() != gameplay::CartType::passenger))) invalid_cart();
            if ((check.paddles && ride.paddles != *check.paddles) ||
                (check.motion && (body.position != check.motion->position || body.boat().yaw != check.motion->yaw ||
                                  body.boat().fittings.pitch != check.motion->pitch || body.on_ground != check.motion->data ||
                                  body.velocity != Vec3{}))) invalid_cart();
            for (const auto& seat : ride.seats) {
                if (seat.player != PlayerKey{}) {
                    if (!riders.emplace(seat.player, target).second) invalid_cart();
                    released.erase(seat.player);
                    const auto it = receipt.riders.find(seat.player);
                    auto feet = body.position;
                    feet.y -= !rail && body.boat().raft() ? .1 : .4125;
                    if (it == receipt.riders.end() || it->second.vehicle != body.id ||
                        it->second.position != feet || it->second.dimension != target.first) invalid_cart();
                } else if (seat.creature.value) {
                    const Target key{target.first, seat.creature};
                    if (!creatures.insert(key).second) invalid_cart();
                    dropped.erase(key);
                    const auto it = receipt.passengers.find(key);
                    if (it == receipt.passengers.end()) invalid_cart();
                    if (!gameplay::detail::boats::seated(body, it->second)) invalid_cart();
                    if (const auto over = check.crossed.find(seat.creature.value); over != check.crossed.end() &&
                        over->second != pack_chunk(chunk_of(block_of(it->second.position)))) invalid_cart();
                }
            }
            for (const auto& [key, aboard] : check.aboard)
                if (std::ranges::any_of(ride.seats, [&](const auto& seat) { return seat.player == key; }) != aboard)
                    invalid_cart();
        }
        if ((check.inventory && (!gameplay::CartData::capacity(cart.type()) || cart->loot)) ||
            (check.kind && *check.kind != cart.type()) ||
            (check.primed && (cart.type() != gameplay::CartType::tnt ||
                              std::get<ExplosiveCart>(cart->device).fuse < 0)) ||
            (check.damage && (!cart || cart->damage != *check.damage || cart->hurt != 10)) ||
            (check.pos && *check.pos != block_of(body.position))) invalid_cart();
        if (check.edit) {
            const auto& memory = *std::get<CommandCart>(cart->device).program;
            if (memory.command != check.edit->first || memory.track != check.edit->second || memory.success)
                invalid_cart();
        }
        for (const auto& [index, packed] : check.slots)
            if (!cart || index >= cart->slots.size() || pack_stack(cart->slots[index]) != packed) invalid_cart();
    }
    for (const auto& [key, player] : receipt.riders) {
        if ((!riders.contains(key) && (!released.contains(key) || player.vehicle.value)) ||
            !within_border(player.position) || !std::isfinite(player.yaw) || !std::isfinite(player.pitch))
            invalid_cart();
        if (const auto turn = receipt.frozen_players.find(key); turn != receipt.frozen_players.end() &&
            (!turn->second.avatar || *turn->second.avatar != player)) invalid_cart();
    }
    for (const auto& [target, passenger] : receipt.passengers)
        if ((!creatures.contains(target) && !dropped.contains(target)) || passenger.id != target.second ||
            !passenger.matches_kind() || gameplay::entity_payload_fault(passenger) ||
            !within_border(passenger.position)) invalid_cart();
    for (const auto key : released)
        if (!receipt.riders.contains(key)) invalid_cart();
}

void Sessions::frozen_menu(const MenuNotice& notice, const runtime::Engine& engine, net::Outbox& out,
                           std::vector<EntityView::BirthUpdate>& items, std::size_t& staged) {
    using enum TraceKind;
    const bool accepted = notice.events.front().kind != command_rejected;
    const auto level = notice.events.front().dimension;
    const auto action = actions_.extract(notice.admission);
    const auto online = online_.find({notice.player.hi, notice.player.lo});
    const auto* player = online == online_.end() ? nullptr : find(online->second);
    if (player && player->dimension != level) player = nullptr;
    if (player && !action.empty() && player->id == action.mapped().id) {
        const auto& original = action.mapped();
        auto& client = clients_.at(player->id);
        if (client.pending_wear.through == notice.admission) client.pending_wear = {};
        if (client.pending_hands && client.pending_hands->through == notice.admission) {
            client.pending_hands.reset();
            client.refresh_hands = true;
        }
        if (client.avatar) {
            auto timer = client.avatar->cooldowns.resolve(notice.admission);
            if (timer && accepted) client.avatar->cooldowns.start(player->id, std::move(*timer), wire_, out);
        }
        for (const auto pos : original.correct) correct(engine, out, player->id, pos);
        if (original.click && client.window && original.click->window == client.window->id) {
            auto& w = *client.window;
            const auto& click = *original.click;
            if (!accepted || click.unknown || click.state != w.state) w.resync = true;
            for (const auto& [slot, prediction] : click.changed) {
                if (slot < 0 || static_cast<std::size_t>(slot) >= w.remote.size()) w.resync = true;
                else w.remote[slot] = prediction;
            }
            w.carried = click.carried;
        } else if (!accepted && original.boat_move.value) {
            const auto body = cart_image(engine, {level, original.boat_move});
            if (body && body->kind == gameplay::EntityKind::boat)
                out.send(player->id, wire_.move_vehicle(body->position, body->boat().yaw, body->boat().fittings.pitch));
            else if (body && body->kind == gameplay::EntityKind::pig) {
                const auto pose = body->animal_traits();
                out.send(player->id, wire_.move_vehicle(body->position, pose.body_yaw(body->animal().activity.yaw), pose.pitch));
            } else if (body && gameplay::detail::mounts::rideable(body->kind))
                out.send(player->id, wire_.move_vehicle(body->position, body->mob().yaw, body->mob().pitch));
        } else if (!accepted) client.resync = true;
        else if (notice.open.value && original.cart == notice.open) open_cart(*player, notice.open, engine, out);
    }
    for (const auto& e : notice.events) {
        const EntityView::Target target{level, {e.a}};
        if (e.kind == player_bow_broken && player) {
            const auto packet = wire_.entity_event(player->number, e.c == offhand_slot ? 48 : 47);
            out.send(player->id, packet);
            if (const auto seen = followers_.find(player->id); seen != followers_.end())
                for (auto id : seen->second) out.send(id, packet);
        } else if ((e.kind >= mount_board && e.kind <= pig_boost) || e.kind == armor_shear ||
                   (e.kind >= donkey_chest && e.kind <= pack_slot) ||
                   (e.kind >= ghast_harness && e.kind <= goggles_up) ||
                   (e.kind >= lead_tie && e.kind <= knot_break) ||
                   e.kind == armor_shear || e.kind == strider_saddle || e.kind == strider_boost || e.kind == strider_eat) {
            mount_event(e, engine, out, staged);
        } else if (e.kind == merchant_open || e.kind == merchant_slots || e.kind == merchant_trade || e.kind == merchant_closed) {
            if (player) {
                auto& c = clients_.at(player->id);
                c.refresh_hands = true;
                if (e.kind == merchant_closed && c.window && c.window->merchant.value == e.c) {
                    out.send(player->id, wire_.close_screen(c.window->id));
                    c.window.reset();
                    c.grid_resends = 0;
                    c.highlights.erase(c.highlights.lower_bound(player_slots), c.highlights.end());
                }
            }
        } else if (e.kind == resident_status) {
            view_.animal_event(target, out, staged, static_cast<std::int8_t>(e.b));
        } else if (e.kind == villager_talk) {
            const auto coord = [](std::uint64_t n) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(n)); };
            const auto x = coord(e.b >> 32), z = coord(e.b), y = coord(e.c >> 32);
            const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.c));
            const auto audience = nearby({x / 8., y / 8., z / 8.}, 16, level);
            const auto seller = cart_image(engine,{level,{e.a}});
            if (!audience.empty()) out.send(audience, out.share(wire_.villager_sound(
                Profession::none, x, y, z, pitch, static_cast<std::int64_t>(sound_seed_++),
                seller && seller->kind == gameplay::EntityKind::wandering_trader)));
        } else if (e.kind == spawn_egg_child && player) {
            const auto swing = wire_.animate(player->number, e.a ? 3 : 0);
            out.send(player->id, swing);
            if (const auto seen = followers_.find(player->id); seen != followers_.end())
                for (const auto viewer : seen->second) out.send(viewer, swing);
        } else if (e.kind == bundle_use) {
            bundle_feedback(e, false, out);
        } else if (e.kind == entity_spawned) {
            const auto& birth = prefix_->snapshot.spawned.at(target);
            view_.announce(level, birth, out, true, &items);
        } else if (e.kind == entity_removed) {
            (void)view_.retire(target, out, {});
        } else if (e.kind == cart_struck || e.kind == boat_struck) {
            if (notice.events.size() >= 2 && notice.events[notice.events.size() - 2].kind == cart_primed) {
                const auto p = *cart_event::priming(notice.events[notice.events.size() - 2]);
                view_.cart_primed(target, out, staged);
                const auto audience = nearby(p, 16, level);
                if (!audience.empty()) out.send(audience, out.share(cart_sound(wire_, p, sound_seed_++)));
            }
            if (player) {
                using Cue = server::Wire::PlayerSound;
                const auto cue = e.c == 2 ? Cue::attack_sweep : e.c ? Cue::attack_strong : Cue::attack_weak;
                const auto audience = nearby(player->position, 16, level);
                if (!audience.empty())
                    out.send(audience, out.share(wire_.player_sound(cue, player->position, 1, 1,
                                                                  static_cast<std::int64_t>(sound_seed_++))));
            }
            if (e.b) view_.cart_hit(target, std::bit_cast<float>(static_cast<std::uint32_t>(e.b)), out, staged);
        }
    }
    if (notice.attack && player && clients_.at(player->id).avatar) {
        auto& a = *clients_.at(player->id).avatar;
        if (a.attack_admission == notice.admission) a.attack_admission.reset();
        const auto swing = a.swings.extract(notice.admission);
        if (swing.empty()) return;
        if (const auto seen = followers_.find(player->id); seen != followers_.end())
            for (auto hand : swing.mapped())
                for (auto viewer : seen->second) out.send(viewer, wire_.animate(player->number, hand));
    }
}
} // namespace circuit::view
