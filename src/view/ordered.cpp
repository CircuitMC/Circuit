// SPDX-License-Identifier: AGPL-3.0-only
#include "footsteps.hpp"
#include "sessions.hpp"
#include <circuit/gameplay/creature_attributes.hpp>
#include <circuit/gameplay/fireball_direction.hpp>
#include "bulb_event.hpp"
#include <circuit/contracts/conduit_event.hpp>
#include <circuit/contracts/trial_event.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include "cart_sound.hpp"
#include "sound_cue.hpp"
#include "data_command.hpp"
#include "player_label.hpp"
#include "../server/cart_data.hpp"
#include <circuit/contracts/enderman.hpp>
#include <circuit/contracts/sign_event.hpp>
#include "hatching.hpp"
#include "throwable.hpp"
#include "spawner.hpp"
#include "../server/server_data.hpp"
#include "village_label.hpp"
#include "ignition.hpp"
#include "block_sounds.hpp"
#include "mob_voices.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include "avatar.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/bundle_use.hpp>
#include <circuit/contracts/cauldron_contact.hpp>
#include <circuit/contracts/creeper_event.hpp>
#include <circuit/contracts/decorated_pot.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/contracts/splash_extinguish.hpp>
#include <circuit/contracts/container_use.hpp>
#include <circuit/contracts/dispenser_action.hpp>
#include <circuit/contracts/fishing.hpp>
#include <circuit/contracts/trident_launch.hpp>
#include <circuit/contracts/vessel_use.hpp>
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
#include <map>
#include <numbers>
#include <tuple>
#include <stdexcept>
#include <utility>

namespace circuit::view {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using net::ConnId;
namespace {
// Validate every material before broadcasting the first break cue.
std::array<int, 9> assembly_data(const server::BlockPalette& palette, std::span<const TraceRecord> group) {
    if (!golem_assembly(group)) throw std::logic_error("invalid structure assembly");
    const auto kind = group.back().kind;
    const bool snow = kind == TraceKind::snow_golem_built, skull = kind == TraceKind::wither_built;
    std::array<int, 9> states{};
    for (std::size_t i = 0; i < group.size() - 4; ++i) {
        const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(group[i].b));
        if (!state) throw std::logic_error("unknown assembly material");
        if (!snow && i / 3 != 1 && (i % 3 == 2 || (!skull && i % 3 == 0))) {
            if (!state->is_air()) throw std::logic_error("occupied assembly corner");
            continue;
        }
        if (!state->is(gameplay::BlockType::other)) throw std::logic_error("invalid assembly block");
        const auto block = gameplay::registry::block_of(state->registry_state());
        const auto name = block ? gameplay::registry::game_name(*block) : std::string_view{};
        const bool head = i % 3 == 0;
        const bool valid = skull ?
            (head ? name == "wither_skeleton_skull" || name == "wither_skeleton_wall_skull" :
                    name == "soul_sand" || name == "soul_soil") :
            (head ? name == "carved_pumpkin" || name == "jack_o_lantern" :
                    name == (snow ? "snow_block" : "iron_block"));
        if (!valid) throw std::logic_error("wrong assembly material");
        states[i] = ignition::destroyed(palette, group[i].b);
    }
    return states;
}

bool conversion(TraceKind kind) {
    using enum TraceKind;
    return kind == husk_conversion || kind == drowned_conversion || kind == skeleton_conversion || kind == piglin_conversion;
}

// The records of a conversion from the birth of the new body on. A body that
// sat in a boat or minecart leaves its seat between the removal and the end.
std::size_t conversion_size(std::span<const TraceRecord> events) {
    if (events.size() > 4 && conversion(events[4].kind)) return 5;
    return events.size() > 5 && events[4].kind == TraceKind::boat_release && conversion(events[5].kind) ? 6 : 0;
}

EntityView::Conversion conversion_frame(std::span<const TraceRecord> group) {
    using enum TraceKind;
    if (group.size() < 5 || conversion_size(group) != group.size()) throw std::logic_error("incomplete undead conversion");
    const auto& e = group.back();
    const bool frozen = e.kind == skeleton_conversion;
    const bool piglin = e.kind == piglin_conversion;
    const bool dry = e.kind == husk_conversion;
    const auto replacement = piglin ? EntityKind::zombified_piglin : frozen ? EntityKind::stray :
                             dry ? EntityKind::zombie : EntityKind::drowned;
    // A lightning bolt transforms another creature during the bolt's own turn.
    const bool linked = piglin ? e.key.root && e.key.root != e.a && e.key.root < e.b : e.key.root == e.a;
    if ((group.size() == 6 && (!group[4].a || group[4].b != e.a)) || e.key.phase != Phase::entities || !linked ||
        !e.a || e.b <= e.a || e.c > 1 ||
        group[3].kind != entity_removed || group[3].a != e.a || group[3].c ||
        group[3].b != std::to_underlying(gameplay::RemovalReason::despawned) ||
        group[0].kind != entity_spawned || group[0].a != e.b ||
        group[0].c != std::to_underlying(replacement) ||
        group[1].kind != entity_spawn_position || group[2].kind != entity_spawn_velocity)
        throw std::logic_error("inconsistent undead conversion");
    auto prior = e.key;
    for (auto j = group.size() - 1; j--;) {
        const auto& step = group[j];
        if (!prior.seq) throw std::logic_error("missing conversion step");
        --prior.seq;
        // The release belongs to the cell of the vehicle, not of its passenger.
        if (step.key != prior || step.dimension != e.dimension || (step.pos != e.pos && step.kind != boat_release))
            throw std::logic_error("unlinked undead conversion");
    }
    return {e.c != 0};
}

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
    case EntityKind::boat: {
        if (value >= boat_types.size() * 2) throw std::logic_error("invalid hull variant");
        auto& hull = entity.boat();
        hull.variant = static_cast<std::uint8_t>(value % boat_types.size());
        const bool chest = value >= boat_types.size();
        if (hull.chest() != chest) {
            gameplay::CartData cargo;
            cargo.type = chest ? gameplay::CartType::chest : gameplay::CartType::passenger;
            cargo.slots.resize(gameplay::CartData::capacity(cargo.type));
            hull.load = gameplay::CartRecord(std::move(cargo));
        }
        break;
    }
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
                          std::vector<BirthUpdate>* family, const Entity* reward, const Shooter& shooter,
                          std::optional<float> offspring_head, std::optional<Conversion> conversion) {
    if (conversion && (!born || (entity.kind != EntityKind::drowned && entity.kind != EntityKind::stray && entity.kind != EntityKind::zombie &&
                                 entity.kind != EntityKind::zombified_piglin) || reward || offspring_head || entity.tick_count))
        throw std::logic_error("invalid undead appearance");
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
        if (conversion) {
            display_living(observer, it->second, entity, out, born, family, conversion);
            continue;
        }
        if (!may_show(observer, it->second, entity)) {
            observer.waiting.insert(entity.id);
            continue;
        }
        display(observer, it->second, entity, out, born, nullptr, family, false, shooter, offspring_head);
    }
}

void EntityView::begin_crystal(const TraceRecord& source) {
    if (crystal_ || source.kind != TraceKind::crystal_detonation || !source.a || source.a == UINT64_MAX ||
        !within_border(source.pos))
        throw std::logic_error("invalid End crystal retirement");
    const Target target{source.dimension, {source.a}};
    auto& blast = crystal_.emplace(CrystalBlast{source});
    const auto found = subscribers_.find(target);
    if (found == subscribers_.end()) return;
    for (auto id : found->second)
        if (auto n = network_id(id, target)) blast.viewers.emplace(id, *n);
}

bool EntityView::crystal_source(const TraceRecord& source) const {
    if (!crystal_ || source.kind != TraceKind::crystal_blast_source) return false;
    const auto& origin = crystal_->origin;
    return origin.a == source.a && origin.b == source.b && origin.c == source.c && origin.pos == source.pos &&
           origin.dimension == source.dimension && origin.key.phase == source.key.phase &&
           origin.key.root == source.key.root && origin.key.seq < source.key.seq;
}

int EntityView::crystal_number(ConnId id) const {
    if (!crystal_) return -1;
    const auto found = crystal_->viewers.find(id);
    return found != crystal_->viewers.end() ? found->second : -1;
}

void EntityView::spend(Target target) {
    spent_ = {target, {}};
    const auto found = subscribers_.find(target);
    if (found == subscribers_.end()) return;
    for (auto id : found->second)
        if (auto n = network_id(id, target)) spent_.second.emplace(id, *n);
}

std::int32_t EntityView::blast_number(ConnId id, Target target) const {
    if (spent_.first != target) return network_id(id, target).value_or(-1);
    const auto known = spent_.second.find(id);
    return known != spent_.second.end() ? known->second : -1;
}

std::optional<EntityView::Removal> EntityView::retire(Target target, net::Outbox& out, std::optional<ConnId> deferred) {
    forget_projectile(target);
    frames_.erase(target);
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

void EntityView::cart_primed(Target target, net::Outbox& out, std::size_t& staged) const {
    const auto audience = subscribers_.find(target);
    if (audience == subscribers_.end()) return;
    for (auto viewer : audience->second) {
        const auto id = network_id(viewer, target);
        if (!id) continue;
        out.send(viewer, wire_.entity_event(*id, 10));
        if (++staged == 4096) { out.flush(); staged = 0; }
    }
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

void EntityView::ignite_creeper(Target target, net::Outbox& out, std::size_t& staged) {
    const auto audience = subscribers_.find(target);
    if (audience == subscribers_.end()) return;
    for (auto id : audience->second) {
        auto& c = observers_.at(slot(id)).candidates.at(target.second);
        if (!c.visible || !c.walk || !c.walk->creeper || c.walk->ignited) continue;
        c.walk->ignited = true;
        server::Wire::PlayerData data{};
        data.ignited = true;
        out.send(id, wire_.player_data(c.number, data));
        if (++staged == 4096) {
            out.flush();
            staged = 0;
        }
    }
}

void Sessions::play_scaffold(const TraceRecord& e, net::Outbox& out) {
    if (!gameplay::in_world(bundle_.shape(e.dimension), e.pos))
        throw std::logic_error("invalid scaffold location");
    const auto bytes = wire_.scaffold_sound(e, static_cast<std::int64_t>(sound_seed_++));
    const auto p = e.pos;
    auto audience = nearby({p.x + .5, p.y + .5, p.z + .5}, 16, e.dimension);
    if (const auto actor = online_.find({e.b, e.c}); actor != online_.end()) std::erase(audience, actor->second);
    if (!audience.empty()) out.send(audience, out.share(bytes));
}

void Sessions::play_sign(const TraceRecord& e, net::Outbox& out) {
    const auto actor = online_.find({e.b, e.c});
    const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.a));
    if (!state || !gameplay::is_sign(*state) || e.key.phase != Phase::commands || (!e.b && !e.c) ||
        !gameplay::in_world(bundle_.shape(e.dimension), e.pos)) throw std::logic_error("invalid sign cue");
    if (e.kind == TraceKind::sign_open) {
        if ((e.a >> 32) > 1) throw std::logic_error("invalid sign face");
        if (actor == online_.end() || players_.at(actor->second).dimension != e.dimension) return;
        const auto at = wire_pos(e.pos);
        out.send(actor->second, wire_.block_update(at, palette().wire(*state)));
        out.send(actor->second, wire_.open_sign_editor(at, e.a >> 32));
        return;
    }
    const auto op = static_cast<sign_event::Action>(e.a >> 32);
    const auto seed = static_cast<std::int64_t>(sound_seed_++);
    const auto placed = op == sign_event::Action::place ? block_sounds::placed(*state, wire_.protocol()) : std::nullopt;
    const auto bytes = placed ? wire_.named_sound(placed->name, {e.pos.x + .5, e.pos.y + .5, e.pos.z + .5}, placed->volume, placed->pitch, seed, server::Wire::SoundCategory::block)
                              : wire_.sign_action(e, seed);
    const auto p = e.pos;
    auto audience = nearby({p.x + .5, p.y + .5, p.z + .5}, op == sign_event::Action::wax ? 64 : 16, e.dimension);
    if (op == sign_event::Action::place && actor != online_.end()) std::erase(audience, actor->second);
    if (!audience.empty()) out.send(audience, out.share(bytes));
}

void Sessions::play_catalyst(const TraceRecord& e, net::Outbox& out) {
    if (!gameplay::in_world(bundle_.shape(e.dimension), e.pos))
        throw std::logic_error("invalid sculk location");
    const auto position = e.pos;
    const Vec3 center{position.x + .5, position.y + .5, position.z + .5};
    const bool charge = e.kind == TraceKind::sculk_charge;
    const auto effect = wire_.catalyst_effect(e, charge ? 0 : static_cast<std::int64_t>(sound_seed_++));
    const bool bloom = e.kind == TraceKind::catalyst_bloom;
    if (bloom) {
        const auto peers = nearby({center.x, position.y + 1.15, center.z}, 32, e.dimension);
        if (!peers.empty()) out.send(peers, out.share(wire_.sculk_souls(position)));
    }
    const auto audience = nearby(center, charge ? 64 : bloom ? 32 : 16, e.dimension);
    if (!audience.empty()) out.send(audience, out.share(effect));
}

void Sessions::play_campfire(const TraceRecord& e, net::Outbox& out) {
    if (!gameplay::in_world(bundle_.shape(e.dimension), e.pos))
        throw std::logic_error("invalid campfire location");
    const auto bytes = wire_.campfire_sound(e, static_cast<std::int64_t>(sound_seed_++));
    const auto p = e.pos;
    auto audience = nearby({p.x + .5, p.y + .5, p.z + .5}, 16, e.dimension);
    if (e.a)
        if (const auto actor = online_.find({e.b, e.c}); actor != online_.end()) std::erase(audience, actor->second);
    if (!audience.empty()) out.send(audience, out.share(bytes));
}

std::pair<std::vector<net::ConnId>, net::Bytes> Sessions::block_sound(const TraceRecord& e, std::int64_t seed, const runtime::Engine& engine) const {
    const auto heard = block_sounds::of(e, wire_.protocol());
    if (!heard) return {};
    Vec3 at{e.pos.x + .5, e.pos.y + .5, e.pos.z + .5};
    // The one lid of a double chest sounds from between its halves (structloot/access).
    if (const auto state = engine.block(e.dimension, e.pos); state && state->is(gameplay::BlockType::chest))
        if (const auto side = gameplay::chest_partner(*state)) {
            const auto other = e.pos.relative(*side);
            if (const auto half = engine.block(e.dimension, other); half && half->is(gameplay::BlockType::chest)) {
                at.x += (other.x - e.pos.x) / 2.;
                at.z += (other.z - e.pos.z) / 2.;
            }
        }
    auto ids = nearby(at, 16, e.dimension);
    if (const auto except = online_.find({e.b, e.c}); except != online_.end()) std::erase(ids, except->second);
    if (ids.empty()) return {};
    using Category = server::Wire::SoundCategory;
    return {std::move(ids), wire_.named_sound(heard->name, at, heard->volume, heard->pitch, seed, heard->player ? Category::player : heard->hostile ? Category::hostile : Category::block)};
}

void Sessions::play_note(DimensionId level, BlockPos pos, gameplay::BlockState state, net::Outbox& out) {
    // Heads have one tone; a player's head has none without a sound of its own.
    const auto instrument = static_cast<gameplay::registry::Instrument>(state.variant());
    if (instrument == gameplay::registry::Instrument::custom_head) return;
    const bool head = gameplay::registry::head_instrument(instrument);
    const auto name = std::format("block.note_block.{}{}", head ? "imitate." : "", instrument == gameplay::registry::Instrument::dragon ? "ender_dragon" : gameplay::instrument_name(state.variant()));
    const Vec3 at{pos.x + .5, pos.y + .5, pos.z + .5};
    const auto pitch = head ? 1.f : static_cast<float>(std::pow(2., (gameplay::note_of(state) - 12) / 12.));
    const auto ids = nearby(at, 48, level);
    if (!ids.empty()) out.send(ids, out.share(wire_.named_sound(name, at, 3.f, pitch, static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::record)));
    auto watchers = nearby(at, 64, level);
    std::erase_if(watchers, [&](auto id) { return !view_.columns().watching(id, {level, chunk_of(pos)}); });
    if (!watchers.empty()) out.send(watchers, out.share(wire_.block_event({pos.x, pos.y, pos.z}, 0, 0, tables_.block_id("minecraft:note_block").value())));
}

void Sessions::play_trial(const TraceRecord& e, net::Outbox& out) {
    if (!gameplay::in_world(bundle_.shape(e.dimension), e.pos))
        throw std::logic_error("invalid trial position");
    const auto bytes = wire_.trial_sound(e, static_cast<std::int64_t>(sound_seed_++));
    const auto audience = nearby({e.pos.x + .5, e.pos.y + .5, e.pos.z + .5}, 16, e.dimension);
    if (!audience.empty()) out.send(audience, out.share(bytes));
}

void Sessions::play_dried_ghast(const TraceRecord& e, net::Outbox& out) {
    if (bundle_.protocol != 772 || !gameplay::in_world(bundle_.shape(e.dimension), e.pos) ||
        !e.a || e.a > 5 || (e.a < 4 && (e.b || e.c))) throw std::logic_error("invalid dried ghast sound");
    const Vec3 at{e.pos.x + .5, e.pos.y + .5, e.pos.z + .5};
    const auto audience = nearby(at, 16, e.dimension);
    if (audience.empty()) return;
    protocol::Writer sound;
    const auto cue = e.a == 4 ? sound_cue("", "block.dried_ghast.place") :
                     e.a == 5 ? sound_cue("", "block.dried_ghast.place_in_water") :
                                sound_cue("", "block.dried_ghast.transition");
    sound.varint(cue.holder(bundle_.protocol));
    out.send(audience, out.share(wire_.consume_sound(sound.bytes(), at, 1.f, 1.f,
        static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::block)));
}

void Sessions::play_conduit(const TraceRecord& e, net::Outbox& out) {
    if (!gameplay::in_world(bundle_.shape(e.dimension), e.pos))
        throw std::logic_error("invalid conduit position");
    const auto bytes = wire_.conduit_sound(e, static_cast<std::int64_t>(sound_seed_++));
    const bool placement = e.kind == TraceKind::conduit_place;
    const auto at = placement ? Vec3{e.pos.x + .5, e.pos.y + .5, e.pos.z + .5} : contact_position::origin(e);
    auto audience = nearby(at, 16, e.dimension);
    if (placement)
        if (const auto actor = online_.find({e.b, e.c}); actor != online_.end()) std::erase(audience, actor->second);
    if (!audience.empty()) out.send(audience, out.share(bytes));
}

void Sessions::play_bulb(const TraceRecord& e, net::Outbox& out) {
    const auto p = e.pos;
    if (!gameplay::in_world(bundle_.shape(e.dimension), p))
        throw std::logic_error("invalid copper bulb position");
    const auto bytes = wire_.bulb_sound(e, static_cast<std::int64_t>(sound_seed_++));
    auto audience = nearby({p.x + .5, p.y + .5, p.z + .5}, 16, e.dimension);
    if (e.a == 2)
        if (const auto actor = online_.find({e.b, e.c}); actor != online_.end()) std::erase(audience, actor->second);
    if (!audience.empty()) out.send(audience, out.share(bytes));
}

void Sessions::play_bell(const TraceRecord& e, net::Outbox& out) {
    if (!gameplay::in_world(bundle_.shape(e.dimension), e.pos))
        throw std::logic_error("invalid bell location");
    const auto bytes = wire_.bell_sound(e, static_cast<std::int64_t>(sound_seed_++));
    const auto p = e.pos;
    auto audience = nearby({p.x + .5, p.y + .5, p.z + .5}, e.a ? 16 : 32, e.dimension);
    if (e.a)
        if (const auto actor = online_.find({e.b, e.c}); actor != online_.end()) std::erase(audience, actor->second);
    if (!audience.empty()) out.send(audience, out.share(bytes));
}

void Sessions::play_sponge(const TraceRecord& e, net::Outbox& out) {
    if (!gameplay::in_world(bundle_.shape(e.dimension), e.pos))
        throw std::logic_error("invalid sponge event location");
    const auto bytes = wire_.sponge_sound(e, static_cast<std::int64_t>(sound_seed_++));
    const auto p = e.pos;
    auto audience = nearby({p.x + .5, p.y + .5, p.z + .5}, 16, e.dimension);
    if (e.a >= 2)
        if (const auto actor = online_.find({e.b, e.c}); actor != online_.end()) std::erase(audience, actor->second);
    if (!audience.empty()) out.send(audience, out.share(bytes));
}

void Sessions::creeper_ignition(const IgniteNotice& notice, net::Outbox& out, std::size_t& staged) {
    using ActionKind = creeper_event::Action;
    using Sound = server::Wire::CreeperSound;
    const auto& event = notice.fuse;
    const auto action = creeper_event::action(event);
    const bool manual = action == ActionKind::flint || action == ActionKind::charge;
    if (action == ActionKind{} || manual != (notice.player != PlayerKey{}))
        throw std::logic_error("invalid creeper ignition");
    const auto at = creeper_event::origin(event);
    const auto actor = online_.find({notice.player.hi, notice.player.lo});
    if (const auto pitch = creeper_event::pitch(event); pitch > 0) {
        auto audience = nearby(at, 16, event.dimension);
        if (manual && actor != online_.end()) std::erase(audience, actor->second);
        if (!audience.empty()) {
            const auto cue = !manual ? Sound::prime : action == ActionKind::flint ? Sound::flint : Sound::charge;
            out.send(audience, out.share(wire_.creeper_sound(cue, static_cast<int>(at.x * 8),
                static_cast<int>(at.y * 8), static_cast<int>(at.z * 8), pitch, static_cast<std::int64_t>(sound_seed_++))));
        }
    }
    if (!manual) return;
    if ((event.b & creeper_event::broken) && actor != online_.end() && players_.at(actor->second).dimension == event.dimension) {
        const auto id = actor->second;
        const auto frame = out.share(wire_.entity_event(players_.at(id).number, event.b & creeper_event::offhand ? 48 : 47));
        out.send(id, frame);
        if (const auto watchers = followers_.find(id); watchers != followers_.end())
            for (auto viewer : watchers->second) out.send(viewer, frame);
    }
    const EntityView::Target target{event.dimension, {event.a}};
    if (prefix_) prefix_->snapshot.ignited.insert(target);
    view_.ignite_creeper(target, out, staged);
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

void EntityView::stack(Target target, std::uint64_t packed, net::Outbox& out, bool told) {
    const auto audience = subscribers_.find(target);
    if (audience == subscribers_.end()) return;
    for (auto id : audience->second) {
        auto& c = observers_.at(slot(id)).candidates.at(target.second);
        if (!c.visible) continue;
        const auto item = payload(packed, c.stack);
        c.stack = item;
        if (!told) continue;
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
    border_ = state.border;
    if (config_.use_spawn_radius) spawn_radius_ = gameplay::game_rule_value(bundle_, game_rules_, "spawnRadius");
    published_ = state.time;
    weather_ = state.weather;
}

void Sessions::direct_effect(const Player& p, const TraceRecord& e, net::Outbox& out) {
    using enum TraceKind;
    auto& view = AvatarView::of(clients_.at(p.id).avatar);
    const splash_effect::level effect{e.c};
    view.other_hit = true;
    // Instant health and saturation only change the vitals sent
    // after projectile removal. Neither occupies an effect slot.
    if (effect.id() == 5 || effect.id() == 22) return;
    if (e.kind == pufferfish_poison) {
        if (!(e.c & contracts::pufferfish_poison::silent)) out.send(p.id, wire_.game_event(9, 0));
        if (e.c & contracts::pufferfish_poison::unchanged) return;
    }
    view.splash_shown.set(effect.id());
    const auto bits = static_cast<std::uint8_t>((effect.ambient() ? 1 : 0) | (effect.particles() ? 2 : 0) |
                                                (effect.icon() ? 4 : 0) | (effect.added() ? 8 : 0));
    out.send(p.id, wire_.update_mob_effect(p.number, effect.id(), effect.amplifier(), effect.duration(), bits));
    if (e.kind == undead_affliction && !effect.duration())
        out.send(p.id, wire_.remove_mob_effect(p.number, effect.id()));
}

void Sessions::hand_window(net::ConnId owner, Client& client, net::Outbox& out) {
    client.refresh_hands = true;
    std::vector<server::WireStack> slots;
    slots.reserve(player_slots);
    for (const auto& item : client.items) slots.push_back(stack(item));
    client.state = (client.state + 1) & 32767;
    send_contents(owner, client, 0, client.state, std::move(slots), stack(client.cursor), out);
}

void Sessions::mount_event(const TraceRecord& e, const runtime::Engine& engine,
                           net::Outbox& out, std::size_t& staged) {
    using enum TraceKind;
    if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) return;
    // Knots and eggs that are blocks have a cell instead of an entity.
    const bool block = (e.kind >= lead_tie && e.kind <= knot_break) || e.kind == frog_hatch ||
                       e.kind == turtle_crack || e.kind == turtle_hatch || e.kind == sniffer_crack || e.kind == sniffer_hatch;
    if (!e.a && !block)
        throw std::logic_error("missing mount identity");
    if (e.kind == mount_open) {
        if (auto it = online_.find({e.b, e.c}); it != online_.end()) {
            const auto* viewer = find(it->second);
            if (viewer && viewer->dimension == e.dimension) open_cart(*viewer, {e.a}, engine, out);
        }
        return;
    }
    if (e.kind >= frog_lay && e.kind <= turtle_shed) {
        const bool scheduled = e.kind == frog_hatch || e.kind == sniffer_crack || e.kind == sniffer_hatch;
        const bool beach = e.kind == turtle_hatch || e.kind == turtle_crack;
        const auto phase = scheduled ? Phase::block_ticks : beach ? Phase::random_ticks : Phase::entities;
        if (e.b || e.c || e.key.phase != phase) throw std::logic_error("invalid nesting cue");
        if (e.kind == turtle_shed) return;
        int id{};
        if (e.kind == frog_lay) id = (bundle_.protocol == 769 ? 588 : 601);
        if (e.kind == frog_hatch) id = (bundle_.protocol == 769 ? 581 : 594);
        if (e.kind == turtle_lay) id = (bundle_.protocol == 769 ? 1464 : 1505);
        if (e.kind == turtle_crack) id = (bundle_.protocol == 769 ? 1460 : 1501);
        if (e.kind == turtle_hatch) id = (bundle_.protocol == 769 ? 1461 : 1502);
        if (e.kind == sniffer_lay) id = (bundle_.protocol == 769 ? 1370 : 1411);
        if (e.kind == sniffer_crack) id = (bundle_.protocol == 769 ? 1371 : 1412);
        if (e.kind == sniffer_hatch) id = (bundle_.protocol == 769 ? 1372 : 1413);
        if (e.kind == tadpole_grow) id = (bundle_.protocol == 769 ? 1420 : 1461);
        if (e.kind == armadillo_shed) id = (bundle_.protocol == 769 ? 63 : 63);
        if (!id) throw std::logic_error("missing nesting sound");
        const Vec3 at{e.pos.x + .5, double(e.pos.y), e.pos.z + .5};
        protocol::Writer holder;
        holder.varint(id);
        const auto listeners = nearby(at, 16, e.dimension);
        if (!listeners.empty()) out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
             static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::neutral)));
        return;
    }
    if (e.kind >= wild_eat && e.kind <= wolf_repair) {
        if (e.c || e.key.phase != Phase::commands) throw std::logic_error("invalid animal care cue");
        int id{};
        if (e.kind == wild_eat) {
            if (e.b == std::to_underlying(gameplay::EntityKind::parrot)) id = (bundle_.protocol == 769 ? 1053 : 1093);
            if (e.b == std::to_underlying(gameplay::EntityKind::armadillo)) id = (bundle_.protocol == 769 ? 55 : 55);
            if (e.b == std::to_underlying(gameplay::EntityKind::fox)) id = (bundle_.protocol == 769 ? 556 : 569);
            if (e.b == std::to_underlying(gameplay::EntityKind::dolphin)) id = (bundle_.protocol == 769 ? 437 : 440);
            if (e.b == std::to_underlying(gameplay::EntityKind::mooshroom)) id = (bundle_.protocol == 769 ? 852 : 890);
        } else if (e.kind == wild_milk) {
            if (e.b == 0) id = (bundle_.protocol == 769 ? 853 : 891);
            if (e.b == 1) id = (bundle_.protocol == 769 ? 640 : 657);
            if (e.b == 2) id = (bundle_.protocol == 769 ? 649 : 666);
        } else if (e.kind == wild_bowl) {
            if (e.b == 0) id = (bundle_.protocol == 769 ? 853 : 891);
            if (e.b == 1) id = (bundle_.protocol == 769 ? 854 : 892);
        } else if (!e.b) {
            if (e.kind == armadillo_brush) id = (bundle_.protocol == 769 ? 67 : 67);
            if (e.kind == mooshroom_shear) id = (bundle_.protocol == 769 ? 855 : 893);
            if (e.kind == wolf_dress) id = (bundle_.protocol == 769 ? 77 : 77);
            if (e.kind == wolf_shear) id = (bundle_.protocol == 769 ? 78 : 78);
            if (e.kind == wolf_repair) id = (bundle_.protocol == 769 ? 1592 : 1633);
        }
        if (!id) throw std::logic_error("unknown animal care sound");
        const Vec3 at{e.pos.x + .5, double(e.pos.y), e.pos.z + .5};
        protocol::Writer holder;
        holder.varint(id);
        const auto listeners = nearby(at, 16, e.dimension);
        if (!listeners.empty()) out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
             static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::neutral)));
        return;
    }
    if (e.kind == mount_status) {
        if ((e.b != 6 && e.b != 7 && e.b != 18 && e.b != 40 && e.b != 41) || e.c) throw std::logic_error("invalid mount status");
        view_.animal_event({e.dimension, {e.a}}, out, staged, static_cast<std::int8_t>(e.b));
        return;
    }
    if (e.kind == pack_chest || e.kind == pack_slot) return;
    if (e.kind <= mount_equipment || e.kind == pig_boost || e.kind == strider_boost || e.kind == camel_pose) return;
    // Registry holders use the direct ID plus one. Saddle volume changed
    // when saddles became an equipment slot in the later release.
    struct Cue { SoundCue sound; float legacy, modern; };
    static constexpr Cue sounds[]{
        {sound_cue("entity.horse.eat"), 1, 1},
        {sound_cue("entity.horse.angry"), .8f, .8f},
        {sound_cue("entity.camel.eat"), 1, 1},
        {sound_cue("entity.horse.saddle"), .5f, 1},
        {sound_cue("entity.horse.armor"), 1, 1},
        {sound_cue("entity.camel.saddle"), .5f, 1},
        {sound_cue("entity.horse.jump"), .4f, .4f},
        {sound_cue("entity.camel.dash"), .8f, .8f},
        {sound_cue("entity.camel.dash_ready"), 1, 1},
        {sound_cue("entity.camel.sit"), 1, 1},
        {sound_cue("entity.camel.stand"), 1, 1},
        {sound_cue("", "item.saddle.unequip"), 1, 1},
        {sound_cue("", "entity.pig.saddle"), 1, 1}
    };
    constexpr auto base = std::to_underlying(horse_eat);
    static_assert(std::size(sounds) == std::to_underlying(pig_saddle) - base + 1);
    const auto sound = [&]() -> Cue {
        if (e.kind == donkey_chest) return {sound_cue("entity.donkey.chest"), 1, 1};
        if (e.kind == mule_chest) return {sound_cue("entity.mule.chest"), 1, 1};
        if (e.kind == llama_chest) return {sound_cue("entity.llama.chest"), 1, 1};
        if (e.kind == donkey_eat) return {sound_cue("entity.donkey.eat"), 1, 1};
        if (e.kind == mule_eat) return {sound_cue("entity.mule.eat"), 1, 1};
        if (e.kind == llama_eat) return {sound_cue("entity.llama.eat"), 1, 1};
        if (e.kind == donkey_angry) return {sound_cue("entity.donkey.angry"), .8f, .8f};
        if (e.kind == mule_angry) return {sound_cue("entity.mule.angry"), .8f, .8f};
        if (e.kind == llama_angry) return {sound_cue("entity.llama.angry"), .8f, .8f};
        if (e.kind == llama_spit) return {sound_cue("entity.llama.spit"), 1, 1};
        if (e.kind == llama_dress) return {sound_cue("entity.llama.swag"), 1, 1};
        if (e.kind == lead_tie) return {sound_cue("", "item.lead.tied"), 1, 1};
        if (e.kind == lead_untie) return {sound_cue("", "item.lead.untied"), 1, 1};
        if (e.kind == lead_snap) return {sound_cue("", "item.lead.break"), 1, 1};
        if (e.kind == lead_cut) return {sound_cue("", "item.shears.snip"), 1, 1};
        if (e.kind == knot_place) return {sound_cue("entity.leash_knot.place", "item.lead.tied"), 1, 1};
        if (e.kind == knot_break) return {sound_cue("entity.leash_knot.break", "item.lead.untied"), 1, 1};
        if (e.kind == ghast_harness) return {sound_cue("", "entity.happy_ghast.equip"), 1, 1};
        if (e.kind == armor_shear) return {sound_cue("", "item.horse_armor.unequip"), 1, 1};
        if (e.kind == ghast_shear) return {sound_cue("", "entity.happy_ghast.unequip"), 1, 1};
        if (e.kind == goggles_up) return {sound_cue("", "entity.happy_ghast.harness_goggles_up"), 1, 1};
        if (e.kind == goggles_down) return {sound_cue("", "entity.happy_ghast.harness_goggles_down"), 1, 1};
        if (e.kind == strider_saddle) return {sound_cue("", "entity.strider.saddle"), 1, 1};
        if (e.kind == strider_eat) return {sound_cue("entity.strider.eat"), 1, 1};
        if (e.kind == strider_happy) return {sound_cue("entity.strider.happy"), 1, 1};
        if (e.kind == strider_retreat) return {sound_cue("entity.strider.retreat"), 1, 1};
        if (e.kind < horse_eat || e.kind > pig_saddle) throw std::logic_error("invalid mount sound");
        return sounds[std::to_underlying(e.kind) - base];
    }();
    if (!sound.sound.holder(bundle_.protocol) && bundle_.protocol != 772)
        throw std::logic_error("unexpected modern saddle sound");
    const auto axis = [](std::uint64_t v) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(v)) / 8.; };
    const Vec3 pos{axis(e.b >> 32), axis(e.c >> 32), axis(e.b)};
    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.c));
    if (!(pitch >= .8f && pitch <= 1.2f) || !within_border(pos)) throw std::logic_error("invalid mount sound data");
    const bool legacy = bundle_.protocol == 769;
    protocol::Writer holder;
    holder.varint(sound.sound.holder(bundle_.protocol));
    const auto listeners = nearby(pos, 16, e.dimension);
    if (!listeners.empty()) out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), pos,
        legacy ? sound.legacy : sound.modern, pitch, static_cast<std::int64_t>(sound_seed_++),
        e.kind == lead_cut ? server::Wire::SoundCategory::player : server::Wire::SoundCategory::neutral)));
}
namespace {
// A command runs for a player, in a command block or in a command minecart.
bool programmed(const TraceRecord& e) {
    return e.key.phase == Phase::commands || e.key.phase == Phase::block_ticks || e.key.phase == Phase::entities;
}
} // namespace

void Sessions::ordered(const runtime::Engine& engine, net::Outbox& out, const Observe& observe, PickupRemovals& after_slots,
                       std::span<const PistonAction> pistons, const CageUpdates& cages,
                       const EntityView::Shooter& shooter, std::vector<EntityView::ShotUpdate>& volley,
                       std::vector<EntityView::BirthUpdate>& released) {
    const auto& events = engine.events();
    auto send = [&](const std::vector<ConnId>& ids, const net::Bytes& bytes) {
        if (!ids.empty()) out.send(ids, out.share(bytes));
    };
    std::optional<ConnId> clicking, closing;
    // A cutter, loom or cartography result sounds once per open
    // menu per game tick, even across separate clicks. Another
    // player can use the same block in that tick.
    std::map<PlayerKey, std::tuple<DimensionId, BlockPos, WorkstationUse>> heard;
    std::optional<std::pair<DimensionId, BlockPos>> powering;
    struct HandAction {
        ConnId id;
        std::uint8_t slot;
        bool dropped, using_other_hand;
        std::optional<ItemCooldown> cooldown;
        bool boost{};
    };
    std::optional<HandAction> hand;
    std::optional<std::pair<net::ConnId, protocol::Bytes>> summon_reply;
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
            if (change.slot < player_slots && client.items[change.slot] != change.before) return false;
        for (const auto& change : use.changes)
            if (change.slot < player_slots) client.items[change.slot] = change.after;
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
        hand_window(hand->id, client, out);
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
            if (remaining.item == gameplay::items::wind_charge && group.back().kind == TraceKind::wind_throw &&
                group.front().c == std::to_underlying(EntityKind::wind_charge) &&
                group.front().a == group.back().a) break;
            auto egg = gameplay::spawn_egg_kind(remaining.item);
            if (!egg || !spawn_egg_call(group) || group.back().b != event.a || group.back().c != event.b)
                return false;
            const auto type = gameplay::EggData::component(bundle_.protocol);
            if (type && std::ranges::any_of(remaining.components.added(), [&](const auto& f) { return f.type == *type; })) {
                const auto* game = config_.data ? config_.data->game.get() : nullptr;
                if (!game || !game->egg_data_of) return false;
                const auto profile = game->egg_data_of(remaining.components);
                if (!profile) return false;
                egg = profile->kind;
            }
            if (group.front().c != std::to_underlying(*egg)) return false;
            break;
        }
        case TraceKind::command_applied:
            if (!hand->boost || remaining.item != gameplay::items::firework_rocket) return false;
            break;
        case TraceKind::egg_throw_sound:
            if (!gameplay::throwable_egg(remaining.item, bundle_.protocol)) return false;
            break;
        case TraceKind::snowball_throw_sound:
            if (remaining.item != gameplay::items::snowball) return false;
            break;
        case TraceKind::pearl_throw_sound:
            if (remaining.item != gameplay::items::ender_pearl) return false;
            break;
        case TraceKind::lingering_throw_sound:
            if (remaining.item != gameplay::items::lingering_potion) return false;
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
        hand_window(hand->id, client, out);
        return true;
    };
    struct ItemPickup {
        std::optional<ConnId> collector;
        EntityId item{};
        bool changed_slot{};
    };
    ItemPickup pickup{};
    std::optional<std::size_t> partly; // the record of a stack taken in part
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
    // Every dispenser makes its spawn bundle and both level events
    // visible before the first movement pass, even for a blocked outlet.
    struct Dispensed {
        EntityView::Target target;
        bool arrow;
        std::vector<EntityView::BirthUpdate> items{};
    };
    std::vector<Dispensed> dispensed;
    const auto finish_dispensed = [&] {
        for (auto& shot : dispensed) {
            if (shot.arrow) view_.finish_shot(shot.target, out);
            else view_.finish_births(shot.items, out);
        }
        dispensed.clear();
    };
    // A fatal impact is announced before loot. Finish that same root
    // after its item appearances, even when the loot table yielded none.
    std::optional<EntityView::Target> fatal_impact;
    std::uint64_t fatal_root{};
    bool fatal_hostile{};
    const TraceRecord* fatal_lava{};
    const auto quench_sound = [&](const TraceRecord& hit, Vec3 at, server::Wire::SoundCategory category) {
        auto listeners = nearby(at, 16, hit.dimension);
        if (bundle_.protocol == 769 && category == server::Wire::SoundCategory::player) {
            if (auto who = online_.find({hit.a, hit.b}); who != online_.end()) std::erase(listeners, who->second);
        }
        if (listeners.empty()) return;
        const auto seed = static_cast<std::int64_t>(sound_seed_++);
        gameplay::LevelRandom draw(seed);
        const float first = draw.next_float();
        const float pitch = 1.6f + (first - draw.next_float()) * .4f;
        send(listeners, wire_.player_sound(server::Wire::PlayerSound::extinguish_fire, at, .7f, pitch, seed, category));
    };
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
        fatal_hostile = false;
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
    // Keep the swing until the blast reaches its observers. The strike
    // and the removed entity both precede the resulting damage events.
    std::optional<std::size_t> crystal_feedback;
    const auto strike_sound = [&](std::size_t index) {
        const auto& e = events[index];
        const auto& swing = events[index - 1];
        const auto it = online_.find({swing.a, swing.b});
        if (it == online_.end()) return;
        const auto& actor = players_.at(it->second);
        if (actor.dimension != e.dimension) return;
        using Cue = server::Wire::PlayerSound;
        const auto cue = (e.kind == TraceKind::crystal_struck && !e.b) || e.kind == TraceKind::stand_struck ?
                         Cue::attack_nodamage :
                         (e.kind == TraceKind::bullet_broken ? e.b : e.c) ? Cue::attack_strong : Cue::attack_weak;
        send(nearby(actor.position, 16, e.dimension),
             wire_.player_sound(cue, actor.position, 1, 1, static_cast<std::int64_t>(sound_seed_++)));
        release_swings(swing);
    };
    // A sweep comprises several contacts. Deliver the death animation of
    // each victim after its own drops, then the attacker's feedback once.
    std::span<const TraceRecord> melee;
    // A single sword swing may cross the player and creature streams.
    // Keep its identity across intervening equipment and reflection records.
    const TraceRecord* sweep_source{};
    bool sweep_creature{};
    const auto same_sweep = [&](const TraceRecord& event) {
        return sweep_source && event.dimension == sweep_source->dimension && event.key.phase == sweep_source->key.phase &&
               event.key.root == sweep_source->key.root && event.a == sweep_source->a && event.b == sweep_source->b &&
               event.c == sweep_source->c;
    };
    std::optional<EntityView::Target> melee_death;
    bool hostile_reward{};
    const auto finish_melee = [&](const TraceRecord* next) {
        using enum TraceKind;
        const auto& source = melee.front();
        const bool same = next && next->dimension == source.dimension && next->key.phase == source.key.phase &&
                          next->key.root == source.key.root;
        if (same && next->kind != player_attack && next->kind != player_slot_changed &&
            next->kind != command_applied && next->kind != command_rejected) return;
        if (melee_death) {
            view_.animal_event(*melee_death, out, animal_frames, 3);
            melee_death.reset();
            hostile_reward = false;
        }
        if (same && next->kind == player_attack && next->a == source.a &&
            next->b == source.b && next->c == source.c) return;
        const bool broken = same && next->kind == player_slot_changed &&
            next->a == source.a && next->b == source.b && !std::uint8_t(next->c) &&
            (next->c >> 48) >= hotbar_first && (next->c >> 48) <= offhand_slot;
        if (!(melee[1].c & strike::secondary)) {
            melee_finish(melee, broken ? static_cast<std::uint8_t>(next->c >> 48) : 0, out);
            release_swings(source);
        }
        melee = {};
    };
    const bool pearls = avatars() && bundle_.rules->id == portal_rules &&
                        config_.chunk_projection == ChunkProjection::current;
    const TraceRecord* pearl{};
    const TraceRecord* landed{};
    std::size_t machine_frames{};
    const auto reserve_machine = [&] {
        if (machine_frames == 4096) {
            out.flush();
            machine_frames = 0;
        }
        ++machine_frames;
    };
    std::size_t cage_effect = events.size();
    std::size_t assembled = events.size();
    const auto require_warden = [&](const TraceRecord& cue, std::uint64_t source) {
        if (cue.key.phase != Phase::entities || !source || cue.key.root != source)
            throw std::logic_error("invalid warden turn");
        auto actor = engine.entity(cue.dimension, {source});
        if (!actor) actor = engine.appearance(cue.dimension, {source});
        // A command minecart can remove it later in the same phase.
        if (actor && actor->kind != EntityKind::warden) throw std::logic_error("invalid warden identity");
    };
    const auto attack_sound = [&](const TraceRecord& source) {
        auto body = engine.entity(source.dimension, {source.a});
        if (!body) body = engine.appearance(source.dimension, {source.a});
        if (body && body->kind == EntityKind::iron_golem && !body->mob().silent)
            golem_sound(server::Wire::GolemSound::attack, body->position, source.dimension, out);
    };
    std::size_t hatch = 0, hatch_end = 0, bottle_end = 0;
    std::size_t newborn = events.size(), reward = events.size();
    // Drop a root and everything that waits for a later record. The clients
    // that could have seen any of it get the current state.
    const auto abandon = [&](std::span<const TraceRecord> root) {
        stale(root);
        const auto reach = [&](EntityView::Target target) {
            for (const auto& [id, _] : clients_) if (view_.network_id(id, target)) stale(id);
        };
        for (const auto* waiting : {&family, &grants}) for (const auto& birth : *waiting) stale(birth.viewer);
        for (const auto& shot : dispensed) reach(shot.target);
        if (fatal_impact) reach(*fatal_impact);
        if (melee_death) reach(*melee_death);
        if (!melee.empty()) stale(melee.first(1));
        family.clear();
        grants.clear();
        dispensed.clear();
        fatal_impact.reset();
        fatal_lava = nullptr;
        fatal_hostile = false;
        melee = {};
        melee_death.reset();
        hostile_reward = false;
        crystal_feedback.reset();
        sweep_source = nullptr;
        sweep_creature = false;
        shearing = pearl = landed = nullptr;
        clicking.reset();
        closing.reset();
        powering.reset();
        hand.reset();
        shot_timer.reset();
        // The body of a pending reply exists.
        if (summon_reply) out.send(summon_reply->first, std::move(summon_reply->second));
        summon_reply.reset();
        command_wound_.reset();
        pickup = {};
        // What waits for the end of the turn can belong to other roots.
        for (const auto& e : root) {
            const EntityView::Target target{e.dimension, {e.a}};
            if (e.kind == TraceKind::sheep_dyed) dyes.erase(target);
            if (e.kind == TraceKind::workstation_use) heard.erase(PlayerKey{e.a, e.b});
            if (e.kind != TraceKind::entity_spawned) continue;
            std::erase_if(volley, [&](const auto& shot) { return shot.target == target; });
            std::erase_if(released, [&](const auto& birth) { return birth.target == target; });
        }
        view_.finish_crystal();
        cage_effect = assembled = newborn = reward = events.size();
        hatch = hatch_end = bottle_end = 0;
    };
    std::size_t current = 0, observed = 0;
    bool finishing{};
    // The queue follows every record, shown or not. An executed event takes
    // the parameter of the first one that waits with the same identity.
    std::optional<std::uint8_t> queued;
    const auto visit = [&](std::size_t i) {
        const auto& e = events[i];
        observed = i + 1;
        queued.reset();
        if (projects(e.dimension) && e.kind == TraceKind::block_event_queued)
            queued_[{e.dimension, e.pos, e.a, e.b}].push_back(static_cast<std::uint8_t>(e.c));
        if (projects(e.dimension) && e.kind == TraceKind::block_event_executed) {
            const auto it = queued_.find({e.dimension, e.pos, e.a, e.b});
            if (it != queued_.end()) {
                queued = it->second.front();
                it->second.pop_front();
                if (it->second.empty()) queued_.erase(it);
            }
        }
        if (observe) observe(e);
    };
    const auto alive = [&](const TraceRecord& e) { return engine.entity(e.dimension, {e.a}).has_value(); };
    const auto same_root = [&](std::size_t a, std::size_t b) {
        return events[a].key.level == events[b].key.level && events[a].key.phase == events[b].key.phase &&
               events[a].key.root == events[b].key.root;
    };
    for (std::size_t i = 0; i < events.size(); ++i) try {
        const auto& e = events[i];
        current = i;
        finishing = true;
        if (command_wound_ && !command_wound_->covers(e)) command_wound_.reset();
        if (fatal_impact && (e.dimension != fatal_impact->first || e.key.phase != Phase::entities ||
                             e.key.root != fatal_root || e.kind == TraceKind::arrow_hit_sound ||
                             e.kind == TraceKind::crossbow_hit_sound || e.kind == TraceKind::trident_hit_sound ||
                             // One impact can kill several animals in the same turn.
                             // Finish each victim after its own drops.
                             e.kind == TraceKind::animal_arrow_sound || e.kind == TraceKind::splash_hit ||
                             e.kind == TraceKind::creature_drown ||
                             (e.kind == TraceKind::explosion && i && (creeper_event::mob_blast(events[i - 1].kind) ||
                              events[i - 1].kind == TraceKind::crystal_blast_source ||
                              events[i - 1].kind == TraceKind::cart_blast_source ||
                              events[i - 1].kind == TraceKind::fireball_detonation || events[i - 1].kind == TraceKind::wind_burst)) ||
                             ((fireball_event::source(e.kind) || wind_event::source(e.kind) || e.kind == TraceKind::player_splash_source ||
                               e.kind == TraceKind::witch_splash_source ||
                               e.kind == TraceKind::fang_strike || e.kind == TraceKind::fang_hurt ||
                               e.kind == TraceKind::firework_damage_source ||
                               e.kind == TraceKind::cart_blast_source || e.kind == TraceKind::player_cart_blast_source ||
                               creeper_event::mob_blast(e.kind) || e.kind == TraceKind::crystal_blast_source) &&
                              i + 1 < events.size() &&
                              events[i + 1].kind == TraceKind::player_hurt)))
            finish_impact();
        if (!grants.empty() && (e.key.phase != Phase::commands || e.kind == TraceKind::entity_removed))
            finish_grants();
        if (!dispensed.empty() && (e.key.phase != Phase::block_ticks || e.kind == TraceKind::entity_removed))
            finish_dispensed();
        if (!melee.empty()) finish_melee(&e);
        finishing = false;
        visit(i);
        // Frozen player turns, fishing and block interactions have delivered their
        // own inventory, births and removals while the world was paused.
        if (prefix_ && i < prefix_->records && e.key.phase == Phase::commands &&
            (prefix_->avatar_roots.contains(e.key.root) || prefix_->fishing_roots.contains(e.key.root) ||
             prefix_->block_use_roots.contains(e.key.root))) continue;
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
            acknowledge(e, a, engine, out);
            if (a.loot_reply) {
                loot_reply(a.id, loot_receipt(events, i), engine, a.loot_at, out);
            }
            if (client.avatar && client.avatar->crossbow_pending) crossbow_result(a.id, e.a, e.kind == command_applied);
            if (client.avatar && client.avatar->trident_pending == e.a) client.avatar->trident_pending.reset();
            if (client.avatar && client.avatar->spin_pending == e.a) client.avatar->spin_pending.reset();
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
            if (timer && timer->trigger == ItemCooldown::Trigger::direct) {
                bool deferred = false;
                if (a.hand && current_projection) {
                    deferred = i + 4 < events.size() && spawn_egg_call(std::span{events}.subspan(i + 1, 4));
                    // A pour can destroy a replaceable block and drop its item
                    // before releasing the fish. Start the clock after its call.
                    for (auto j = i + 1; !deferred && j < events.size() &&
                         events[j].key.phase == Phase::commands && events[j].key.root == e.key.root; ++j)
                        deferred = events[j].kind == fish_released;
                }
                if (!deferred) start_cooldown(a.id, timer);
            }
            if (a.replace_slot) {
                // Compare against the last visible stack at execution. A frozen
                // publication before the verdict must not consume this check.
                if (e.kind == command_applied && !client.window && a.replace_slot < player_slots)
                    client.hidden_slots.try_emplace(a.replace_slot, client.items[a.replace_slot]);
                break;
            }
            // A point count is validated against the level at execution.
            // A successful command also acknowledges an unchanged balance.
            if (a.experience_command) {
                if (e.kind == command_applied) client.experience = true;
            } else if (a.summon != Action::Summon::none) {
                // The ground can change after parsing. A denied spawn has
                // no predicted inventory or block changes to correct.
                if (e.kind == command_rejected) summon_failure(a.id, out);
                else if (a.summon == Action::Summon::all) {
                    // The entity can disappear on its first turn. Use the
                    // birth record in the command's execution dimension.
                    if (i + 1 == events.size() || events[i + 1].kind != entity_spawned ||
                        events[i + 1].dimension != level || events[i + 1].key.root != e.key.root)
                        throw std::logic_error("missing summoned entity");
                    const auto born = engine.appearance(level, {events[i + 1].a});
                    if (!born || born->uuid == entity::Uuid{}) throw std::logic_error("missing summon identity");
                    summon_reply.emplace(a.id, summon_success(*born));
                }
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
            } else if (timer && (timer->trigger == ItemCooldown::Trigger::bow ||
                                 timer->trigger == ItemCooldown::Trigger::trident)) {
                // Draw durability and ammunition have their own slot updates.
                // Only a shot sound completes this use.
                shot_timer.emplace(a.id, std::move(*timer));
            } else if (a.hand) {
                hand = HandAction{a.id, *a.hand, a.dropped, a.using_other_hand, std::move(timer)};
            } else if (a.collected) {
                // Who takes a part of an item entity sees only the own slots
                // change: nobody is told that the entity holds fewer.
                const auto shrinks = [&](const auto& next) {
                    return next.kind == entity_stack_changed && next.a == a.collected->value;
                };
                if (bundle_.rules->id == portal_rules) {
                    auto j = i + 1;
                    while (j < events.size() && events[j].key.phase == Phase::commands && events[j].key.root == e.key.root &&
                           !shrinks(events[j])) ++j;
                    if (j < events.size() && events[j].key.phase == Phase::commands && events[j].key.root == e.key.root) {
                        partly = j;
                        break;
                    }
                }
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
                    if (!client.window || click.window != client.window->id) {
                        // The closed menu's slot numbers no longer apply. Even
                        // an accepted no-op can leave a predicted stack behind.
                        if (click.unknown || !click.changed.empty()) client.resync = true;
                        break;
                    }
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
                !within_border(at) || !gameplay::entity_level(bundle_, bundle_.shape(level), at.y) || block_of(at) != pos)
                throw std::logic_error("inconsistent spawn egg appearance");
            const auto species = gameplay::animal_species(body->kind);
            const PlayerKey key{e.b, e.c};
            if (e.kind == spawn_egg_sound) {
                const bool young = body->zombie_family() ? body->zombie().baby :
                                   species && body->animal().timers.age < 0;
                if (species) {
                    const auto& animal = body->animal();
                    const bool placed_calf = young && animal.activity.origin == gameplay::animal::BreedOrigin::born;
                    if (!animal.timers.no_ai && !animal.activity.walking() && !placed_calf)
                        throw std::logic_error("unsupported spawn egg animal");
                } else if (body->kind != EntityKind::endermite && !body->has_ground_body() &&
                           !body->fish_family() && !body->undead_family()) {
                    throw std::logic_error("unsupported spawn egg call");
                }
                view_.announce(level, *body, out, true, &family);
                if (body->fish_family()) {
                    if (!body->fish().silent && (body->kind != EntityKind::pufferfish || bundle_.protocol == 769))
                        emit_fish_sound(gameplay::fish_species(body->kind), server::Wire::FishSound::ambient,
                                        at, level, out);
                } else if (body->undead_family()) {
                    // The ambient call precedes the first water contact.
                    if (!body->undead().silent)
                        spawn_egg_call_sound({}, young, at, level, out,
                            body->kind == EntityKind::zombie_villager ? server::Wire::HostileVoice::zombie_villager :
                            body->kind == EntityKind::husk ? variant_voice(false) :
                            undead_voice(body->kind == EntityKind::drowned, false, gameplay::skeleton_species(body->kind),
                                         body->kind == EntityKind::zombified_piglin));
                } else if (body->uses_mob_payload()) {
                    if (gameplay::equipped_kind(body->kind) && !body->mob().silent &&
                        body->kind != EntityKind::armor_stand && body->kind != EntityKind::giant) {
                        using Voice = server::Wire::HostileVoice;
                        static_assert(std::to_underlying(Voice::pillager) - std::to_underlying(Voice::horse) ==
                                      std::to_underlying(EntityKind::pillager) - std::to_underlying(EntityKind::horse));
                        // The creaking follows the displays in the save tags, outside the mob ranges.
                        const auto voice = body->kind == EntityKind::creaking ? Voice::creaking :
                            gameplay::wild_kind(body->kind) ?
                            static_cast<Voice>(std::to_underlying(Voice::bat) +
                            std::to_underlying(body->kind) - std::to_underlying(EntityKind::bat)) :
                            body->kind >= EntityKind::wither ?
                            static_cast<Voice>(std::to_underlying(Voice::wither) +
                            std::to_underlying(body->kind) - std::to_underlying(EntityKind::wither)) :
                            body->kind == EntityKind::happy_ghast ?
                            (body->mob().equipped().profile.young() ? Voice::ghastling : Voice::happy_ghast) :
                            static_cast<Voice>(std::to_underlying(Voice::horse) +
                            std::to_underlying(body->kind) - std::to_underlying(EntityKind::horse));
                        if (voice != Voice::bee && voice != Voice::tadpole)
                            spawn_egg_call_sound({}, body->mob().equipped().profile.young(), at, level, out, voice);
                    }
                    if (body->kind == EntityKind::villager && !body->mob().silent)
                        spawn_egg_call_sound({}, body->resident().age < 0, at, level, out,
                                             server::Wire::HostileVoice::villager);
                    if (body->kind == EntityKind::cat && !body->mob().silent)
                        spawn_egg_call_sound({}, body->mob().cat().profile.age < 0, at, level, out,
                                             server::Wire::HostileVoice::cat);
                    if (body->kind == EntityKind::witch && !body->mob().silent)
                        spawn_egg_call_sound({}, false, at, level, out, server::Wire::HostileVoice::witch);
                    if (body->fire_mob() && !body->mob().silent)
                        spawn_egg_call_sound({}, false, at, level, out, body->kind == EntityKind::blaze ?
                            server::Wire::HostileVoice::blaze : server::Wire::HostileVoice::ghast);
                    if (body->kind == EntityKind::warden && !body->mob().silent)
                        spawn_egg_call_sound({}, false, at, level, out, server::Wire::HostileVoice::warden);
                    if (body->kind == EntityKind::enderman && !body->mob().silent)
                        spawn_egg_call_sound({}, false, at, level, out, server::Wire::HostileVoice::enderman);
                    if (body->kind == EntityKind::silverfish && !body->mob().silent)
                        spawn_egg_call_sound({}, false, at, level, out, server::Wire::HostileVoice::silverfish);
                } else if (body->spider_family()) {
                    if (!body->spider().silent)
                        spawn_egg_call_sound({}, false, at, level, out, server::Wire::HostileVoice::spider);
                } else if (body->kind != EntityKind::creeper) {
                    spawn_egg_call_sound(species, young, at, level, out, server::Wire::HostileVoice::endermite);
                }
                if (e.key.phase == Phase::commands && hand && hand->cooldown &&
                    hand->cooldown->trigger == ItemCooldown::Trigger::direct) {
                    if (players_.at(hand->id).key() != key) throw std::logic_error("foreign spawn egg timer");
                    start_cooldown(hand->id, hand->cooldown);
                }
                break;
            }
            if (body->zombie_family()) {
                if (!body->zombie().baby) throw std::logic_error("expected an undead infant");
                view_.announce(level, *body, out, true, &family);
            } else if (gameplay::equipped_kind(body->kind) || body->kind == EntityKind::cat) {
                if (body->kind == EntityKind::cat ? body->mob().cat().profile.age >= 0 :
                    !body->mob().equipped().profile.young())
                    throw std::logic_error("expected an infant from the matching spawn egg");
                view_.announce(level, *body, out, true, &family);
            } else if (body->kind == EntityKind::villager) {
                if (body->resident().age >= 0) throw std::logic_error("expected a villager infant");
                view_.announce(level, *body, out, true, &family);
            } else {
                if (!species || body->animal().timers.age >= 0 || body->animal().hatched ||
                    body->animal().activity.origin != gameplay::animal::BreedOrigin::born)
                    throw std::logic_error("unsupported spawn egg child");
                // The child has zero body yaw. Sample the observed small initial
                // head offset from a copy of its stream, shared by all observers.
                auto random = gameplay::LevelRandom::from_state(body->own_random);
                const auto head = random.next_float() * (2.f * std::numbers::pi_v<float>);
                view_.announce(level, *body, out, true, &family, nullptr, {}, head);
            }
            const auto owner = online_.find({key.hi, key.lo});
            if (owner == online_.end() || players_.at(owner->second).dimension != level) break;
            const auto id = owner->second;
            const auto swing = wire_.animate(players_.at(id).number, e.a ? 3 : 0);
            out.send(id, swing);
            if (const auto seen = followers_.find(id); seen != followers_.end())
                for (const auto viewer : seen->second) out.send(viewer, swing);
            break;
        }
        case bundle_use:
            if (current_projection && (!prefix_ || i >= prefix_->records)) bundle_feedback(e, false, out);
            break;
        case entity_spawn_position:
            // The preceding spawn record has announced the whole bundle
            // to nearby players. Only the sender receives the confirmation.
            if (summon_reply) {
                out.send(summon_reply->first, std::move(summon_reply->second));
                summon_reply.reset();
            }
            break;
        case fishing_cast: case fishing_reel: case fishing_bite: case fishing_splash:
            if (!current_projection) break;
            if (e.kind == fishing_cast &&
                (i + 1 >= events.size() || events[i + 1].kind != entity_spawned ||
                 events[i + 1].a != e.a || events[i + 1].c != std::to_underlying(EntityKind::fishing_bobber)))
                throw std::logic_error("unlinked line appearance");
            if (e.kind == fishing_bite &&
                (i + 1 >= events.size() || !fishing_event::particles(e, events[i + 1])))
                throw std::logic_error("unlinked fishing bite");
            fishing_sound(e, out);
            break;
        case fishing_particles:
            if (!current_projection) break;
            if (!i) throw std::logic_error("missing fishing bite");
            this->fishing_particles(events[i - 1], e, out);
            break;
        case fishing_pull:
            if (!current_projection) break;
            if (i + 1 >= events.size() || events[i + 1].kind != entity_removed || events[i + 1].a != e.a ||
                events[i + 1].dimension != level || e.key.phase != Phase::commands || !e.a ||
                events[i + 1].pos != e.pos || events[i + 1].key.root != e.key.root)
                throw std::logic_error("unlinked fishing pull");
            if (!e.b && !e.c) {
                const unsigned count = i + 2 < events.size() && events[i + 2].kind == player_bow_broken ? 6 : 5;
                if (i + count > events.size() || !fishing_event::impulse(std::span{events}.subspan(i, count)))
                    throw std::logic_error("missing fishing velocity");
            }
            view_.burst_throw({level, {e.a}}, out, animal_frames, 31);
            break;
        case fishing_pull_entity:
            if (current_projection && (i + 1 >= events.size() || events[i + 1].kind != fishing_impulse))
                throw std::logic_error("incomplete fishing velocity");
            break;
        case fishing_impulse:
            if (current_projection) view_.fishing_motion(std::span{events}.first(i + 1), out, animal_frames);
            break;
        case entity_spawned: case entity_loaded: {
            if (current_projection && i + 3 < events.size() &&
                spawn_egg_appearance(std::span{events}.subspan(i, 4))) break; // Sent with its feedback.
            if (i + 2 >= events.size() || events[i + 1].kind != entity_spawn_position ||
                events[i + 2].kind != entity_spawn_velocity || events[i + 1].dimension != level || events[i + 2].dimension != level)
                throw std::logic_error("incomplete entity spawn");
            if (i == reward) break; // Already delivered, but observe() still visits every record.
            if (e.kind == entity_spawned && prefix_ && i < prefix_->records &&
                (prefix_->spin_roots.contains(e.key.root) || prefix_->fish_roots.contains(e.key.root))) {
                if (!prefix_->snapshot.spawned.contains({level, {e.a}}))
                    throw std::logic_error("missing frozen birth at thaw");
                break;
            }
            auto entity = appearance(engine, e, unpack(events[i + 1]), unpack(events[i + 2]));
            if (current_projection && e.kind == entity_spawned && i + 3 < events.size() &&
                events[i + 3].kind == ghastling_spawn) {
                const auto& cue = events[i + 3];
                if (bundle_.protocol != 772 || !entity || entity->kind != EntityKind::happy_ghast ||
                    !entity->mob().equipped().profile.young() || cue.a != e.a || cue.pos != e.pos ||
                    cue.dimension != level || cue.b || cue.c ||
                    entity->position != unpack(events[i + 1]) || unpack(events[i + 2]) != Vec3{})
                    throw std::logic_error("invalid ghastling hatch");
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            if (current_projection && e.kind == entity_spawned && i + 3 < events.size() &&
                structure_appearance(std::span{events}.subspan(i, 4))) {
                const bool guard = events[i + 3].kind == iron_golem_built;
                if (!entity || std::to_underlying(entity->kind) != e.c || !entity->uses_mob_payload() ||
                    entity->position != unpack(events[i + 1]) || entity->velocity != Vec3{} ||
                    unpack(events[i + 2]) != Vec3{} || entity->mob().player_created != guard ||
                    (events[i + 3].kind != silverfish_smoke && i + 3 != assembled))
                    throw std::logic_error("inconsistent structure appearance");
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            // A birth from a cage pairs with its effect, before fish and
            // hostile actors reach their ordinary appearance paths. Trial
            // spawners, hives and creaking hearts have no such effect.
            const bool caged = (e.key.phase == Phase::entities || e.key.phase == Phase::block_entities) &&
                i + 3 < events.size() && events[i + 3].key.root == e.key.root && events[i + 3].kind == level_event &&
                events[i + 3].a == 2004;
            if (current_projection && e.kind == entity_spawned && caged && entity &&
                (entity->undead_family() || entity->fish_family() || entity->has_ground_body() ||
                 entity->kind == EntityKind::endermite ||
                 (gameplay::animal_species(entity->kind) &&
                  (entity->animal().activity.from_spawner() || entity->animal().activity.from_spawn_egg())))) {
                if (std::to_underlying(entity->kind) != e.c || entity->position != unpack(events[i + 1]) ||
                    entity->velocity != unpack(events[i + 2]))
                    throw std::logic_error("inconsistent spawner appearance");
                auto next = e.key;
                for (std::size_t j = 1; j <= 3; ++j) {
                    ++next.seq;
                    if (i + j >= events.size() || events[i + j].key != next || events[i + j].dimension != level)
                        throw std::logic_error("unlinked spawner appearance");
                }
                const auto& effect = events[i + 3];
                if (effect.b || effect.c) throw std::logic_error("invalid spawner effect");
                cage_effect = i + 3;
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            if (const auto count = conversion_size(std::span{events}.subspan(i));
                count && e.kind == entity_spawned && e.key.phase == Phase::entities) {
                const auto frame = conversion_frame(std::span{events}.subspan(i, count));
                if (!entity || std::to_underlying(entity->kind) != e.c || entity->position != unpack(events[i + 1]) ||
                    entity->velocity != unpack(events[i + 2]))
                    throw std::logic_error("inconsistent undead appearance");
                // The snow conversion effect precedes the new entity.
                // Drowning announces its effect after removing the old one.
                if (entity->kind == EntityKind::stray && !entity->undead().silent)
                    send(nearby(center, 64, level), wire_.level_event(1048, wire_pos(pos), 0));
                view_.announce(level, *entity, out, true, &family, nullptr, {}, {}, frame);
                break;
            }
            if (current_projection && e.kind == entity_spawned && e.c == std::to_underlying(EntityKind::area_effect_cloud)) {
                if (!entity || entity->kind != EntityKind::area_effect_cloud || !entity->area_cloud().valid() ||
                    entity->area_cloud().age || e.key.phase != Phase::entities || !e.key.root || e.key.root == e.a ||
                    entity->position != unpack(events[i + 1]) || entity->velocity != Vec3{} || unpack(events[i + 2]) != Vec3{})
                    throw std::logic_error("invalid area cloud appearance");
                if (entity->area_cloud().lingering() &&
                    (i + 3 >= events.size() || events[i+3].kind != splash_hit || events[i+3].a != e.key.root ||
                     events[i+3].key.root != e.key.root || events[i+3].key.phase != e.key.phase ||
                     events[i+3].dimension != level || events[i+3].pos != e.pos ||
                     (events[i+3].c | 0xff000000U) != entity->area_cloud().potion.read().color))
                    throw std::logic_error("unlinked lingering potion cloud");
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            if (current_projection && e.kind == entity_spawned &&
                e.c == std::to_underlying(EntityKind::ominous_item_spawner)) {
                if (!entity || entity->kind != EntityKind::ominous_item_spawner || !entity->ominous_item().valid() ||
                    entity->position != unpack(events[i + 1]) || entity->velocity != unpack(events[i + 2]) ||
                    (e.key.phase == Phase::block_entities && (i + 3 >= events.size() ||
                     events[i + 3].kind != ominous_item_appears || events[i + 3].a != e.a)))
                    throw std::logic_error("invalid ominous item appearance");
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            if (current_projection && e.kind == entity_spawned && e.c < gameplay::entity_kind_count &&
                (gameplay::hanging_kind(static_cast<EntityKind>(e.c)) ||
                 gameplay::exhibit_kind(static_cast<EntityKind>(e.c)))) {
                if (!entity || std::to_underlying(entity->kind) != e.c || !entity->supports_hanging(bundle_) ||
                    !entity->supports_exhibit(bundle_) ||
                    entity->position != unpack(events[i + 1]) || entity->velocity != unpack(events[i + 2]))
                    throw std::logic_error("inconsistent stationary display");
                view_.announce(level,*entity,out,true,&family);
                break;
            }
            if (current_projection && e.kind == entity_spawned && e.c == std::to_underlying(EntityKind::evoker_fangs)) {
                if (!entity || entity->kind != EntityKind::evoker_fangs || !entity->fangs().valid() ||
                    entity->position != unpack(events[i + 1]) || entity->velocity != unpack(events[i + 2]))
                    throw std::logic_error("inconsistent fang appearance");
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            if (current_projection && e.kind == entity_spawned && e.c == std::to_underlying(EntityKind::ender_dragon)) {
                if (!entity || entity->kind != EntityKind::ender_dragon || !entity->dragon().valid() ||
                    entity->position != unpack(events[i + 1]) || entity->velocity != unpack(events[i + 2]))
                    throw std::logic_error("inconsistent Ender dragon appearance");
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            if (current_projection && e.kind == entity_spawned && e.c == std::to_underlying(EntityKind::end_crystal)) {
                if (!entity || entity->kind != EntityKind::end_crystal || !entity->crystal().valid() ||
                    entity->position != unpack(events[i + 1]) || entity->velocity != unpack(events[i + 2]))
                    throw std::logic_error("inconsistent End crystal appearance");
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            if (current_projection && e.kind == entity_spawned && e.c == std::to_underlying(EntityKind::lightning_bolt)) {
                if (!entity || entity->kind != EntityKind::lightning_bolt || unpack(events[i + 2]) != Vec3{})
                    throw std::logic_error("inconsistent lightning appearance");
                const auto origin = unpack(events[i + 1]);
                const auto current = engine.entity(level, {e.a});
                const auto strike = current ? current->position : entity->position;
                // A channeling bolt is announced at the bottom center of the
                // touched block. The first move can then reach a rod's face.
                const auto delta = [](double from, double to) {
                    const auto value = std::floor(to * 4096 + .5) - std::floor(from * 4096 + .5);
                    if (!(value >= INT16_MIN && value <= INT16_MAX))
                        throw std::logic_error("invalid lightning displacement");
                    return static_cast<std::int16_t>(value);
                };
                const std::array shift{delta(origin.x, strike.x), delta(origin.y, strike.y), delta(origin.z, strike.z)};
                entity->position = origin;
                const auto first = family.size();
                view_.announce(level, *entity, out, true, &family);
                for (auto j = first; j < family.size(); ++j) family[j].offset = shift;
                break;
            }
            if (e.kind == entity_spawned && entity && (entity->fish_family() ||
                (gameplay::bucket_amphibian(entity->kind) && i + 3 < events.size() && events[i + 3].kind == fish_released))) {
                if (e.c != std::to_underlying(entity->kind) || entity->position != unpack(events[i + 1]) ||
                    entity->velocity != unpack(events[i + 2]))
                    throw std::logic_error("inconsistent fish appearance");
                if (i + 3 < events.size() && events[i + 3].kind == fish_released) {
                    if (!fish_release_appearance(std::span{events}.subspan(i, 4)))
                        throw std::logic_error("misplaced fish release");
                    if (e.key.phase == Phase::block_ticks) reserve_machine();
                    fish_release(events[i + 3], *entity, out, released);
                } else view_.announce(level, *entity, out, true, &family);
                break;
            }
            if (e.kind == entity_spawned && e.c == std::to_underlying(EntityKind::endermite)) {
                if (!entity || entity->kind != EntityKind::endermite || entity->position != unpack(events[i + 1]) ||
                    entity->velocity != unpack(events[i + 2]))
                    throw std::logic_error("inconsistent endermite appearance");
                view_.announce(level, *entity, out, true, &family);
                break;
            }
            const bool fishing_reward = current_projection && e.kind == entity_spawned &&
                e.key.phase == Phase::commands && i >= 3 && i + 3 < events.size() &&
                e.c == std::to_underlying(EntityKind::experience_orb) && events[i - 3].kind == entity_spawned &&
                events[i - 3].c == std::to_underlying(EntityKind::item) && events[i - 3].a + 1 == e.a &&
                events[i - 3].key.root == e.key.root && events[i + 3].key.root == e.key.root &&
                events[i + 3].kind == entity_removed;
            if (fishing_reward || i < bottle_end || ((hostile_reward || fatal_hostile) && e.kind == entity_spawned &&
                                   e.c == std::to_underlying(EntityKind::experience_orb))) {
                if (!entity || entity->kind != EntityKind::experience_orb ||
                    gameplay::entity_payload(*entity) != e.b || entity->position != unpack(events[i + 1]))
                    throw std::logic_error("inconsistent experience orb appearance");
                // The birth snapshot predates launch. The third record
                // carries the actual impulse for these rewards.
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
            if (current_projection && i && prefix_ && i < prefix_->records &&
                (events[i - 1].kind == crossbow_shot_sound || entity->kind == EntityKind::firework_rocket ||
                 entity->kind == EntityKind::trident)) {
                const auto shot = prefix_->snapshot.spawned.find({level, entity->id});
                if (shot == prefix_->snapshot.spawned.end() || shot->second != *entity)
                    throw std::logic_error("frozen projectile appearance changed");
                break;
            }
            // Command blocks summon in the same phase, without the sound of a launch.
            const bool machine = e.key.phase == Phase::block_ticks && i + 3 < events.size() &&
                events[i + 3].key.root == e.key.root && events[i + 3].kind == level_event &&
                (events[i + 3].a == 1002 || events[i + 3].a == 1018 || events[i + 3].a == 1051);
            if (current_projection && e.kind == entity_spawned && machine) {
                const bool arrow = entity->kind == EntityKind::arrow && entity->arrow().shot &&
                                   entity->arrow().shot->ownerless;
                const auto* thrown = player_throw(*entity);
                const bool charge = entity->kind == EntityKind::small_fireball &&
                                    entity->fireball().owner == circuit::entity::Uuid{};
                if (charge && (!entity->supports_fireball(bundle_) ||
                    entity->fireball().item.item != gameplay::items::fire_charge))
                    throw std::logic_error("invalid dispensed fire charge");
                const bool wind = entity->kind == EntityKind::wind_charge;
                if (wind && (entity->fireball().owner != circuit::entity::Uuid{} || !entity->supports_fireball(bundle_)))
                    throw std::logic_error("invalid dispensed wind charge");
                if (arrow || charge || wind || (thrown && thrown->ownerless)) {
                    auto next = e.key;
                    for (std::size_t j = 1; j <= 4; ++j) {
                        ++next.seq;
                        if (i + j >= events.size() || events[i + j].key != next || events[i + j].dimension != level)
                            throw std::logic_error("unlinked dispenser appearance");
                    }
                    const auto& sound = events[i + 3];
                    const auto& smoke = events[i + 4];
                    if (sound.kind != level_event || sound.a != (wind ? 1051u : charge ? 1018u : 1002u) || sound.b || sound.c ||
                        smoke.kind != level_event || smoke.a != 2000 || smoke.b > 5 || smoke.c ||
                        sound.pos != smoke.pos || entity->position != unpack(events[i + 1]) ||
                        entity->velocity != unpack(events[i + 2]))
                        throw std::logic_error("inconsistent dispenser launch");
                    if (charge || wind) {
                        const auto cell = sound.pos.relative(static_cast<Direction>(smoke.b));
                        const Vec3 center{cell.x + .5, cell.y + .5, cell.z + .5};
                        if (entity->position != center) throw std::logic_error("misplaced dispensed fire charge");
                    }
                    auto& shot = dispensed.emplace_back(EntityView::Target{level, entity->id}, arrow);
                    view_.announce(level, *entity, out, true, &shot.items, nullptr, shooter);
                    break;
                }
            }
            if (current_projection && entity->kind == EntityKind::fishing_bobber) {
                if (entity->position != unpack(events[i + 1]) || entity->velocity != unpack(events[i + 2]) ||
                    gameplay::entity_payload_fault(*entity) ||
                    (e.kind == entity_spawned && (!i || events[i - 1].kind != fishing_cast ||
                     events[i - 1].a != e.a || events[i - 1].dimension != level ||
                     events[i - 1].key.root != e.key.root ||
                     (hand && players_.at(hand->id).key() != entity->fishing().owner))))
                    throw std::logic_error("inconsistent fishing appearance");
                view_.announce(level, *entity, out, e.kind == entity_spawned, nullptr, nullptr, shooter);
                break;
            }
            if (current_projection && entity->directional_projectile()) {
                if (!entity->supports_fireball(bundle_) || entity->position != unpack(events[i + 1]) ||
                    entity->velocity != unpack(events[i + 2])) throw std::logic_error("inconsistent fireball appearance");
                view_.announce(level, *entity, out, e.kind == entity_spawned, &family, nullptr, shooter);
                break;
            }
            if (current_projection && entity->kind == EntityKind::trident) {
                if (!entity->supports_trident(bundle_) || entity->trident().projectile.empty() ||
                    entity->position != unpack(events[i + 1]) || entity->velocity != unpack(events[i + 2]))
                    throw std::logic_error("inconsistent trident appearance");
                view_.announce(level, *entity, out, e.kind == entity_spawned, nullptr, nullptr, shooter);
                break;
            }
            if (current_projection && entity->kind == EntityKind::firework_rocket) {
                if (!entity->supports_rocket(bundle_) || entity->rocket().projectile.empty() ||
                    entity->position != unpack(events[i + 1]) || entity->velocity != unpack(events[i + 2]))
                    throw std::logic_error("inconsistent firework appearance");
                std::vector<EntityView::BirthUpdate>* repeat = entity->rocket().attached ? &grants : nullptr;
                if (i && events[i - 1].kind == crossbow_shot_sound) {
                    if (volley.empty() || volley.back().target != EntityView::Target{level, entity->id})
                        throw std::logic_error("unlinked crossbow rocket");
                    repeat = &volley.back().rockets;
                }
                view_.announce(level, *entity, out, e.kind == entity_spawned, repeat, nullptr, shooter);
                if (entity->rocket().attached && hand && entity->rocket().owner == players_.at(hand->id).key()) {
                    hand->boost = clients_.at(hand->id).items[hand->slot] == entity->rocket().projectile;
                    if (hand->cooldown && hand->cooldown->trigger == ItemCooldown::Trigger::projectile)
                        start_cooldown(hand->id, hand->cooldown);
                }
                break;
            }
            if (current_projection && i && bundle_use_data(events[i - 1]) == BundleUse::drop) {
                auto expected = events[i - 1].key;
                ++expected.seq;
                if (events[i - 1].dimension != level || expected != e.key || e.kind != entity_spawned ||
                    entity->kind != EntityKind::item) throw std::logic_error("unlinked bundle drop");
                if (prefix_ && i < prefix_->records) {
                    const auto it = prefix_->snapshot.spawned.find({level, entity->id});
                    if (it == prefix_->snapshot.spawned.end() || it->second != *entity)
                        throw std::logic_error("frozen bundle appearance changed");
                    break;
                }
                view_.announce(level, *entity, out, true, &grants);
                bundle_feedback(events[i - 1], true, out);
                break;
            }
            if (i != newborn) {
                if (e.kind == entity_spawned && i + 3 < events.size() &&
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
                           events[first - 1].key.root == e.key.root && events[first - 1].key.phase == e.key.phase) {
                        // A command program can replace or clear unrelated
                        // slots immediately before granting this stack.
                        const auto& prior = events[first - 1];
                        const auto index = prior.c >> 48;
                        const auto packed = prior.c & ((std::uint64_t{1} << 48) - 1);
                        if (prior.a != receiver.hi || prior.b != receiver.lo || index < 9 || index > offhand_slot ||
                            !packed || !payload(packed, entity->item().stack).same_kind(entity->item().stack))
                            break;
                        --first;
                    }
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
                view_.announce(level, *entity, out, e.kind == entity_spawned, nullptr, nullptr, shooter);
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
        case player_sleep:
            if (has_book() && (e.c & sleep_event::entered)) {
                if (const auto who = online_.find({e.a, e.b}); who != online_.end() && current_projection)
                    clients_.at(who->second).criteria.push_back({"minecraft:slept_in_bed", {}, e.pos});
            }
            break;
        case player_spawn_block:
            break; // delivered with the player's pose
        case animal_landing_particles: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            const Vec3 at{bits_double(e.a), double(pos.y), bits_double(e.b)};
            const auto count = static_cast<std::uint32_t>(e.c);
            const auto support = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.c >> 32));
            if (e.key.phase != Phase::entities || !within_border(at) || block_of(at) != pos ||
                !count || count > 375 || !support)
                throw std::logic_error("invalid landing particles");
            dust(at, level, *support, static_cast<std::int32_t>(count), out);
            dusted_.emplace_back(level, at);
            break;
        }
        case command_kill: {
            if (!current_projection || bundle_.rules->id != portal_rules) break;
            if (!e.a || e.b > UINT8_MAX || (e.c & 0xffff00f8u) || i + 1 >= events.size())
                throw std::logic_error("invalid command death");
            const auto& next = events[i + 1];
            auto key = e.key;
            ++key.seq;
            const Vec3 at{bits_double(next.a), bits_double(next.b), bits_double(next.c)};
            if (!key.seq || next.key != key || next.kind != command_kill_origin || next.pos != pos ||
                next.dimension != level || !finite(at) || !within_border(at) || block_of(at) != pos)
                throw std::logic_error("missing command death position");
            using Kind = gameplay::EntityKind;
            const auto kind = static_cast<Kind>(e.b);
            const auto& registry = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
            const auto type = server::registry_index(registry, "minecraft:damage_type", "minecraft:generic_kill");
            const EntityView::Target victim{level, {e.a}};
            view_.animal_event(victim, out, animal_frames, 0, type);
            if (!(e.c & 1)) {
                const bool young = e.c & 2;
                using Voice = server::Wire::HostileVoice;
                if (auto species = gameplay::animal_species(kind))
                    animal_pain(*species, true, young, at, level, out);
                else if (const auto fish = gameplay::fish_species(kind); fish != FishSpecies::none)
                    emit_fish_sound(fish, server::Wire::FishSound::death, at, level, out);
                else if (kind == Kind::slime || kind == Kind::magma_cube)
                    slime_cue(server::Wire::SlimeSound::death, (e.c >> 8) & 255, kind == Kind::magma_cube, at, level, out);
                else if (const auto ground = gameplay::ground_species(kind); ground != GroundSpecies{})
                    ground_pain(ground, std::bit_cast<float>(static_cast<std::uint32_t>(e.c >> 32)), 0, false, at, level, out, young);
                else if (kind == Kind::creeper || kind == Kind::endermite || kind == Kind::spider || kind == Kind::cave_spider)
                    animal_pain({}, true, false, at, level, out, kind == Kind::creeper ? Voice::creeper :
                                kind == Kind::endermite ? Voice::endermite : Voice::spider);
                else {
                    const auto voice = kind == Kind::wither_skeleton || kind == Kind::husk ?
                        variant_voice(kind == Kind::wither_skeleton) :
                        undead_voice(kind == Kind::drowned, e.c & 4, gameplay::skeleton_species(kind),
                                     kind == Kind::zombified_piglin);
                    animal_pain({}, true, young, at, level, out, voice);
                }
            }
            view_.animal_event(victim, out, animal_frames, 3);
            break;
        }
        case command_kill_origin: break;
        case animal_fall_hurt:
        case animal_void_hurt: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            const bool impact = e.kind == animal_fall_hurt;
            const bool zombie = impact && (e.b & hostile_fall);
            const auto ground = zombie ? ground_fall_species(e.b) : GroundSpecies{};
            const auto before = ground != GroundSpecies{} ? read_ground_health(ground, e.c) :
                                zombie ? read_hostile_health(e.c) : read_animal_health(e.c);
            const auto after = zombie ? read_hostile_fall_health(e.b, e.c) :
                impact ? read_fall_health(e.b, e.c) : read_animal_health(e.b);
            if (e.key.phase != Phase::entities || e.key.root != e.a || !e.a || !before || !*before || !after ||
                (!impact && *after != std::max(0.f, *before - 4.f))) throw std::logic_error("invalid animal injury");
            const auto& registry = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
            const auto type = server::registry_index(registry, "minecraft:damage_type",
                                                      impact ? "minecraft:fall" : "minecraft:out_of_world");
            const EntityView::Target target{level, {e.a}};
            const auto fallen = impact ? engine.entity(level, target.second) : std::nullopt;
            // Before the cry, as for players.
            if (fallen) {
                const auto attribute = [&](contracts::AttributeKey key, double usual) {
                    return fallen->attribute(key, gameplay::own_attribute(*fallen, key, wire_.protocol()).value_or(usual));
                };
                const auto* gait = view_.gait(target);
                fall_sounds(engine, *fallen, level, gait && footsteps::heavy(gait->fallen(), gait->at().y - fallen->position.y,
                            attribute(contracts::AttributeKey::safe_fall_distance, 3), attribute(contracts::AttributeKey::fall_damage_multiplier, 1),
                            wire_.protocol()), out);
            }
            view_.animal_event(target, out, animal_frames, !impact && *after == 0 ? 3 : 0, type);
            if (const auto species = fallen ? gameplay::animal_species(fallen->kind) : std::nullopt; species && !zombie)
                if (fallen->kind != gameplay::EntityKind::pig || !fallen->animal().pig.read().silent)
                    animal_pain(*species, *after == 0, fallen->animal().timers.age < 0, fallen->position, level, out);
            if (zombie) {
                const auto body = engine.entity(level, target.second);
                if (body && ground != GroundSpecies{}) {
                    if (gameplay::ground_species(body->kind) != ground)
                        throw std::logic_error("inconsistent ground mob landing");
                    if (slime_species(ground)) {
                        const auto size = body->mob().slime.size;
                        if (small_slime_fall(e.b) != (size == 1))
                            throw std::logic_error("inconsistent slime landing size");
                        using Cue = server::Wire::SlimeSound;
                        if (!(e.b & ground_fall_silent))
                            slime_cue(*after ? Cue::hurt : Cue::death, size, ground == GroundSpecies::magma_cube,
                                      body->position, level, out);
                    } else ground_pain(ground, *before, *after, e.b & ground_fall_silent, body->position, level, out);
                } else if (body && body->spider_family() && e.b & hostile_spider) {
                    if (((e.b & hostile_cave_spider) != 0) != (body->kind == gameplay::EntityKind::cave_spider))
                        throw std::logic_error("inconsistent spider landing");
                    if (!(e.b & hostile_spider_silent))
                        animal_pain({}, *after == 0, false, body->position, level, out, server::Wire::HostileVoice::spider);
                } else if (body && body->kind == gameplay::EntityKind::creeper && e.b & hostile_creeper) {
                    if (!(e.b & hostile_creeper_silent))
                        animal_pain({}, *after == 0, false, body->position, level, out, server::Wire::HostileVoice::creeper);
                } else if (body && body->undead_family() && !(e.b & hostile_undead_silent))
                    animal_pain({}, *after == 0, e.b & hostile_baby, body->position, level, out,
                                variant_fall(e.b) ? variant_voice((e.b & ground_fall_mask) == wither_skeleton_fall) :
                                undead_voice(e.b & hostile_drowned, e.b & hostile_submerged,
                                             hostile_fall_species(e.b), e.b & hostile_zombified_piglin));
            }
            if (impact && *after == 0) {
                fatal_impact = target;
                fatal_root = e.key.root;
                fatal_hostile = zombie;
            }
            break;
        }
        case cauldron_contact: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            using enum cauldron_event::Action;
            const auto action = cauldron_event::action(e);
            if (action == creature_struck) {
                // The creature already published its tracked fire bit for this turn.
                view_.defer_fire_flag({level, {e.a}}, e.key.tick, false);
                break;
            }
            const bool immersed = action == neutral_immersed || action == hostile_immersed;
            if (action == neutral_extinguished || action == hostile_extinguished || action == creature_ignited || immersed) {
                if (e.key.phase != Phase::entities || e.key.root != e.a || !e.a || e.b ||
                    (immersed && bundle_.protocol != 772))
                    throw std::logic_error("invalid animal fire contact");
                view_.defer_fire_flag({level, {e.a}}, e.key.tick, action != creature_ignited);
                if (immersed) {
                    using Category = server::Wire::SoundCategory;
                    quench_sound(e, cauldron_event::origin(e), action == neutral_immersed ? Category::neutral : Category::hostile);
                }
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
                 e.c == std::to_underlying(EntityKind::endermite) ||
                 (e.c <= UINT8_MAX && gameplay::fish_species(static_cast<EntityKind>(e.c)) != FishSpecies::none));
            if ((impact || e.b == static_cast<std::uint64_t>(gameplay::RemovalReason::fell_out_of_world)) &&
                bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
                view_.animal_event({level, {e.a}}, out, animal_frames, 60);
            if (e.b == static_cast<std::uint64_t>(gameplay::RemovalReason::exploded) && e.key.phase == Phase::entities &&
                e.key.root == e.a) view_.spend({level, {e.a}});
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
        case snow_golem_sheared: case bogged_sheared:
        case sheep_sheared: {
            if (!current_projection) break;
            const bool bogged = e.kind == bogged_sheared;
            const bool snow = e.kind == snow_golem_sheared;
            const bool dispenser = !e.b && !e.c;
            // Use the launch point to recover the position at the time of the cut.
            // The animal can move again before the end of this tick.
            if (!e.a || i + (bogged ? 6 : 3) >= events.size() ||
                e.key.phase != (dispenser ? Phase::block_ticks : Phase::commands))
                throw std::logic_error("missing shearing drop");
            auto next = e.key;
            const auto drop = unpack(events[i + 2]);
            for (std::size_t j = 0; j < (bogged ? 2u : 1u); ++j) {
                const auto& item = events[i + 1 + j * 3];
                const auto& launch = events[i + 2 + j * 3];
                const auto& velocity = events[i + 3 + j * 3];
                const bool mushroom = item.b == pack_stack({gameplay::items::brown_mushroom, 1}) ||
                                      item.b == pack_stack({gameplay::items::red_mushroom, 1});
                ++next.seq;
                if (item.kind != entity_spawned || item.dimension != level || item.key != next || !item.a ||
                    item.c != std::to_underlying(EntityKind::item) ||
                    (j && item.a != events[i + 1].a + 1) ||
                    !(snow ? item.b == pack_stack({gameplay::items::carved_pumpkin, 1}) :
                      bogged ? mushroom : gameplay::wool::one_piece(item.b)))
                    throw std::logic_error("unlinked shearing drop");
                ++next.seq;
                if (launch.kind != entity_spawn_position || launch.dimension != level || launch.key != next ||
                    unpack(launch) != drop)
                    throw std::logic_error("unlinked shearing position");
                ++next.seq;
                if (velocity.kind != entity_spawn_velocity || velocity.dimension != level || velocity.key != next)
                    throw std::logic_error("unlinked shearing velocity");
            }
            auto feet = drop;
            feet.y -= snow ? gameplay::entity_descriptor(EntityKind::snow_golem)->height :
                      bogged ? gameplay::entity_descriptor(EntityKind::bogged)->height : 1.;
            const auto seed = static_cast<std::int64_t>(sound_seed_++);
            for (auto id : nearby(feet, 16, level)) {
                if (const auto number = view_.network_id(id, {level, {e.a}}))
                    send_animal(id, wire_.shear_sound(*number, dispenser, seed, bogged, snow));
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
            view_.stack({level, {e.a}}, e.c, out, partly != i);
            break;
        case boat_slot_changed: case cart_slot_changed:
            if (!e.a || (e.b >> 48) >= 27 || (e.c >> 48))
                throw std::logic_error("invalid cart inventory event");
            // The menu synchronizer compares each viewer's remote slots
            // against the current load, even when the cart crossed a cell.
            break;
        case cart_spawner_reset:
            if (e.key.phase != Phase::entities || !e.a || e.a != e.key.root || e.b || e.c)
                throw std::logic_error("invalid moving spawner reset");
            if (current_projection) view_.animal_event({level, {e.a}}, out, animal_frames, 1);
            break;
        case spawner_reset: {
            if (!current_projection) break;
            if (e.a != 1 || e.c || (e.b == 0 ? e.key.phase != Phase::block_entities :
                e.b == 1 ? e.key.phase != Phase::block_events : e.b != 2 || !programmed(e)))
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
            send(ids, wire_.block_entity_data(wire_pos(pos), 9, spawner_data(*(*entity)->spawner, (*entity)->plan)));
            break;
        }
        case piglin_conversion:
        case skeleton_conversion:
        case husk_conversion:
        case drowned_conversion: {
            const std::size_t before = i && events[i - 1].kind == boat_release ? 5 : 4;
            if (i < before) throw std::logic_error("missing undead conversion");
            const auto group = std::span{events}.subspan(i - before, before + 1);
            (void)conversion_frame(group);
            if (e.kind == drowned_conversion || e.kind == husk_conversion) {
                const bool dry = e.kind == husk_conversion;
                const auto body = appearance(engine, group[0], unpack(group[1]), unpack(group[2]));
                if (!body || body->kind != (dry ? EntityKind::zombie : EntityKind::drowned))
                    throw std::logic_error("missing water conversion replacement");
                if (!body->undead().silent)
                    send(nearby(center, 64, level), wire_.level_event(dry ? 1041 : 1040, wire_pos(pos), 0));
            }
            break;
        }
        case dispensed_equipment: {
            if (!current_projection) break;
            const auto* worn = engine.dispensed_equipment(e.key);
            const bool mob = (e.c & mob_equipment_flag) != 0;
            const bool extra = !mob && e.c >= extra_equipment_first;
            if (!worn || (extra && bundle_.protocol != 772) ||
                (mob ? !dispensed_mob_equipment(e, *worn) : i == 0 || !dispensed_equipment_pair(events[i - 1], e, *worn)))
                throw std::logic_error("invalid dispensed equipment");
            const auto& item = worn->item;
            const auto component = equippable(item.components);
            const auto range = component ? component->equip_sound.range.value_or(16.f) : 16.f;
            const auto listeners = nearby(worn->feet, range, level);
            if (listeners.empty()) break;
            reserve_machine();
            const auto seed = static_cast<std::int64_t>(sound_seed_++);
            using Category = server::Wire::SoundCategory;
            const auto category = mob ? Category::hostile : Category::player;
            if (!component && item.item == gameplay::items::shield)
                send(listeners, wire_.player_sound(server::Wire::PlayerSound::equip_generic, worn->feet, 1, 1, seed, category));
            else
                send(listeners, wire_.equipment_sound(item, worn->feet, seed, category));
            break;
        }
        case dispenser_action: {
            const auto action = contracts::dispenser_action(e);
            if (!action || bundle_.rules->id != portal_rules) throw std::logic_error("invalid dispenser effect");
            using enum DispenserAction;
            if (*action == mud) mud_splashes(e, out, reserve_machine);
            const auto listeners = nearby(center, 16, level);
            if (listeners.empty()) break;
            reserve_machine();
            const auto seed = static_cast<std::int64_t>(sound_seed_++);
            if (*action == mud) send(listeners, wire_.vessel_sound(VesselUse::empty_bottle, pos, seed));
            else if (*action == place_shulker) send(listeners, wire_.place_shulker_sound(pos, seed));
            else if (*action == charge_anchor) send(listeners, wire_.charge_anchor_sound(pos, seed));
            else {
                const auto kind = *action == pour_water ? ContainerUse::pour_water :
                                  *action == pour_lava ? ContainerUse::pour_lava :
                                  *action == place_snow ? ContainerUse::place_snow :
                                  *action == shear_hive ? ContainerUse::shear_hive : ContainerUse::evaporate;
                const auto pitch = *action == evaporate ? evaporation_pitch(e) : 1.f;
                send(listeners, wire_.container_sound(kind, center, pitch, seed));
            }
            break;
        }
        case workstation_use: {
            if (!current_projection) break;
            const auto cue = workstation_data(e);
            if (!cue) throw std::logic_error("invalid workstation feedback");
            using Cue = WorkstationUse;
            int event = 0;
            switch (cue->action) {
            case Cue::cut: case Cue::weave: case Cue::map: {
                const auto source = std::tuple{level, pos, cue->action};
                const auto [it, first] = heard.try_emplace(PlayerKey{e.a, e.b}, source);
                if (!first && it->second == source) continue;
                if (!first) it->second = source;
                break;
            }
            case Cue::smith: event = 1044; break;
            case Cue::grind: event = 1042; break;
            case Cue::forge: event = 1030; break;
            case Cue::break_anvil: event = 1029; break;
            case Cue::enchant: break;
            }
            // Local world events use the block coordinates as their
            // distance origin. Sounds come from the block center.
            if (event)
                send(nearby({double(pos.x), double(pos.y), double(pos.z)}, 64, level), wire_.level_event(event, wire_pos(pos), 0));
            else
                send(nearby(center, 16, level), wire_.workstation_sound(*cue, pos, static_cast<std::int64_t>(sound_seed_++)));
            break;
        }
        case decorated_pot_use:
            if (current_projection && (!prefix_ || i >= prefix_->records)) play_pot(e, out);
            break;
        case decorated_pot_wobble: {
            if (!current_projection) break;
            if (!pot::valid(e) || e.key.phase != Phase::block_events || !i ||
                events[i - 1].kind != block_event_executed || events[i - 1].dimension != level ||
                events[i - 1].pos != pos || events[i - 1].key.root != e.key.root || events[i - 1].b != 2 ||
                events[i - 1].a != std::to_underlying(gameplay::BlockType::other) || events[i - 1].c != 1)
                throw std::logic_error("invalid decorated pot block event");
            const auto block = tables_.block_id("minecraft:decorated_pot").value();
            send(nearby({double(pos.x), double(pos.y), double(pos.z)}, 64, level),
                 wire_.block_event(wire_pos(pos), 1, static_cast<std::uint8_t>(e.a), block));
            break;
        }
        case vibration_source: {
            if (!current_projection) break;
            if (i + 1 == events.size() || !gameplay::in_world(bundle_.shape(level), pos))
                throw std::logic_error("missing vibration destination");
            const auto bytes = wire_.vibration(e, events[++i]);
            send(nearby(unpack(e), 32, level), bytes);
            break;
        }
        case vibration_travel:
            if (current_projection) throw std::logic_error("orphan vibration destination");
            break;
        case catalyst_bloom:
        case sculk_spread:
        case sculk_charge:
            if (current_projection && (!prefix_ || i >= prefix_->records)) play_catalyst(e, out);
            break;
        case shrieker_warning:
            if (current_projection) {
                const Vec3 origin{double(pos.x), double(pos.y), double(pos.z)};
                send(nearby(origin, 80, level), wire_.sensor_sound(e, static_cast<std::int64_t>(sound_seed_++)));
            }
            break;
        case sensor_click:
        case vibration_resonance:
            if (current_projection) {
                if (!gameplay::in_world(bundle_.shape(level), pos)) throw std::logic_error("invalid vibration sound position");
                send(nearby({pos.x + .5, pos.y + .5, pos.z + .5}, 16, level),
                     wire_.sensor_sound(e, static_cast<std::int64_t>(sound_seed_++)));
            }
            break;
        case scaffold_place:
            if (current_projection && (!prefix_ || i >= prefix_->records)) play_scaffold(e, out);
            break;
        case sign_open:
        case sign_action:
            // Sent before the block changes of this tick.
            if (current_projection && e.key.phase != Phase::commands) throw std::logic_error("invalid sign cue");
            break;
        case campfire_sound:
            if (current_projection && (!prefix_ || i >= prefix_->records)) play_campfire(e, out);
            break;
        case brush_stroke: case brush_complete: case brush_shatter:
            if (current_projection && (!prefix_ || i >= prefix_->records)) play_brush(e, out);
            break;
        case brush_update: {
            if (!current_projection) break;
            const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.a));
            if (!programmed(e) || !gameplay::in_world(bundle_.shape(e.dimension), e.pos) ||
                e.b || e.c || e.a > UINT32_MAX || !state || !gameplay::brushable(*state))
                throw std::logic_error("invalid brush update");
            break;
        }
        case trial_update: {
            if (!current_projection) break;
            const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.a));
            if ((!programmed(e) && e.key.phase != Phase::block_entities) ||
                !gameplay::in_world(bundle_.shape(e.dimension), e.pos) || e.b || e.c || e.a > UINT32_MAX ||
                !state || !gameplay::trial_cell::block(*state))
                throw std::logic_error("invalid trial update");
            // The final block and its visible tag are sent together.
            break;
        }
        case TraceKind::trial_event:
            if (current_projection) {
                // The eyes of a player can be above the world.
                if (!contracts::trial_event::event(e) ||
                    (!gameplay::in_world(bundle_.shape(e.dimension), e.pos) && (e.a != 3020 || e.b)))
                    throw std::logic_error("invalid trial signal");
                send(nearby({e.pos.x + .5, e.pos.y + .5, e.pos.z + .5}, 64, e.dimension),
                     wire_.level_event(static_cast<int>(e.a), wire_pos(e.pos), static_cast<int>(e.b)));
            }
            break;
        case ominous_item_ready:
        case ominous_item_appears:
        case ominous_item_launch: {
            if (!current_projection) break;
            // A cage creates its holder among blocks. A summoned holder
            // can warn and release at any legal entity height.
            const auto& shape = bundle_.shape(e.dimension);
            if (!contracts::trial_event::item(e) || !within_border(e.pos) ||
                !(e.kind == ominous_item_appears ? shape.contains_y(e.pos.y) : gameplay::entity_level(bundle_, shape, e.pos.y)))
                throw std::logic_error("invalid ominous item cue");
            const auto adjacent = [&](std::size_t first, std::size_t last) {
                if (last >= events.size()) return false;
                auto key = events[first].key;
                for (auto j = first; j <= last; ++j, ++key.seq)
                    if (events[j].dimension != e.dimension || events[j].key != key || events[j].pos != e.pos)
                        return false;
                return true;
            };
            if (e.kind == ominous_item_appears || (e.kind == ominous_item_launch && e.b == 3021)) {
                if (i < 3 || !adjacent(i - 3, i) || events[i - 3].kind != entity_spawned ||
                    events[i - 2].kind != entity_spawn_position || events[i - 1].kind != entity_spawn_velocity)
                    throw std::logic_error("missing ominous item birth");
                if (e.kind == ominous_item_appears) {
                    if (events[i - 3].a != e.a || events[i - 3].c != std::to_underlying(EntityKind::ominous_item_spawner))
                        throw std::logic_error("wrong ominous item source");
                } else if (events[i - 3].a == e.a || !adjacent(i, i + 1) ||
                           events[i + 1].kind != entity_removed || events[i + 1].a != e.a)
                    throw std::logic_error("missing ominous item retirement");
            } else if (e.kind == ominous_item_launch &&
                       (!adjacent(i, i + 4) || events[i + 1].kind != entity_spawned ||
                        events[i + 4].kind != ominous_item_launch || events[i + 4].b != 3021))
                throw std::logic_error("unpaired ominous launch sound");
            if (e.kind == ominous_item_launch)
                send(nearby({e.pos.x + .5, e.pos.y + .5, e.pos.z + .5}, 64, e.dimension),
                     wire_.level_event(static_cast<int>(e.b), protocol::folded(wire_pos(e.pos)), static_cast<int>(e.c)));
            else
                send(nearby({e.pos.x + .5, e.pos.y + .5, e.pos.z + .5}, 16, e.dimension),
                     wire_.trial_sound(e, static_cast<std::int64_t>(sound_seed_++)));
            break;
        }
        case trial_sound:
            if (current_projection && (!prefix_ || i >= prefix_->records)) play_trial(e, out);
            break;
        case trial_omen:
            // The avatar effect diff already sends removal, replacement and
            // the sound to nearby players. Keep the conversion in the log.
            if (current_projection && (e.key.phase != Phase::block_entities || (!e.a && !e.b) ||
                !e.c || e.c > 256 || !gameplay::in_world(bundle_.shape(e.dimension), e.pos)))
                throw std::logic_error("invalid omen conversion");
            break;
        case ghast_hydration:
            if (current_projection && (!prefix_ || i >= prefix_->records)) play_dried_ghast(e, out);
            break;
        case ghastling_spawn:
            if (current_projection) {
                if (bundle_.protocol != 772 || i < 3 || events[i - 3].kind != entity_spawned ||
                    events[i - 3].c != std::to_underlying(EntityKind::happy_ghast))
                    throw std::logic_error("unpaired ghastling hatch");
                const auto seed = static_cast<std::int64_t>(sound_seed_++);
                for (auto viewer : nearby(center, 16, level))
                    if (const auto number = view_.network_id(viewer, {level, {e.a}}))
                        out.send(viewer, wire_.ghastling_sound(*number, seed));
            }
            break;
        case conduit_place:
        case conduit_sound:
            if (current_projection && (!prefix_ || i >= prefix_->records)) play_conduit(e, out);
            break;
        case conduit_target:
            if (current_projection && (e.key.phase != Phase::block_entities || e.c > 1 ||
                (!e.c && (e.a || e.b)) || !gameplay::in_world(bundle_.shape(e.dimension), e.pos)))
                throw std::logic_error("invalid conduit target");
            break;
        case copper_bulb_sound:
            if (current_projection && (!prefix_ || i >= prefix_->records)) {
                if (e.a != 2 && (i + 1 == events.size() || !bulb_edge(e, events[i + 1])))
                    throw std::logic_error("invalid copper bulb transition");
                play_bulb(e, out);
            }
            break;
        case bell_sound:
            if (current_projection && (!prefix_ || i >= prefix_->records)) play_bell(e, out);
            break;
        case bell_swing: {
            if (!current_projection) break;
            if (e.a < 2 || e.a > 5 || e.b || e.c || !gameplay::in_world(bundle_.shape(level), pos) ||
                e.key.phase != Phase::block_events || !i || events[i - 1].kind != block_event_executed ||
                events[i - 1].dimension != level || events[i - 1].pos != pos ||
                events[i - 1].key.root != e.key.root || events[i - 1].b != 3 ||
                events[i - 1].a != std::to_underlying(gameplay::BlockType::other) || events[i - 1].c != 1)
                throw std::logic_error("invalid bell swing");
            send(nearby({double(pos.x), double(pos.y), double(pos.z)}, 64, level),
                 wire_.block_event(wire_pos(pos), 1, static_cast<std::uint8_t>(e.a),
                                   tables_.block_id("minecraft:bell").value()));
            break;
        }
        case sponge_sound:
            if (current_projection && (!prefix_ || i >= prefix_->records)) play_sponge(e, out);
            break;
        case tripwire_sound:
            if (current_projection && (!prefix_ || i >= prefix_->records)) play_hook(e, out);
            break;
        case jukebox_playback:
            if (current_projection && (!prefix_ || i >= prefix_->records)) jukebox_play(e, out);
            break;
        case jukebox_note: {
            if (!current_projection) break;
            if (e.a > 3 || e.b || e.c || e.key.phase != Phase::block_entities)
                throw std::logic_error("invalid jukebox note");
            const Vec3 at{center.x, pos.y + static_cast<double>(1.2f), center.z};
            send(nearby(at, 32, level), wire_.particles(server::Wire::Particle::note, at,
                 {static_cast<float>(e.a) / 24.f, 0, 0}, 1.f, 0));
            break;
        }
        case warden_attack: case warden_sonic: case warden_status: {
            if (!current_projection) break;
            require_warden(e, e.a);
            if (e.kind == warden_status) {
                if (e.c || (e.b != 61 && e.b != 62)) throw std::logic_error("invalid warden status");
                view_.animal_event({level, {e.a}}, out, animal_frames, static_cast<std::uint8_t>(e.b));
            } else if (!e.b && !e.c) {
                if (e.kind != warden_attack) throw std::logic_error("missing sonic boom recipient");
                // The hand animation precedes the attack sound. A
                // protected target may not produce a second record.
                view_.animal_event({level, {e.a}}, out, animal_frames, 4);
            } else if (i + 1 < events.size() && events[i + 1].kind == animal_arrow_sound) {
                if (i + 3 >= events.size() || !mob_melee_group(events[i + 1], events[i + 2], events[i + 3], &e))
                    throw std::logic_error("unpaired warden impact");
            } else {
                auto next = e.key;
                if (++next.seq == 0 || i + 1 >= events.size() || events[i + 1].kind != player_hurt ||
                    events[i + 1].key != next || events[i + 1].dimension != level ||
                    events[i + 1].a != e.b || events[i + 1].b != e.c)
                    throw std::logic_error("unpaired warden victim");
                if (avatars()) direct_hit(engine, std::span{events}.subspan(i), shooter, out);
            }
            break;
        }
        case warden_sound: {
            if (!current_projection) break;
            if (!e.a || e.a > std::to_underlying(WardenSound::agitated))
                throw std::logic_error("unknown warden sound");
            const auto voice = static_cast<WardenSound>(e.a);
            if (voice != WardenSound::agitated) require_warden(e, e.key.root);
            const auto coord = [](std::uint64_t n) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(n)); };
            const auto x = coord(e.b >> 32), z = coord(e.b), y = coord(e.c >> 32);
            const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.c));
            const auto radius = voice == WardenSound::listen || voice == WardenSound::listen_angry ||
                voice == WardenSound::attack ? 160 :
                voice == WardenSound::roar || voice == WardenSound::charge || voice == WardenSound::boom ? 48 : 80;
            send(nearby({x / 8., y / 8., z / 8.}, radius, level),
                 wire_.warden_sound(voice, x, y, z, pitch, static_cast<std::int64_t>(sound_seed_++)));
            break;
        }
        case warden_beam: {
            if (!current_projection) break;
            require_warden(e, e.key.root);
            auto next = e.key;
            if (++next.seq == 0 || i + 1 >= events.size() || events[i + 1].kind != warden_beam ||
                events[i + 1].key != next || events[i + 1].dimension != level || events[i + 1].pos != e.pos)
                throw std::logic_error("missing sonic boom endpoint");
            const auto& aim = events[++i];
            const Vec3 start{bits_double(e.a), bits_double(e.b), bits_double(e.c)};
            const auto dx = bits_double(aim.a) - start.x;
            const auto dy = bits_double(aim.b) - start.y;
            const auto dz = bits_double(aim.c) - start.z;
            const auto length = std::hypot(dx, dy, dz);
            // Range is measured between feet. A large slime's eyes
            // can sit many blocks above the top of that interval.
            if (!std::isfinite(length) || std::hypot(dx, dz) > 15. || dy < -22. || dy > 88. ||
                std::floor(start.x) != e.pos.x || std::floor(start.z) != e.pos.z ||
                start.y - e.pos.y < 1.6f || start.y - e.pos.y > 1. + 1.6f)
                throw std::logic_error("invalid sonic boom endpoints");
            for (int step = 1; step <= static_cast<int>(length) + 6; ++step) {
                const auto scale = length > 1.e-7 ? step / length : 0.;
                const Vec3 spot{start.x + dx * scale, start.y + dy * scale, start.z + dz * scale};
                send(nearby(spot, 32, level), wire_.simple_particle("minecraft:sonic_boom", spot, {}, 0, 1, false));
            }
            break;
        }
        case enderman_teleport: {
            if (!current_projection) break;
            if (i + 1 >= events.size() || !contracts::enderman::teleport(e, events[i + 1]))
                throw std::logic_error("unpaired enderman teleport");
            const auto at = contact_position::origin(events[++i]);
            if (!e.b) {
                // Both sound records refer to the arrival position, even
                // when the departure cell is outside the audible range.
                const auto audience = nearby(at, 16, level);
                for (int repeat = 0; repeat < 2; ++repeat)
                    send(audience, wire_.player_sound(server::Wire::PlayerSound::enderman_teleport, at, 1, 1,
                         static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::hostile));
            }
            break;
        }
        case enderman_carry: {
            if (!current_projection) break;
            const auto old = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.b));
            const auto now = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.c));
            if (!e.a || e.key.phase != Phase::entities || e.key.root != e.a || !within_border(e.pos) ||
                e.b > UINT32_MAX || e.c > UINT32_MAX || !old || !now || old->is_air() == now->is_air() ||
                old->is_unloaded() || now->is_unloaded())
                throw std::logic_error("inconsistent enderman cargo");
            break;
        }
        case snow_golem_built: case wither_built: case iron_golem_built:
            if (current_projection && i != assembled) throw std::logic_error("missing assembly pattern");
            if (current_projection && has_book()) {
                const auto who = online_.find({e.b, e.c});
                if (who != online_.end())
                    clients_.at(who->second).criteria.push_back({"minecraft:summoned_entity",
                        e.kind == wither_built ? "minecraft:wither" : e.kind == snow_golem_built ?
                            "minecraft:snow_golem" : "minecraft:iron_golem", e.pos});
            }
            break;
        case silverfish_smoke:
            if (!current_projection) break;
            if (e.b ? i + 1 == events.size() || !silverfish_retired(e, events[i + 1]) :
                      i < 3 || !structure_appearance(std::span{events}.subspan(i - 3, 4)))
                throw std::logic_error("inconsistent silverfish appearance");
            view_.animal_event({level, {e.a}}, out, animal_frames, 20);
            break;
        case frog_lay: case frog_hatch: case turtle_lay: case turtle_crack: case turtle_hatch:
        case sniffer_lay: case sniffer_crack: case sniffer_hatch: case tadpole_grow: case armadillo_shed: case turtle_shed:
        case wild_eat: case wild_milk: case wild_bowl: case armadillo_brush:
        case mooshroom_shear: case wolf_dress: case wolf_shear: case wolf_repair:
        case mount_board: case mount_leave: case mount_open: case mount_equipment: case mount_status:
        case ghast_harness: case ghast_shear: case goggles_down: case goggles_up:
        case lead_tie: case lead_untie: case lead_snap: case lead_cut: case knot_place: case knot_break:
        case horse_eat: case horse_angry: case camel_eat: case horse_saddle: case horse_dress:
        case camel_saddle: case horse_jump: case camel_dash: case camel_dash_ready: case camel_sit: case camel_stand: case saddle_shear: case armor_shear: case pig_saddle: case pig_boost: case camel_pose:
        case donkey_chest: case mule_chest: case llama_chest: case llama_dress:
        case donkey_eat: case mule_eat: case llama_eat: case donkey_angry: case mule_angry: case llama_angry:
        case pack_chest: case pack_slot: case llama_spit:
        case strider_saddle: case strider_eat: case strider_retreat: case strider_happy: case strider_boost:
            if (!prefix_ || i >= prefix_->records) mount_event(e, engine, out, animal_frames);
            break;
        case merchant_open: case merchant_trade: case merchant_slots: case merchant_closed: {
            if (!current_projection) break;
            if ((!e.a && !e.b) || !e.c) throw std::logic_error("invalid merchant session");
            if (const auto user = online_.find({e.a, e.b}); user != online_.end()) {
                clients_.at(user->second).refresh_hands = true;
                if (e.kind == merchant_closed) dismiss(user->second, {e.c}, out);
            }
            break;
        }
        case allay_copy: {
            if (!current_projection) break;
            if (i < 3 || !e.a || !e.b || e.a == e.b || e.c > 1 || e.key.phase != Phase::commands ||
                events[i - 3].kind != entity_spawned || events[i - 3].a != e.b ||
                events[i - 3].c != std::to_underlying(EntityKind::allay) ||
                events[i - 3].key.root != e.key.root || events[i - 3].dimension != level ||
                events[i - 2].kind != entity_spawn_position || events[i - 1].kind != entity_spawn_velocity)
                throw std::logic_error("invalid allay duplication");
            view_.animal_event({level, {e.a}}, out, animal_frames, 18);
            break;
        }
        case mob_collect: case resident_collect: {
            if (!current_projection) break;
            if (!e.a || !e.b || e.a == e.b || !e.c || e.c > 127 || e.key.phase != Phase::entities || e.key.root != e.b)
                throw std::logic_error("invalid mob pickup");
            for (const auto& [id, unused] : clients_) {
                const auto item = view_.network_id(id, {level, {e.a}});
                const auto person = view_.network_id(id, {level, {e.b}});
                if (item && person)
                    out.send(id, wire_.take_item_entity(*item, *person, static_cast<std::int32_t>(e.c)));
            }
            break;
        }
        case resident_work: {
            if (!current_projection) break;
            if (!e.a || e.key.phase != Phase::entities || e.key.root != e.a || e.c ||
                !e.b || e.b >= std::size(professions) || e.b == std::to_underlying(Profession::nitwit))
                throw std::logic_error("invalid villager work cue");
            const Vec3 at{pos.x+.5, pos.y+.5, pos.z+.5};
            send(nearby(at, 16, level), wire_.villager_sound(static_cast<Profession>(e.b),
                pos.x*8+4, pos.y*8+4, pos.z*8+4, 1.f, static_cast<std::int64_t>(sound_seed_++)));
            break;
        }
        case nether_conversion: {
            if (!current_projection) break;
            const auto source = static_cast<GroundSpecies>(e.c & 255);
            const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.c >> 32));
            const auto type = source == GroundSpecies::hoglin ? EntityKind::zoglin : EntityKind::zombified_piglin;
            if (!e.a || !e.b || e.a == e.b || (e.c & 0xffffff00U) ||
                (source != GroundSpecies::hoglin && source != GroundSpecies::piglin && source != GroundSpecies::piglin_brute) ||
                e.key.phase != Phase::entities || e.key.root != e.a || i < 4 || events[i-1].kind != entity_removed ||
                events[i-1].a != e.a || events[i-2].kind != entity_spawn_velocity || events[i-3].kind != entity_spawn_position ||
                events[i-4].kind != entity_spawned || events[i-4].a != e.b || events[i-4].c != std::to_underlying(type))
                throw std::logic_error("unlinked nether conversion");
            if (e.c >> 32) {
                const auto at = unpack(events[i-3]);
                send(nearby(at, 16, level), wire_.nether_conversion_sound(source, at, pitch, static_cast<std::int64_t>(sound_seed_++)));
            }
            break;
        }
        case resident_conversion: {
            if (!current_projection) break;
            const auto type = e.c & 255U;
            if (!e.a || !e.b || e.a == e.b || (type != 1 && type != 2) || (e.c & ~511ULL) ||
                e.key.phase != Phase::entities || i < 4 || events[i-1].kind != entity_removed ||
                events[i-1].a != e.a || events[i-4].kind != entity_spawned || events[i-4].a != e.b ||
                events[i-4].c != std::to_underlying(type == 1 ? EntityKind::villager : EntityKind::zombie_villager))
                throw std::logic_error("unlinked villager conversion");
            if (!(e.c & 256))
                send(nearby(center, 64, level), wire_.level_event(type == 1 ? 1027 : 1026, wire_pos(pos), 0));
            break;
        }
        case resident_status:
            if (!current_projection) break;
            if (!e.a || e.c || (e.b != 12 && e.b != 13 && e.b != 14 && e.b != 16))
                throw std::logic_error("invalid villager interaction");
            view_.animal_event({level, {e.a}}, out, animal_frames, static_cast<std::uint8_t>(e.b));
            break;
        case cat_status: {
            if (!current_projection) break;
            const bool birth = e.key.phase == Phase::entities && e.key.root == e.a && e.b == 18;
            if (!e.a || e.c || (e.b != 6 && e.b != 7 && e.b != 18) ||
                (!birth && e.key.phase != Phase::commands))
                throw std::logic_error("invalid cat interaction");
            if (birth) {
                auto key = e.key;
                if (i + 1 == events.size() || key.seq == UINT32_MAX) throw std::logic_error("missing kitten");
                ++key.seq;
                const auto& child = events[i + 1];
                if (child.key != key || child.dimension != level || child.kind != entity_spawned ||
                    child.c != std::to_underlying(EntityKind::cat) || !child.a || child.a == e.a)
                    throw std::logic_error("unlinked kitten");
            }
            view_.animal_event({level, {e.a}}, out, animal_frames, static_cast<std::int8_t>(e.b));
            break;
        }
        case iron_golem_repair: {
            if (!current_projection) break;
            const auto part = [](std::uint64_t q) { return std::bit_cast<std::int32_t>(std::uint32_t(q)) / 8.; };
            const auto pitch = std::bit_cast<float>(std::uint32_t(e.c));
            if (!e.a || e.key.phase != Phase::commands || !(pitch >= .8f && pitch <= 1.2f))
                throw std::logic_error("invalid iron golem repair");
            golem_sound(server::Wire::GolemSound::repair, {part(e.b >> 32), part(e.c >> 32), part(e.b)}, level, out, pitch);
            break;
        }
        case level_event: {
            if (e.a == 1028 && e.c == 1 && current_projection) {
                for (const auto& [viewer, player] : players_) {
                    const auto origin = player.dimension == level ? pos : contracts::block_of(player.position);
                    out.send(viewer, wire_.level_event(1028, wire_pos(origin), 0, true));
                }
                break;
            }
            if (e.a == 2009 && current_projection && prefix_ && i < prefix_->records) break;
            const bool destroyed = e.a == 2001;
            if (destroyed && (e.c == 2 || e.c == 3)) {
                if (!current_projection || (assembled != events.size() && i < assembled)) break;
                const std::size_t cells = e.c == 3 ? 3 : 9;
                if (events.size() - i < cells + 4) throw std::logic_error("incomplete assembly");
                const auto states = assembly_data(palette(), std::span{events}.subspan(i, cells + 4));
                assembled = i + cells + 3;
                for (std::size_t j = 0; j < cells; ++j) {
                    const auto cell = events[i + j].pos;
                    send(nearby({cell.x + .5, cell.y + .5, cell.z + .5}, 64, level),
                         wire_.level_event(2001, wire_pos(cell), states[j]));
                }
                break;
            }
            const bool snow = current_projection && destroyed &&
                (e.key.phase == Phase::block_ticks || ignition::fallen_door(events, i));
            if (!snow && ignition::level_effect(e) && avatars() && config_.chunk_projection == ChunkProjection::current) break;
            // The upper half of a fallen door is told as air (creatures/doors).
            const bool air = current_projection && destroyed && !e.b && ignition::fallen_door(events, i);
            const auto data = destroyed && !air ? ignition::destroyed(palette(), e.b) : static_cast<int>(e.b);
            send(nearby(center, 64, level), wire_.level_event(static_cast<int>(e.a), wire_pos(pos), data));
            if (i == cage_effect) view_.animal_event({level, {events[i - 3].a}}, out, animal_frames, 20);
            break;
        }
        case crystal_detonation: {
            if (!current_projection) break;
            auto key = e.key;
            ++key.seq;
            if (i + 1 == events.size() || events[i + 1].kind != entity_removed ||
                events[i + 1].key != key || events[i + 1].dimension != level ||
                events[i + 1].pos != e.pos || events[i + 1].a != e.a ||
                events[i + 1].b != std::to_underlying(gameplay::RemovalReason::exploded))
                throw std::logic_error("missing End crystal removal");
            view_.begin_crystal(e);
            break;
        }
        case player_cart_blast_source: case cart_blast_source: {
            if (!current_projection) break;
            if (i + 1 == events.size()) throw std::logic_error("unpaired TNT minecart source");
            const auto& next = events[i + 1];
            if (next.kind == explosion) {
                if (!cart_event::detonation(e, next))
                    throw std::logic_error("inconsistent TNT minecart blast");
                break;
            }
            auto key = e.key;
            ++key.seq;
            if (!cart_event::victim(e) || next.dimension != level || next.key != key)
                throw std::logic_error("invalid TNT minecart victim");
            if (next.kind == player_hurt) {
                if (avatars()) direct_hit(engine, std::span{events}.subspan(i), shooter, out);
            } else if (!i || events[i - 1].kind != animal_arrow_sound)
                throw std::logic_error("invalid TNT minecart recipient");
            break;
        }
        case wither_spawn:
            if (!current_projection) break;
            if (e.key.phase != Phase::entities || e.key.root != e.a || !e.a || e.a == UINT64_MAX ||
                e.b || e.c || !within_border(pos)) throw std::logic_error("invalid wither spawn cue");
            for (const auto& [viewer, player] : players_) {
                const auto origin = player.dimension == level ? pos : contracts::block_of(player.position);
                out.send(viewer, wire_.level_event(1023, wire_pos(origin), 0, true));
            }
            break;
        case wither_blast_source: case crystal_blast_source: case creeper_blast_source: {
            if (!current_projection) break;
            if ((!creeper_event::valid_mob_blast(e) && !view_.crystal_source(e)) || i + 1 == events.size())
                throw std::logic_error("invalid explosion source");
            const auto& next = events[i + 1];
            if (next.dimension != level || next.key.phase != e.key.phase || next.key.root != e.key.root)
                throw std::logic_error("unpaired explosion source");
            if (next.kind == player_hurt) {
                if (avatars()) direct_hit(engine, std::span{events}.subspan(i), shooter, out);
            } else if (next.kind != explosion && (!i || events[i - 1].kind != animal_arrow_sound)) {
                throw std::logic_error("invalid blast recipient");
            }
            break;
        }
        case mace_slam: {
            if (e.key.phase != Phase::commands || (!e.a && !e.b) || e.c > 2)
                throw std::logic_error("invalid mace landing");
            if (!current_projection) break;
            const auto who = online_.find({e.a, e.b});
            if (who != online_.end() && players_.at(who->second).dimension == level) {
                const auto& actor = players_.at(who->second);
                out.send(who->second, wire_.entity_motion(actor.number, {0., .01f, 0.}));
                using Sound = server::Wire::PlayerSound;
                const auto sound = e.c == 2 ? Sound::mace_heavy : e.c ? Sound::mace_ground : Sound::mace_air;
                send(nearby(actor.position, 16, level), wire_.player_sound(sound, actor.position, 1, 1,
                    static_cast<std::int64_t>(sound_seed_++)));
            }
            send(nearby(center, 64, level), wire_.level_event(2013, wire_pos(pos), 750));
            break;
        }
        case mace_bystander: {
            auto key = e.key;
            ++key.seq;
            if (e.key.phase != Phase::commands || (!e.a && !e.b) || e.c || i + 1 >= events.size() ||
                events[i + 1].kind != player_impulse || events[i + 1].key != key ||
                events[i + 1].pos != pos || events[i + 1].dimension != level)
                throw std::logic_error("missing mace impulse");
            const auto speed = unpack(events[i + 1]);
            if (!finite(speed)) throw std::logic_error("invalid mace impulse");
            const auto who = online_.find({e.a, e.b});
            if (current_projection && who != online_.end() && players_.at(who->second).dimension == level)
                out.send(who->second, wire_.entity_motion(players_.at(who->second).number, speed));
            break;
        }
        case weapon_burst: {
            auto key = e.key;
            ++key.seq;
            if (e.key.phase != Phase::commands || (!e.a && !e.b) || e.c || i + 1 >= events.size() ||
                events[i + 1].kind != explosion || events[i + 1].key != key ||
                events[i + 1].pos != pos || events[i + 1].dimension != level)
                throw std::logic_error("missing enchanted wind burst");
            break;
        }
        case weapon_wind_block:
        case wind_block:
            if (current_projection) {
                if (!gameplay::in_world(bundle_.shape(level), pos)) throw std::logic_error("invalid wind action position");
                send(nearby(center, 16, level), wire_.wind_click(e, static_cast<std::int64_t>(sound_seed_++)));
            }
            break;
        case wind_burst:
            if (i + 1 == events.size() || !wind_event::burst(e, events[i + 1]))
                throw std::logic_error("missing wind explosion");
            break;
        case fireball_detonation:
            if (i + 1 == events.size() || !fireball_event::detonation(e, events[i + 1]))
                throw std::logic_error("missing fireball explosion");
            break;
        case explosion: {
            const auto origin = unpack(e);
            const bool creeper = i && creeper_event::mob_blast(events[i - 1].kind);
            const bool ball = i && events[i - 1].kind == fireball_detonation;
            const bool enchanted = i && events[i - 1].kind == weapon_burst;
            const bool wind = enchanted || (i && events[i - 1].kind == wind_burst);
            const bool breeze = wind && !enchanted && events[i - 1].b != 0;
            const bool cart = i && events[i - 1].kind == cart_blast_source;
            const bool crystal = i && events[i - 1].kind == crystal_blast_source;
            if (current_projection && crystal && (!view_.crystal_source(events[i - 1]) || events[i - 1].pos != e.pos))
                throw std::logic_error("mismatched End crystal center");
            const bool large = cart ? std::bit_cast<float>(static_cast<std::uint32_t>(events[i - 1].b)) >= 2.f :
                               !(creeper || ball) || (events[i - 1].b >= 2 && events[i - 1].c);
            auto audience = nearby(origin, 64, level);
            // A blast carries each recipient's raw push, including a
            // possible zero vector at the edge. The preceding injury
            // supplies the separate post-movement velocity to trackers.
            std::map<ConnId, Vec3> pushes;
            for (auto j = i + 1; j < events.size() && events[j].kind == player_blast; j += 2) {
                const auto& target = events[j];
                if (j + 1 == events.size() || events[j + 1].kind != player_impulse ||
                    target.dimension != level || events[j + 1].dimension != level)
                    throw std::logic_error("incomplete blast impulse");
                if (creeper || crystal || ball || cart || wind) {
                    auto key = events[j - 1].key;
                    ++key.seq;
                    if (target.key != key || target.pos != e.pos || events[j + 1].pos != e.pos)
                        throw std::logic_error("inconsistent blast recipient");
                    ++key.seq;
                    if (events[j + 1].key != key)
                        throw std::logic_error("inconsistent blast impulse");
                }
                const auto who = online_.find({target.a, target.b});
                if (who != online_.end()) pushes.emplace(who->second, unpack(events[j + 1]));
            }
            if (!pushes.empty()) {
                std::erase_if(audience, [&](ConnId id) {
                    const auto hit = pushes.find(id);
                    if (hit == pushes.end()) return false;
                    out.send(id, wind ? wire_.wind_burst(origin, hit->second, breeze, enchanted) :
                                 wire_.explosion(origin, hit->second, large));
                    return true;
                });
            }
            send(audience, wind ? wire_.wind_burst(origin, {}, breeze, enchanted) : wire_.explosion(origin, {}, large));
            if (crystal) {
                view_.finish_crystal();
                if (crystal_feedback) {
                    const auto& hit = events[*crystal_feedback];
                    if (hit.key.root != e.key.root || hit.dimension != level || hit.a != events[i - 1].a)
                        throw std::logic_error("mismatched crystal strike");
                    strike_sound(*crystal_feedback);
                    crystal_feedback.reset();
                }
            }
            break;
        }
        case arrow_faded:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
                view_.fade_shot({level, {e.a}}, out, animal_frames);
            break;
        case creature_drown:
            if (current_projection) {
                if (e.key.phase != Phase::entities || !e.a || e.key.root != e.a || e.b || e.c)
                    throw std::logic_error("invalid drowning pulse");
                if (bundle_.protocol == 772) view_.animal_event({level, {e.a}}, out, animal_frames, 67);
            }
            break;
        case animal_arrow_sound:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                const bool ward = i && (events[i - 1].kind == warden_attack || events[i - 1].kind == warden_sonic) &&
                                  i + 1 < events.size() && events[i + 1].kind == mob_melee_source;
                const bool core = i && e.key.phase == Phase::block_entities && events[i - 1].kind == conduit_sound;
                animal_arrow_feedback(engine, std::span{events}.subspan(i - (ward || core ? 1 : 0)), shooter, out, animal_frames);
                // The burn sound also follows a stronger contact during
                // protection, when there is no second hurt sound.
                const bool lava = events[i + 1].kind == animal_lava_hurt;
                if (e.c & 256U) {
                    fatal_impact = EntityView::Target{level, {e.a}};
                    fatal_root = e.key.root;
                    fatal_hostile = (e.c & 255U) == 0;
                    if (lava) fatal_lava = &e;
                } else if (lava) lava_sound(e);
            }
            break;
        case fish_released:
            if (i < 3 || !fish_release_appearance(std::span{events}.subspan(i - 3, 4)))
                throw std::logic_error("missing fish birth");
            if (e.key.phase == Phase::block_ticks) break;
            if (hand && hand->cooldown && hand->cooldown->trigger == ItemCooldown::Trigger::direct) {
                if (players_.at(hand->id).key() != PlayerKey{e.a, e.b}) throw std::logic_error("foreign fish cooldown");
                start_cooldown(hand->id, hand->cooldown);
            }
            break;
        case creeper_igniter: {
            if (!current_projection || (prefix_ && i < prefix_->records)) break;
            if (i + 1 == events.size() || !creeper_event::ignition(e, events[i + 1]))
                throw std::logic_error("unpaired creeper igniter");
            creeper_ignition({{e.b, e.c}, events[i + 1]}, out, animal_frames);
            break;
        }
        case creeper_fuse:
            if (!current_projection || (prefix_ && i < prefix_->records)) break;
            if (e.key.phase != Phase::commands) creeper_ignition({{}, e}, out, animal_frames);
            else if (!i || !creeper_event::ignition(events[i - 1], e))
                throw std::logic_error("missing creeper igniter");
            break;
        case axolotl_captured: case tadpole_captured: case fish_captured:
            if (current_projection && (!prefix_ || i >= prefix_->records)) fish_capture(e, out);
            break;
        case pufferfish_puff:
        case fish_flop: {
            if (!current_projection) break;
            using Sound = server::Wire::FishSound;
            if (e.key.phase != Phase::entities || !e.a || e.key.root != e.a)
                throw std::logic_error("invalid fish activity");
            auto fish = engine.entity(level, {e.a});
            if (!fish) fish = engine.appearance(level, {e.a});
            // A later action may already have removed the source.
            if (!fish) break;
            if (!fish->fish_family() || fish->fish().silent)
                throw std::logic_error("invalid fish sound source");
            const auto species = gameplay::fish_species(fish->kind);
            if (e.kind == pufferfish_puff) {
                if (species != FishSpecies::pufferfish || !pufferfish_sound::valid(e.b, e.c))
                    throw std::logic_error("invalid pufferfish size change");
                const bool inflated = std::uint32_t(e.c) > e.b;
                emit_fish_sound(species, inflated ? Sound::inflate : Sound::deflate, fish->position, level, out,
                                pufferfish_sound::pitch(e.c));
            } else {
                const auto part = [](std::uint64_t q) { return std::bit_cast<std::int32_t>(std::uint32_t(q)) / 8.; };
                const auto pitch = std::bit_cast<float>(std::uint32_t(e.c));
                if (!(pitch >= .8f && pitch <= 1.2f)) throw std::logic_error("invalid fish flop pitch");
                emit_fish_sound(species, Sound::flop, {part(e.b >> 32), part(e.c >> 32), part(e.b)}, level, out, pitch);
            }
            break;
        }
        case mob_melee_source: {
            if (!current_projection) break;
            const auto* ward = i >= 2 && (events[i - 2].kind == warden_attack || events[i - 2].kind == warden_sonic)
                ? &events[i - 2] : nullptr;
            if (!i || i + 1 == events.size() || !mob_melee_group(events[i - 1], e, events[i + 1], ward))
                throw std::logic_error("unpaired mob attack");
            if (!ward) attack_sound(e);
            break;
        }
        case wololo:
            if (current_projection && (e.key.phase != Phase::entities || !e.key.root || !e.a ||
                e.a == e.key.root || e.b != 14 || e.c != 11)) throw std::logic_error("invalid wool spell");
            break;
        case raid_conversion: case raid_open: case raid_horn: case raid_hero:
        case raid_victory: case raid_loss: case raid_stop: {
            if (!current_projection) break;
            if (e.key.phase != Phase::chunks || e.key.root != 6 || level == DimensionId::the_nether)
                throw std::logic_error("invalid raid phase");
            if (e.kind != raid_horn) break;
            if (!e.a || !e.b || e.b > 8 || !e.c) throw std::logic_error("invalid raid horn");
            protocol::Writer holder;
            holder.varint(sound_cue("event.raid.horn").holder(bundle_.protocol));
            const auto seed = static_cast<std::int64_t>(sound_seed_++);
            const auto* raids = engine.raids();
            const gameplay::Raid* group{};
            if (raids) {
                const auto& events = raids->levels[level == DimensionId::the_end].events;
                const auto found = std::ranges::find(events, e.a, &gameplay::Raid::id);
                if (found != events.end()) group = &*found;
            }
            for (const auto& [id, client] : clients_) {
                const auto& p = players_.at(id);
                if (p.dimension != level || client.awaiting_resume) continue;
                auto at = p.position;
                const double dx = e.pos.x - at.x, dz = e.pos.z - at.z;
                const auto d = std::hypot(dx, dz);
                if (d > 64. && (!group || std::hypot(group->center.x - at.x, group->center.y - at.y,
                                                     group->center.z - at.z) >= 96.)) continue;
                if (d > 0.) { at.x += 13.*dx/d; at.z += 13.*dz/d; }
                out.send(id, wire_.consume_sound(holder.bytes(), at, 64.f, 1.f, seed,
                                                server::Wire::SoundCategory::neutral));
            }
            break;
        }
        case phantom_swoop: case phantom_bite: case cat_hiss: {
            if (!current_projection) break;
            const bool hiss = e.kind == cat_hiss;
            if (e.key.phase != Phase::entities || !e.a || !e.key.root || (hiss ? e.key.root == e.a : e.key.root != e.a) ||
                e.b || e.c) throw std::logic_error("invalid phantom flight cue");
            const Vec3 at{e.pos.x + .5, double(e.pos.y), e.pos.z + .5};
            if (e.kind == phantom_bite) {
                send(nearby(at, 64, level), wire_.level_event(1039, wire_pos(e.pos), 0));
                break;
            }
            protocol::Writer holder;
            holder.varint(hiss ? (bundle_.protocol == 769 ? 257 : 259) : (bundle_.protocol == 769 ? 1098 : 1138));
            const auto volume = hiss ? 1.f : 10.f;
            send(nearby(at, 16 * volume, level), wire_.consume_sound(holder.bytes(), at, volume, 1.f,
                 static_cast<std::int64_t>(sound_seed_++), hiss ? server::Wire::SoundCategory::neutral :
                                                                 server::Wire::SoundCategory::hostile));
            break;
        }
        case axolotl_attack: case frog_tongue: case frog_swallow: case tadpole_flop:
        case dolphin_jump: case squid_squirt: case glow_squid_squirt: {
            if (!current_projection) break;
            if (e.key.phase != Phase::entities || !e.a || e.c || (e.kind == frog_tongue) != bool(e.b))
                throw std::logic_error("invalid aquatic creature cue");
            int id{};
            if (e.kind == axolotl_attack) id = (bundle_.protocol == 769 ? 89 : 89);
            if (e.kind == frog_tongue) id = (bundle_.protocol == 769 ? 591 : 604);
            if (e.kind == frog_swallow) id = (bundle_.protocol == 769 ? 586 : 599);
            if (e.kind == tadpole_flop) id = (bundle_.protocol == 769 ? 1419 : 1460);
            if (e.kind == dolphin_jump) id = (bundle_.protocol == 769 ? 439 : 442);
            if (e.kind == squid_squirt) id = (bundle_.protocol == 769 ? 1401 : 1442);
            if (e.kind == glow_squid_squirt) id = (bundle_.protocol == 769 ? 634 : 651);
            const Vec3 at{e.pos.x + .5, double(e.pos.y), e.pos.z + .5};
            const auto listeners = nearby(at, 16, e.dimension);
            if (!listeners.empty()) {
                protocol::Writer holder;
                holder.varint(id);
                out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
                    static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::neutral)));
            }
            break;
        }
        case panda_sneeze: case panda_prepare: case panda_chew: case panda_unhappy:
        case bear_warn: case rabbit_hop: case rabbit_nibble:
        case fox_chew: case fox_spit: case fox_pick: case fox_dive: {
            if (!current_projection) break;
            if (!e.a || e.c || (e.b && e.kind != rabbit_hop)) throw std::logic_error("invalid wildlife cue");
            if (e.kind == fox_dive || e.kind == rabbit_nibble) break;
            if (e.kind == fox_chew) view_.animal_event({level,{e.a}},out,animal_frames,45);
            if (e.kind == rabbit_hop) view_.animal_event({level,{e.a}},out,animal_frames,1);
            if (e.b) break;
            const Vec3 at{e.pos.x + .5, e.pos.y + .5, e.pos.z + .5};
            const auto listeners = nearby(at,16,e.dimension);
            if (listeners.empty()) break;
            protocol::Writer holder;
            switch (e.kind) {
            case panda_sneeze: holder.varint((bundle_.protocol == 769 ? 1041 : 1081)); break;
            case panda_prepare: holder.varint((bundle_.protocol == 769 ? 1040 : 1080)); break;
            case panda_chew: holder.varint((bundle_.protocol == 769 ? 1044 : 1084)); break;
            case panda_unhappy: holder.varint((bundle_.protocol == 769 ? 1046 : 1086)); break;
            case fox_chew: holder.varint((bundle_.protocol == 769 ? 556 : 569)); break;
            case fox_spit: holder.varint((bundle_.protocol == 769 ? 561 : 574)); break;
            case fox_pick: holder.varint((bundle_.protocol == 769 ? 1417 : 1458)); break;
            case bear_warn: holder.varint((bundle_.protocol == 769 ? 1152 : 1192)); break;
            case rabbit_hop: holder.varint((bundle_.protocol == 769 ? 1178 : 1217)); break;
            default: throw std::logic_error("unknown wildlife cue");
            }
            out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
                static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::neutral)));
            break;
        }
        case heart_call: case heart_hit: case heart_idle: case resin_grow: {
            if (!current_projection) break;
            if (e.c || (e.kind == heart_hit ? e.b >= 100 || !e.a : e.b != 0))
                throw std::logic_error("invalid heart event");
            const Vec3 at{e.pos.x+.5,e.pos.y+.5,e.pos.z+.5};
            const auto cue = [&](Vec3 where, int sound, float volume, bool block) {
                const auto listeners = nearby(where,16,e.dimension);
                if (listeners.empty()) return;
                protocol::Writer holder;
                holder.varint(sound);
                out.send(listeners,out.share(wire_.consume_sound(holder.bytes(),where,volume,1.f,
                    static_cast<std::int64_t>(sound_seed_++),block ? server::Wire::SoundCategory::block : server::Wire::SoundCategory::hostile)));
            };
            if (e.kind == resin_grow) {
                cue(at,(bundle_.protocol == 769 ? 1331 : 1372),1.f,true);
                break;
            }
            if (e.kind == heart_idle) {
                cue(at,(bundle_.protocol == 769 ? 392 : 394),1.f,true);
                break;
            }
            auto actor = engine.entity(level,{e.a});
            if (!actor) actor = engine.appearance(level,{e.a});
            if (e.kind == heart_call) {
                cue(at,(bundle_.protocol == 769 ? 393 : 395),1.f,true);
                if (actor) cue(actor->position,(bundle_.protocol == 769 ? 383 : 385),1.f,false);
                break;
            }
            if (!actor || actor->kind != EntityKind::creaking) break;
            const Vec3 foot = actor->position;
            if (!e.b || e.b >= 50) {
                const auto listeners = nearby(at,512,e.dimension);
                if (!listeners.empty()) {
                    gameplay::LevelRandom random(static_cast<std::int64_t>(sound_seed_++));
                    for (int j = 0; j < (e.b ? 2 : 20); ++j) {
                        const bool outwards = e.b && j == 0;
                        const Vec3 from{foot.x+.9*(random.next_float()-.5),foot.y+2.7*random.next_float(),
                                        foot.z+.9*(random.next_float()-.5)};
                        const Vec3 to{e.pos.x+double(random.next_float()),e.pos.y+double(random.next_float()),
                                      e.pos.z+double(random.next_float())};
                        send(listeners,wire_.resin_trail(outwards ? to : from,outwards ? from : to,
                                                         outwards,10+random.next_int(40)));
                    }
                }
            }
            if (!(e.b % 10)) {
                const double weight = e.b ? e.b*.01 : 1.;
                const auto blend = [&](double a,double b) { return std::floor(b+(a-b)*weight)+.5; };
                cue({blend(foot.x,at.x),blend(foot.y,at.y),blend(foot.z,at.z)},(bundle_.protocol == 769 ? 389 : 391),float(.5+.5*weight),true);
            }
            break;
        }
        case soul_step: {
            if (!current_projection) break;
            const auto low = [](std::uint64_t pair) { return std::bit_cast<float>(static_cast<std::uint32_t>(pair)); };
            const auto high = [](std::uint64_t pair) { return std::bit_cast<float>(static_cast<std::uint32_t>(pair >> 32)); };
            const Vec3 at{double(e.pos.x)+low(e.a), double(e.pos.y)+low(e.c)+.1f, double(e.pos.z)+high(e.a)};
            const Vec3 delta{low(e.b), .1f, high(e.b)};
            const auto pitch = std::abs(high(e.c));
            if (!std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z) ||
                !std::isfinite(delta.x) || !std::isfinite(delta.z) ||
                !(pitch == 0 || (pitch >= .6f && pitch <= 1.f)))
                throw std::logic_error("invalid Soul Speed effect");
            send(nearby(at, 32, level), wire_.simple_particle("minecraft:soul", at, delta, 1.f, 0, false));
            if (pitch > 0) {
                protocol::Writer holder;
                holder.varint(bundle_.protocol == 769 ? 1323 : 1364);
                const auto source = std::signbit(high(e.c)) ? server::Wire::SoundCategory::player :
                                                            server::Wire::SoundCategory::neutral;
                const auto audience = nearby(at, 16, level);
                if (!audience.empty()) out.send(audience, out.share(wire_.consume_sound(holder.bytes(), at, .6f, pitch,
                    static_cast<std::int64_t>(sound_seed_++), source)));
            }
            break;
        }
        case eye_launch: case eye_burst: case eye_return: {
            if (!current_projection) break;
            const bool launch = e.kind == eye_launch;
            const auto pitch = launch ? std::bit_cast<float>(static_cast<std::uint32_t>(e.b)) : 1.f;
            const auto axis = [&](int coord, unsigned shift) {
                const auto offset = (e.c >> shift) & 15;
                if (offset > 8) throw std::logic_error("invalid eye sound offset");
                return coord + double(offset) / 8.;
            };
            if (!e.a || (e.c >> 12) || (!launch && e.b > 1) || !(pitch > 0 && pitch <= 1))
                throw std::logic_error("invalid eye cue");
            const Vec3 at{axis(e.pos.x,0),axis(e.pos.y,4),axis(e.pos.z,8)};
            if (launch || !e.b) {
                const auto listeners = nearby(at,16,level);
                if (!listeners.empty()) {
                    protocol::Writer holder;
                    holder.varint(launch ? (bundle_.protocol == 769 ? 498 : 510) : (bundle_.protocol == 769 ? 497 : 509));
                    out.send(listeners,out.share(wire_.consume_sound(holder.bytes(),at,1.f,pitch,
                        static_cast<std::int64_t>(sound_seed_++),server::Wire::SoundCategory::neutral)));
                }
            }
            if (e.kind == eye_burst) send(nearby(at,64,level),wire_.level_event(2003,wire_pos(e.pos),0));
            break;
        }
        case creaking_active: case creaking_rest: case creaking_watch: case creaking_release:
        case creaking_recoil: case creaking_crumble: case creaking_fell: case creaking_swing: {
            if (!current_projection) break;
            const bool swing = e.kind == creaking_swing;
            const bool hit = e.kind == creaking_recoil && e.c;
            if (!e.a || (!swing && (e.b > 1 || (e.c && !hit) || e.c > 6)) ||
                (hit && (!i || events[i - 1].kind != player_attack || events[i - 1].key.root != e.key.root)))
                throw std::logic_error("invalid creaking event");
            using Blow = server::Wire::PlayerSound;
            const auto cue = [&](Blow sound) {
                const auto it = online_.find({events[i - 1].a, events[i - 1].b});
                if (it == online_.end() || players_.at(it->second).dimension != level) return;
                const auto& at = players_.at(it->second).position;
                send(nearby(at, 16, level), wire_.player_sound(sound, at, 1, 1, static_cast<std::int64_t>(sound_seed_++)));
            };
            const auto struck = [&] {
                constexpr Blow sounds[]{Blow::attack_nodamage, Blow::attack_weak, Blow::attack_strong,
                                        Blow::attack_sweep, Blow::attack_crit, Blow::attack_strong};
                cue(sounds[e.c - 1]);
                release_swings(events[i - 1]);
            };
            if (e.kind == creaking_recoil && e.c == 6) cue(Blow::attack_knockback);
            if (hit && e.c == 1) {
                struck();
                break;
            }
            if (swing) {
                view_.animal_event({level,{e.a}},out,animal_frames,4);
                if (avatars() && bundle_.rules->id == portal_rules)
                    direct_hit(engine,std::span{events}.subspan(i),shooter,out);
            }
            if (e.kind == creaking_recoil) view_.animal_event({level,{e.a}},out,animal_frames,66);
            if (e.kind == creaking_crumble) view_.animal_event({level,{e.a}},out,animal_frames,3);
            if (e.kind == creaking_fell) {
                const auto actor = engine.entity(level,{e.a});
                const auto foot = actor ? actor->position : Vec3{e.pos.x+.5,double(e.pos.y),e.pos.z+.5};
                const auto observers = nearby(foot,32,level);
                if (!observers.empty()) {
                    send(observers,wire_.pale_fragments(foot,false));
                    send(observers,wire_.pale_fragments(foot,true));
                }
            }
            if (!swing && e.b) {
                if (hit) struck();
                break;
            }
            const Vec3 at{e.pos.x+.5,e.pos.y+.5,e.pos.z+.5};
            const auto listeners = nearby(at,16,e.dimension);
            if (listeners.empty()) {
                if (hit) struck();
                break;
            }
            protocol::Writer holder;
            switch (e.kind) {
            case creaking_active: holder.varint((bundle_.protocol == 769 ? 376 : 378)); break;
            case creaking_rest: holder.varint((bundle_.protocol == 769 ? 377 : 379)); break;
            case creaking_watch: holder.varint((bundle_.protocol == 769 ? 381 : 383)); break;
            case creaking_release: holder.varint((bundle_.protocol == 769 ? 382 : 384)); break;
            case creaking_recoil: holder.varint((bundle_.protocol == 769 ? 384 : 386)); break;
            case creaking_crumble: holder.varint((bundle_.protocol == 769 ? 385 : 387)); break;
            case creaking_fell: holder.varint((bundle_.protocol == 769 ? 379 : 381)); break;
            case creaking_swing: holder.varint((bundle_.protocol == 769 ? 378 : 380)); break;
            default: throw std::logic_error("invalid creaking cue");
            }
            out.send(listeners,out.share(wire_.consume_sound(holder.bytes(),at,1.f,1.f,
                static_cast<std::int64_t>(sound_seed_++),server::Wire::SoundCategory::hostile)));
            if (hit) struck();
            break;
        }
        case sniffer_search: case sniffer_dig:
            // Looped locomotion and digging sounds follow state metadata on the client.
            break;
        case sniffer_scent: case sniffer_sniff: case sniffer_rise: case sniffer_drop: case sniffer_happy: {
            if (!current_projection) break;
            if (!e.a || e.b || e.c) throw std::logic_error("invalid sniffer cue");
            const Vec3 at{e.pos.x+.5,e.pos.y+.5,e.pos.z+.5};
            const auto listeners = nearby(at,16,e.dimension);
            if (listeners.empty()) break;
            protocol::Writer holder;
            switch (e.kind) {
            case sniffer_scent: holder.varint((bundle_.protocol == 769 ? 1364 : 1405)); break;
            case sniffer_sniff: holder.varint((bundle_.protocol == 769 ? 1365 : 1406)); break;
            case sniffer_rise: holder.varint((bundle_.protocol == 769 ? 1368 : 1409)); break;
            case sniffer_drop: holder.varint((bundle_.protocol == 769 ? 1363 : 1404)); break;
            case sniffer_happy: holder.varint((bundle_.protocol == 769 ? 1369 : 1410)); break;
            default: throw std::logic_error("unknown sniffer cue");
            }
            out.send(listeners,out.share(wire_.consume_sound(holder.bytes(),at,1.f,1.f,
                static_cast<std::int64_t>(sound_seed_++),server::Wire::SoundCategory::neutral)));
            break;
        }
        case interact_hit: case interact_use: {
            if (!current_projection) break;
            const PlayerKey who{e.b,e.c};
            if (!e.a || who == PlayerKey{}) throw std::logic_error("invalid interaction contact");
            if (e.kind == interact_use) break;
            for (const auto& [viewer,player] : players_) {
                if (player.dimension != e.dimension || player.key() != who) continue;
                const auto listeners = nearby(player.position,16,e.dimension);
                if (listeners.empty()) break;
                protocol::Writer holder;
                holder.varint((bundle_.protocol == 769 ? 1128 : 1168));
                out.send(listeners,out.share(wire_.consume_sound(holder.bytes(),player.position,1.f,1.f,
                    static_cast<std::int64_t>(sound_seed_++),server::Wire::SoundCategory::player)));
                break;
            }
            break;
        }
        case frame_place: case frame_add: case frame_rotate: case frame_empty: case frame_break:
        case painting_place: case painting_break: {
            if (!current_projection) break;
            const bool art = e.kind == painting_place || e.kind == painting_break;
            WallObject wall;
            wall.cell = e.pos;
            wall.face = static_cast<Direction>(e.c & 7);
            wall.variant = static_cast<std::uint8_t>(e.c >> 3);
            wall.rotation = static_cast<std::uint8_t>(e.c >> 16); // the size of a pack's painting
            if (!e.a || e.b > (art ? 0u : 1u) || e.c >> (art ? 24 : 3) || !wall.valid(art))
                throw std::logic_error("invalid wall sound");
            const auto at = wall.center(art);
            const auto listeners = nearby(at,16,e.dimension);
            if (listeners.empty()) break;
            protocol::Writer holder;
            switch (e.kind) {
            case frame_place: holder.varint(e.b ? (bundle_.protocol == 769 ? 628 : 645) : (bundle_.protocol == 769 ? 783 : 814)); break;
            case frame_add: holder.varint(e.b ? (bundle_.protocol == 769 ? 626 : 643) : (bundle_.protocol == 769 ? 781 : 812)); break;
            case frame_rotate: holder.varint(e.b ? (bundle_.protocol == 769 ? 630 : 647) : (bundle_.protocol == 769 ? 785 : 816)); break;
            case frame_empty: holder.varint(e.b ? (bundle_.protocol == 769 ? 629 : 646) : (bundle_.protocol == 769 ? 784 : 815)); break;
            case frame_break: holder.varint(e.b ? (bundle_.protocol == 769 ? 627 : 644) : (bundle_.protocol == 769 ? 782 : 813)); break;

            case painting_place: holder.varint((bundle_.protocol == 769 ? 1038 : 1078)); break;
            case painting_break: holder.varint((bundle_.protocol == 769 ? 1037 : 1077)); break;
            default: throw std::logic_error("unknown wall cue");
            }
            out.send(listeners,out.share(wire_.consume_sound(holder.bytes(),at,1.f,1.f,
                static_cast<std::int64_t>(sound_seed_++),server::Wire::SoundCategory::neutral)));
            break;
        }
        case trader_drink: case trader_milk: case trader_hide: case trader_reveal: {
            if (!current_projection) break;
            if (!e.a || e.b || e.c) throw std::logic_error("invalid trader cue");
            const Vec3 at{e.pos.x+.5,e.pos.y+.5,e.pos.z+.5};
            const auto listeners = nearby(at,16,e.dimension);
            if (listeners.empty()) break;
            protocol::Writer holder;
            switch (e.kind) {
            case trader_hide: holder.varint((bundle_.protocol == 769 ? 1527 : 1568)); break;
            case trader_reveal: holder.varint((bundle_.protocol == 769 ? 1532 : 1573)); break;
            case trader_milk: holder.varint((bundle_.protocol == 769 ? 1528 : 1569)); break;
            case trader_drink: holder.varint((bundle_.protocol == 769 ? 1529 : 1570)); break;
            default: throw std::logic_error("unknown trader cue");
            }
            out.send(listeners,out.share(wire_.consume_sound(holder.bytes(),at,1.f,1.f,
                static_cast<std::int64_t>(sound_seed_++),server::Wire::SoundCategory::neutral)));
            break;
        }
        case goat_lower: case goat_lift:
            if (!current_projection) break;
            if (!e.a || e.b || e.c) throw std::logic_error("invalid ram posture");
            view_.animal_event({level, {e.a}}, out, animal_frames, e.kind == goat_lower ? 58 : 59);
            break;
        case goat_horn: case goat_prepare: case goat_impact: case goat_jump: {
            if (!current_projection) break;
            if (!e.a || e.b > 1 || e.c) throw std::logic_error("invalid goat cue");
            const Vec3 at{e.pos.x + .5, e.pos.y + .5, e.pos.z + .5};
            const auto listeners = nearby(at, 16, e.dimension);
            if (listeners.empty()) break;
            const auto id = e.kind == goat_horn ? (bundle_.protocol == 769 ? 643 : 660) :
                            e.kind == goat_prepare ? (e.b ? (bundle_.protocol == 769 ? 650 : 667) : (bundle_.protocol == 769 ? 641 : 658)) :
                            e.kind == goat_impact ? (e.b ? (bundle_.protocol == 769 ? 651 : 668) : (bundle_.protocol == 769 ? 642 : 659)) :
                            (e.b ? (bundle_.protocol == 769 ? 648 : 665) : (bundle_.protocol == 769 ? 639 : 656));
            protocol::Writer holder;
            holder.varint(id);
            out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
                static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::neutral)));
            break;
        }
        case armadillo_roll: case armadillo_land: case armadillo_peek:
        case armadillo_open: case armadillo_idle: {
            if (!current_projection) break;
            if (!e.a || e.b || e.c) throw std::logic_error("invalid armadillo transition");
            const Vec3 at{e.pos.x + .5, e.pos.y + .5, e.pos.z + .5};
            const auto listeners = nearby(at, 16, e.dimension);
            if (listeners.empty()) break;
            protocol::Writer holder;
            const auto id = e.kind == armadillo_roll ? (bundle_.protocol == 769 ? 61 : 61) :
                            e.kind == armadillo_land ? (bundle_.protocol == 769 ? 62 : 62) :
                            e.kind == armadillo_peek ? (bundle_.protocol == 769 ? 65 : 65) :
                            e.kind == armadillo_open ? (bundle_.protocol == 769 ? 66 : 66) :
                            (bundle_.protocol == 769 ? 64 : 64);
            holder.varint(id);
            out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
                static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::neutral)));
            break;
        }
        case hive_enter: case hive_exit: {
            if (!current_projection) break;
            if (!e.a || e.b > 1 || e.c > 1 || (e.kind == hive_enter && (e.b || e.c)))
                throw std::logic_error("invalid hive event");
            const Vec3 at{e.pos.x + .5, e.pos.y + .5, e.pos.z + .5};
            const auto listeners = nearby(at, 16, e.dimension);
            if (!listeners.empty()) {
                protocol::Writer holder;
                holder.varint(e.kind == hive_enter ? (bundle_.protocol == 769 ? 152 : 152) : (bundle_.protocol == 769 ? 153 : 153));
                out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
                    static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::block)));
            }
            break;
        }
        case bee_sting: case bee_grow: case bee_pollinate: {
            if (!current_projection) break;
            if (!e.a || e.c || e.b) throw std::logic_error("invalid bee response");
            const Vec3 at{e.pos.x + .5, e.pos.y + .5, e.pos.z + .5};
            if (e.kind == bee_grow) {
                send(nearby(at, 64, level), wire_.level_event(2005, wire_pos(e.pos), 0));
                break;
            }
            const auto listeners = nearby(at, 16, e.dimension);
            if (!listeners.empty()) {
                protocol::Writer holder;
                holder.varint(e.kind == bee_sting ? (bundle_.protocol == 769 ? 149 : 149) : (bundle_.protocol == 769 ? 150 : 150));
                out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
                    static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::neutral)));
            }
            break;
        }
        case bat_takeoff: case parrot_call: case parrot_imitate: {
            if (!current_projection) break;
            if (e.c || (e.kind == parrot_imitate) != bool(e.b) || (e.kind == bat_takeoff && !e.a))
                throw std::logic_error("invalid flying creature cue");
            int id = e.kind == bat_takeoff ? (bundle_.protocol == 769 ? 140 : 140) : (bundle_.protocol == 769 ? 1051 : 1091);
            if (e.kind == parrot_imitate) {
                if (e.b > UINT8_MAX) throw std::logic_error("invalid parrot voice");
                switch (static_cast<gameplay::EntityKind>(e.b)) {
                case gameplay::EntityKind::blaze: id = (bundle_.protocol == 769 ? 1056 : 1096); break;
                case gameplay::EntityKind::bogged: id = (bundle_.protocol == 769 ? 1057 : 1097); break;
                case gameplay::EntityKind::breeze: id = (bundle_.protocol == 769 ? 1058 : 1098); break;
                case gameplay::EntityKind::creeper: id = (bundle_.protocol == 769 ? 1060 : 1100); break;
                case gameplay::EntityKind::drowned: id = (bundle_.protocol == 769 ? 1061 : 1101); break;
                case gameplay::EntityKind::elder_guardian: id = (bundle_.protocol == 769 ? 1062 : 1102); break;
                case gameplay::EntityKind::ender_dragon: id = (bundle_.protocol == 769 ? 1063 : 1103); break;
                case gameplay::EntityKind::endermite: id = (bundle_.protocol == 769 ? 1064 : 1104); break;
                case gameplay::EntityKind::evoker: id = (bundle_.protocol == 769 ? 1065 : 1105); break;
                case gameplay::EntityKind::ghast: id = (bundle_.protocol == 769 ? 1066 : 1106); break;
                case gameplay::EntityKind::guardian: id = (bundle_.protocol == 769 ? 1067 : 1107); break;
                case gameplay::EntityKind::hoglin: id = (bundle_.protocol == 769 ? 1068 : 1108); break;
                case gameplay::EntityKind::husk: id = (bundle_.protocol == 769 ? 1069 : 1109); break;
                case gameplay::EntityKind::illusioner: id = (bundle_.protocol == 769 ? 1070 : 1110); break;
                case gameplay::EntityKind::magma_cube: id = (bundle_.protocol == 769 ? 1071 : 1111); break;
                case gameplay::EntityKind::phantom: id = (bundle_.protocol == 769 ? 1072 : 1112); break;
                case gameplay::EntityKind::piglin: id = (bundle_.protocol == 769 ? 1073 : 1113); break;
                case gameplay::EntityKind::piglin_brute: id = (bundle_.protocol == 769 ? 1074 : 1114); break;
                case gameplay::EntityKind::pillager: id = (bundle_.protocol == 769 ? 1075 : 1115); break;
                case gameplay::EntityKind::ravager: id = (bundle_.protocol == 769 ? 1076 : 1116); break;
                case gameplay::EntityKind::shulker: id = (bundle_.protocol == 769 ? 1077 : 1117); break;
                case gameplay::EntityKind::silverfish: id = (bundle_.protocol == 769 ? 1078 : 1118); break;
                case gameplay::EntityKind::skeleton: id = (bundle_.protocol == 769 ? 1079 : 1119); break;
                case gameplay::EntityKind::slime: id = (bundle_.protocol == 769 ? 1080 : 1120); break;
                case gameplay::EntityKind::spider: id = (bundle_.protocol == 769 ? 1081 : 1121); break;
                case gameplay::EntityKind::stray: id = (bundle_.protocol == 769 ? 1082 : 1122); break;
                case gameplay::EntityKind::vex: id = (bundle_.protocol == 769 ? 1083 : 1123); break;
                case gameplay::EntityKind::vindicator: id = (bundle_.protocol == 769 ? 1084 : 1124); break;
                case gameplay::EntityKind::warden: id = (bundle_.protocol == 769 ? 1085 : 1125); break;
                case gameplay::EntityKind::witch: id = (bundle_.protocol == 769 ? 1086 : 1126); break;
                case gameplay::EntityKind::wither: id = (bundle_.protocol == 769 ? 1087 : 1127); break;
                case gameplay::EntityKind::wither_skeleton: id = (bundle_.protocol == 769 ? 1088 : 1128); break;
                case gameplay::EntityKind::zoglin: id = (bundle_.protocol == 769 ? 1089 : 1129); break;
                case gameplay::EntityKind::zombie: id = (bundle_.protocol == 769 ? 1090 : 1130); break;
                case gameplay::EntityKind::zombie_villager: id = (bundle_.protocol == 769 ? 1091 : 1131); break;
                default: throw std::logic_error("unknown parrot voice");
                }
            }
            const Vec3 at{e.pos.x + .5, double(e.pos.y), e.pos.z + .5};
            const auto listeners = nearby(at, 16, e.dimension);
            if (!listeners.empty()) {
                protocol::Writer holder;
                holder.varint(id);
                out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), at,
                    e.kind == bat_takeoff ? .05f : e.kind == parrot_imitate ? .7f : 1.f,
                    e.kind == bat_takeoff ? .8f : 1.f, static_cast<std::int64_t>(sound_seed_++),
                    e.kind == bat_takeoff ? server::Wire::SoundCategory::ambient : server::Wire::SoundCategory::neutral)));
            }
            break;
        }
        case mob_voice: {
            if (!current_projection) break;
            const auto cue = contracts::mob_voice::decode(e.pos, e.b, e.c);
            const auto holder = cue ? voice_holder(bundle_.protocol, *cue) : 0;
            if (!holder || !e.a || e.key.phase != Phase::entities)
                throw std::logic_error("invalid creature voice");
            const auto& sound = contracts::mob_voice::sounds[std::to_underlying(cue->voice)];
            const Vec3 at{cue->x8 / 8., cue->y8 / 8., cue->z8 / 8.};
            // Louder sounds carry sixteen blocks further for each unit.
            const auto listeners = nearby(at, 16 * std::max(1.f, sound.volume), e.dimension);
            if (!listeners.empty())
                out.send(listeners, out.share(wire_.consume_sound(protocol::Writer{}.varint(holder).bytes(), at,
                    sound.volume, cue->pitch, static_cast<std::int64_t>(sound_seed_++),
                    sound.hostile ? server::Wire::SoundCategory::hostile : server::Wire::SoundCategory::neutral)));
            break;
        }
        case door_crack:
            if (!current_projection) break;
            if (!e.a || e.b > 11 || e.c) throw std::logic_error("invalid door crack");
            // As far as the cracks of a player's block: from its corner.
            for (const auto viewer : nearby({double(pos.x), double(pos.y), double(pos.z)}, 32, level))
                if (const auto number = view_.network_id(viewer, {level, {e.a}}))
                    out.send(viewer, wire_.block_destruction(*number, wire_pos(pos), static_cast<std::int32_t>(e.b) - 1));
            break;
        case wolf_shake: case wolf_stop_shaking:
            if (!current_projection) break;
            if (e.key.phase != Phase::entities || !e.a || e.b || e.c)
                throw std::logic_error("invalid shaking wolf");
            view_.animal_event({level, {e.a}}, out, animal_frames, e.kind == wolf_shake ? 8 : 56);
            break;
        case guardian_charge: case guardian_flop: {
            if (!current_projection) break;
            if (e.key.phase != Phase::entities || e.key.root != e.a || !e.a || e.c ||
                e.b > (e.kind == guardian_flop ? 1u : 0u))
                throw std::logic_error("invalid guardian cue");
            if (e.kind == guardian_charge) view_.animal_event({level, {e.a}}, out, animal_frames, 21);
            else {
                const Vec3 at{e.pos.x + .5, double(e.pos.y), e.pos.z + .5};
                protocol::Writer holder;
                holder.varint(e.b ? (bundle_.protocol == 769 ? 483 : 495) : (bundle_.protocol == 769 ? 670 : 687));
                send(nearby(at, 16, level), wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
                     static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::hostile));
            }
            break;
        }
        case elder_curse: {
            if (!current_projection || !avatars()) break;
            if (e.key.phase != Phase::entities || !e.key.root || !(e.a || e.b) || e.c > 1 ||
                i + 1 >= events.size() || events[i + 1].kind != player_splash_effect ||
                events[i + 1].a != e.a || events[i + 1].b != e.b || events[i + 1].dimension != level)
                throw std::logic_error("unlinked guardian curse");
            const auto who = online_.find({e.a, e.b});
            if (who != online_.end() && players_.at(who->second).dimension == level)
                out.send(who->second, wire_.game_event(10, e.c ? 1.f : 0.f));
            break;
        }
        case spell_effect: {
            if (!current_projection) break;
            const splash_effect::level effect{e.c};
            const auto name = e.a == e.key.root ? "invisibility" : "blindness";
            if (e.key.phase != Phase::entities || !e.key.root || !e.a || e.b > 1 ||
                effect.id() != gameplay::effects::id(name) || !effect.duration() || (e.c & 0xfff00000u))
                throw std::logic_error("invalid illusioner effect");
            view_.splash_effect({level, {e.a}}, e.key.tick + e.b);
            break;
        }
        case spell_start: case spell_cast: {
            if (!current_projection) break;
            if (!e.a || e.key.phase != Phase::entities || e.key.root != e.a || e.c || !e.b || e.b > 5)
                throw std::logic_error("invalid spell sound");
            const auto sound = e.kind == spell_cast ?
                (e.b > 3 ? (bundle_.protocol == 769 ? 764 : 790) : (bundle_.protocol == 769 ? 514 : 526)) :
                e.b == 1 ? (bundle_.protocol == 769 ? 520 : 532) :
                e.b == 2 ? (bundle_.protocol == 769 ? 519 : 531) :
                e.b == 3 ? (bundle_.protocol == 769 ? 521 : 533) :
                e.b == 4 ? (bundle_.protocol == 769 ? 769 : 795) :
                (bundle_.protocol == 769 ? 768 : 794);
            protocol::Writer holder;
            holder.varint(sound);
            const contracts::Vec3 at{e.pos.x + .5, double(e.pos.y), e.pos.z + .5};
            send(nearby(at, 16, level), wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
                 static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::hostile));
            break;
        }
        case shulker_close: case shulker_open: case shulker_shoot: case shulker_teleport:
        case bullet_broken: case bullet_impact: {
            if (!current_projection) break;
            const bool broken = e.kind == bullet_broken;
            const bool missile = broken || e.kind == bullet_impact;
            const bool shoot = e.kind == shulker_shoot;
            const auto code = e.c & 255;
            const auto pitch = shoot ? std::bit_cast<float>(static_cast<std::uint32_t>(e.b)) : 1.f;
            if (!e.a || e.a == UINT64_MAX || (missile && (!contact_position::valid(e) || !code ||
                code > (broken ? 4u : 2u))) || (!missile && e.c) ||
                (shoot ? (e.b > UINT32_MAX || !(pitch >= .8f && pitch <= 1.2f)) :
                         e.b > (broken && code > 2 ? 1u : 0u)))
                throw std::logic_error("invalid shell action");
            if (broken && code > 2) {
                if (!i || events[i - 1].kind != player_attack) throw std::logic_error("unlinked bullet strike");
                strike_sound(i);
            }
            const auto at = missile ? contact_position::origin(e) :
                                      contracts::Vec3{e.pos.x + .5, double(e.pos.y), e.pos.z + .5};
            const auto particles = [&] {
                send(nearby(at, 32, level), wire_.simple_particle(broken ? "minecraft:crit" : "minecraft:explosion",
                     at, {.2f, .2f, .2f}, 0.f, broken ? 15 : 2, false));
            };
            if (e.kind == bullet_impact) particles();
            if (!missile || (code & 1)) {
                const auto sound = broken ? (bundle_.protocol == 769 ? 1270 : 1311) :
                                   missile ? (bundle_.protocol == 769 ? 1269 : 1310) :
                                   shoot ? (bundle_.protocol == 769 ? 1276 : 1317) :
                                   e.kind == shulker_close ? (bundle_.protocol == 769 ? 1271 : 1312) :
                                   e.kind == shulker_open ? (bundle_.protocol == 769 ? 1275 : 1316) : (bundle_.protocol == 769 ? 1277 : 1318);
                protocol::Writer holder;
                holder.varint(sound);
                send(nearby(at, shoot ? 32 : 16, level), wire_.consume_sound(holder.bytes(), at, shoot ? 2.f : 1.f,
                     pitch, static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::hostile));
            }
            if (broken) particles();
            break;
        }
        case ravager_stunned: case ravager_roar: case vex_charge: {
            if (!current_projection) break;
            if (!e.a || e.key.phase != Phase::entities || e.key.root != e.a || e.c ||
                (e.kind == ravager_stunned ? e.b > 1 : e.b != 0))
                throw std::logic_error("invalid raid creature action");
            if (e.kind == ravager_stunned) {
                view_.animal_event({level, {e.a}}, out, animal_frames, 39);
                if (e.b) break;
            }
            const auto sound = e.kind == ravager_stunned ? (bundle_.protocol == 769 ? 1186 : 1225) :
                               e.kind == ravager_roar ? (bundle_.protocol == 769 ? 1187 : 1226) :
                               (bundle_.protocol == 769 ? 1492 : 1533);
            protocol::Writer holder;
            holder.varint(sound);
            const contracts::Vec3 point{e.pos.x + .5, double(e.pos.y), e.pos.z + .5};
            send(nearby(point, 16, level), wire_.consume_sound(holder.bytes(), point, 1.f, 1.f,
                 static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::hostile));
            break;
        }
        case ravager_wave:
            if (current_projection && avatars()) direct_hit(engine, std::span{events}.subspan(i), shooter, out);
            break;
        case hoglin_attack: case zoglin_attack: case piglin_attack: case brute_attack:
        case vindicator_attack: case ravager_attack: case vex_attack:
        case dragon_attack:
        case blaze_attack:
        case enderman_attack:
        case iron_golem_attack:
        case silverfish_attack:
            if (!current_projection) break;
            if (!e.a || e.key.phase != Phase::entities || e.key.root != e.a)
                throw std::logic_error("invalid ground mob attack");
            if (avatars()) direct_hit(engine, std::span{events}.subspan(i), shooter, out);
            else if (e.kind != blaze_attack) {
                const bool boar = e.kind == hoglin_attack || e.kind == zoglin_attack || e.kind == ravager_attack;
                if (!boar) view_.animal_animation({level, {e.a}}, 0, out);
                if (boar || e.kind == iron_golem_attack) view_.animal_event({level, {e.a}}, out, animal_frames, 4);
            }
            if (e.kind == iron_golem_attack && (e.b || e.c)) attack_sound(e);
            break;
        case slime_sound:
            if (current_projection) slime_action(e, out);
            break;
        case slime_attack:
        case pufferfish_sting:
        case spider_attack:
        case hostile_attack:
        case endermite_attack:
        case trident_damage_source:
        case armor_thorns: case guardian_ray: case guardian_thorns: case guardian_attack: case phantom_attack: case wolf_attack: case bee_attack: case goat_attack:
        case panda_attack: case fox_attack: case bear_attack: case rabbit_attack:
        case snowball_mob_source: case skeleton_arrow_source:
        case drowned_trident_source:
        case firework_damage_source:
        case llama_spit_hit: case player_spit_hit:
        case skull_source: case player_skull_source:
        case bullet_source: case player_bullet_source:
        case skull_blast_source: case player_skull_blast_source:
        case wind_source: case player_wind_source:
        case fireball_source: case player_fireball_source:
        case fireball_blast_source: case player_fireball_blast_source:
        case dragon_cloud_source: case player_dragon_cloud_source:
        case fang_strike: case fang_hurt:
        case witch_splash_source:
        case player_splash_source:
        case player_arrow_source:
        case piercing_arrow_source:
            if (avatars() && bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
                direct_hit(engine, std::span{events}.subspan(i), shooter, out);
            break;
        case player_bow_broken: {
            if (prefix_ && i < prefix_->records) break;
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
        case gateway_link:
            // Only the newly generated return gate is a block write.
            // An existing source keeps its age and does not flash again.
            break;
        case gateway_pulse: {
            if (!current_projection) break;
            if (e.a || e.b || e.c || e.key.phase != Phase::block_events)
                throw std::logic_error("invalid end gateway pulse");
            const auto block = tables_.block_id("minecraft:end_gateway").value();
            send(nearby({double(pos.x), double(pos.y), double(pos.z)}, 64, level),
                 wire_.block_event(wire_pos(pos), 1, 0, block));
            break;
        }
        case gateway_arrival: {
            if (!current_projection) break;
            if ((!e.a && !e.b) || e.c || !within_border(pos) || pos.y < -4096 || pos.y >= 4096 ||
                e.key.phase != Phase::block_entities)
                throw std::logic_error("invalid gateway destination");
            const auto who = online_.find({e.a, e.b});
            if (who != online_.end()) arrive(who->second, level, {pos.x+.5, double(pos.y), pos.z+.5}, out);
            break;
        }
        case pearl_arrival: {
            if (!pearls) break;
            const auto key = pearl_owner(pearl, e);
            const auto at = unpack(e);
            if (landed || !within_border(at) || std::abs(at.y) > 4096. || block_of(at) != pos)
                throw std::logic_error("invalid pearl destination");
            landed = &e;
            const auto who = online_.find({key.hi, key.lo});
            if (who != online_.end()) arrive(who->second, level, at, out);
            break;
        }
        case player_strike: case player_hurt: {
            const auto landing = e.kind == player_hurt && pearls &&
                static_cast<gameplay::Harm>(e.c & 255) == gameplay::Harm::ender_pearl;
            if (landing && (!landed || !pearl_follows(*landed, e) || pearl->b != e.a || pearl->c != e.b))
                throw std::logic_error("unmatched pearl injury");
            const auto who = online_.find({e.a, e.b});
            if (who == online_.end()) break;
            auto& p = players_.at(who->second);
            if (p.dimension != level) break;
            if (landing) avatar_damage(p, unpack(*landed), e.c, pos, out);
            if (current_projection) protected_hit(p, e.key, out);
            break;
        }
        case command_wound: {
            command_wound_ = wound_of(engine, e);
            break;
        }
        case command_effect:
            if (current_projection && bundle_.rules->id == portal_rules) {
                if (!e.a || e.b > 1 || e.c) throw std::logic_error("invalid command effect");
                view_.splash_effect({level, {e.a}}, e.key.tick + e.b);
            }
            break;
        case animal_cloud_effect:
        case animal_splash_effect:
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                const splash_effect::level effect{e.c};
                if (e.key.phase != Phase::entities || !e.key.root || !e.a || e.a == e.key.root || e.b > 1 ||
                    effect.id() >= gameplay::effects::count || (e.c & 0xfff00000u))
                    throw std::logic_error("invalid delivered creature effect");
                view_.splash_effect({level, {e.a}}, e.key.tick + e.b);
            }
            break;
        case conduit_power:
        case player_darkness: {
            const splash_effect::level effect{e.c};
            const bool core = e.kind == conduit_power;
            if (current_projection && (effect.id() != gameplay::effects::id(core ? "conduit_power" : "darkness") ||
                (core && e.key.phase != Phase::block_entities) ||
                (e.c & 0xfff00000u) || (!e.a && !e.b) || !effect.duration() ||
                effect.duration() < gameplay::effects::infinite))
                throw std::logic_error(core ? "invalid conduit effect" : "invalid player darkness");
            [[fallthrough]];
        }
        case undead_affliction:
        case spider_poison:
        case pufferfish_poison:
        case player_cloud_effect:
        case player_splash_effect: {
            if (!avatars() || bundle_.rules->id != portal_rules ||
                config_.chunk_projection != ChunkProjection::current) break;
            const auto who = online_.find({e.a, e.b});
            if (who == online_.end()) break;
            const auto& p = players_.at(who->second);
            if (p.dimension != level) break;
            direct_effect(p, e, out);
            const splash_effect::level effect{e.c};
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
            const auto category = subject == Subject::player ? Category::player :
                                  subject == Subject::hostile ? Category::hostile : Category::neutral;
            quench_sound(e, splash_extinguish::origin(e), category);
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
        case firework_launch: case firework_burst:
            if (current_projection) {
                if (!e.a || e.key.phase != Phase::entities || e.key.root != e.a)
                    throw std::logic_error("misplaced firework feedback");
                if (e.kind == firework_burst) {
                    view_.burst_throw({level, {e.a}}, out, animal_frames, 17);
                } else {
                    const auto coord = [](std::uint64_t n) {
                        return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(n));
                    };
                    const auto x = coord(e.b >> 32), z = coord(e.b), y = coord(e.c >> 32);
                    send(nearby({x / 8., y / 8., z / 8.}, 48, level),
                         wire_.firework_launch(x, y, z, static_cast<std::int64_t>(sound_seed_++)));
                }
            }
            break;
        case horse_trap:
            if (bundle_.rules->id != portal_rules || !e.a || !e.b || !e.c ||
                e.a == e.b || e.a == e.c || e.b == e.c || e.key.phase != Phase::entities)
                throw std::logic_error("invalid skeleton trap group");
            // The observer sends the seat only once both ids are visible.
            break;
        case lightning_sparks:
            if (!current_projection) break;
            if (e.a > 3 || e.b || e.c || e.key.phase != Phase::entities)
                throw std::logic_error("invalid lightning spark event");
            send(nearby(center, 64, level), wire_.level_event(3002, wire_pos(pos), e.a == 3 ? -1 : static_cast<int>(e.a)));
            break;
        case trident_thunder_sound:
        case trident_throw_sound: case trident_hit_sound: case trident_return_sound: case trident_ground_sound:
        case trident_spin_sound: {
            if (!current_projection || (prefix_ && i < prefix_->records)) break;
            const bool spin = e.kind == trident_spin_sound;
            if (spin) {
                if (i + 1 == events.size()) throw std::logic_error("missing Riptide impulse");
                start_spin(e, events[i + 1], out);
            } else if (e.kind == trident_throw_sound) {
                if (i < 3) throw std::logic_error("missing trident throw");
                const auto cue = trident_cue(std::span{events}.subspan(i - 3, 4), std::to_underlying(EntityKind::trident));
                if (!cue) throw std::logic_error("unlinked trident throw");
                if (*cue == TridentCue::normal) trident_report(e, out);
            } else {
                trident_report(e, out);
            }
            if (e.key.phase == Phase::commands && (spin || e.kind == trident_throw_sound) && shot_timer) {
                const auto id = shot_timer->first;
                if (shot_timer->second.trigger != ItemCooldown::Trigger::trident ||
                    (spin && players_.at(id).key() != PlayerKey{e.a, e.b}))
                    throw std::logic_error("foreign trident cooldown");
                clients_.at(id).avatar->cooldowns.start(id, std::move(shot_timer->second), wire_, out);
                shot_timer.reset();
            }
            if (spin) spin_pose({e.a, e.b}, 20, true, out);
            if (e.kind == trident_throw_sound) view_.finish_shot({level, {e.a}}, out);
            break;
        }
        case crossbow_loaded:
            if (current_projection && (!prefix_ || i >= prefix_->records)) {
                this->crossbow_loaded(e, out);
                if (shot_timer) {
                    const auto id = shot_timer->first;
                    if (players_.at(id).key() != PlayerKey{e.a, e.b}) throw std::logic_error("foreign crossbow cooldown");
                    clients_.at(id).avatar->cooldowns.start(id, std::move(shot_timer->second), wire_, out);
                    shot_timer.reset();
                }
            }
            break;
        case crossbow_shot_sound: case crossbow_hit_sound:
            if (current_projection && (!prefix_ || i >= prefix_->records)) {
                if (e.kind == crossbow_shot_sound) {
                    auto next = e.key;
                    ++next.seq;
                    if (e.key.phase != Phase::commands || !e.a || i + 1 >= events.size() ||
                        events[i + 1].key != next || events[i + 1].kind != entity_spawned ||
                        events[i + 1].dimension != level || events[i + 1].a != e.a ||
                        (events[i + 1].c != std::to_underlying(EntityKind::arrow) &&
                         events[i + 1].c != std::to_underlying(EntityKind::firework_rocket)))
                        throw std::logic_error("unlinked crossbow sound");
                    volley.emplace_back(EntityView::Target{level, EntityId{e.a}});
                }
                crossbow_report(e, out);
            }
            break;
        case lingering_throw_sound: case splash_throw_sound:
        case pearl_throw_sound: case bottle_throw_sound: case egg_throw_sound: case snowball_throw_sound:
        case breeze_inhale: case breeze_jump: case breeze_land: case breeze_slide:
        case breeze_charge: case breeze_shoot: case breeze_deflect: case wind_throw:
        case snow_golem_shoot:
        case witch_drink: case witch_throw: case cat_eat: case villager_talk:
        case boat_paddle_water: case boat_paddle_land:
        case piglin_shot: case piglin_draw: case piglin_draw_middle: case piglin_loaded: case piglin_idle:
        case pillager_shot: case pillager_draw: case pillager_draw_middle: case pillager_loaded:
        case illusioner_shoot:
        case allay_throw: case piglin_jealous: case piglin_admire: case piglin_angry: case piglin_retreat:
        case piglin_angry_sound: case skeleton_shoot:
        case arrow_shot_sound: case arrow_hit_sound: {
            if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
            const bool hit = e.kind == arrow_hit_sound;
            const auto coord = [](std::uint64_t n) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(n)); };
            const auto x = coord(e.b >> 32), z = coord(e.b), y = coord(e.c >> 32);
            const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.c));
            const auto listeners = nearby({x / 8., y / 8., z / 8.}, e.kind == piglin_angry_sound ? 32 : 16, level);
            if (e.kind == snow_golem_shoot) {
                if (!e.a || e.key.phase != Phase::entities || e.key.root != e.a ||
                    !(pitch >= .33f && pitch <= .5f)) throw std::logic_error("invalid snow golem shot");
                protocol::Writer holder;
                holder.varint((bundle_.protocol == 769 ? 1379 : 1420));
                send(listeners, wire_.consume_sound(holder.bytes(), {x / 8., y / 8., z / 8.}, 1.f, pitch,
                     static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::neutral));
                break;
            }
            const auto cue = e.kind == pillager_shot ? piglin_shot : e.kind == pillager_draw ? piglin_draw :
                             e.kind == pillager_loaded ? piglin_loaded :
                             e.kind == pillager_draw_middle ? piglin_draw_middle : e.kind;
            if (cue == piglin_shot || cue == piglin_draw || cue == piglin_draw_middle ||
                cue == piglin_loaded || cue == piglin_idle) {
                if (!e.a || e.key.phase != Phase::entities || e.key.root != e.a ||
                    !(pitch >= .8f && pitch <= 1.5f)) throw std::logic_error("invalid crossbow cue");
                const bool early = bundle_.protocol == 769;
                const auto base = early ? 400 : 402;
                const auto sound = cue == piglin_idle ? (early ? 1105 : 1145) :
                                   cue == piglin_loaded ? base : cue == piglin_draw_middle ? base + 1 :
                                   cue == piglin_draw ? base + 2 : base + 6;
                const bool drawing = cue == piglin_draw || cue == piglin_draw_middle;
                using Category = server::Wire::SoundCategory;
                protocol::Writer holder;
                holder.varint(sound);
                send(listeners, wire_.consume_sound(holder.bytes(), {x / 8., y / 8., z / 8.},
                     drawing ? .5f : 1.f, pitch, static_cast<std::int64_t>(sound_seed_++),
                     drawing ? Category::player : Category::hostile));
                break;
            }
            if (e.kind == allay_throw || (e.kind >= piglin_jealous && e.kind <= piglin_retreat)) {
                if (!e.a || e.key.phase != Phase::entities || e.key.root != e.a ||
                    !std::isfinite(pitch) || pitch <= 0 || pitch > 2.f)
                    throw std::logic_error("invalid mob item cue");
                using Category = server::Wire::SoundCategory;
                const auto allay = e.kind == allay_throw;
                const auto base = bundle_.protocol == 769 ? 1104 : 1144;
                const auto sound = allay ? 7 : base + (e.kind == piglin_jealous ? 5 :
                                   e.kind == piglin_admire ? 0 : e.kind == piglin_angry ? 2 : 7);
                protocol::Writer holder;
                holder.varint(sound);
                send(listeners, wire_.consume_sound(holder.bytes(), {x / 8., y / 8., z / 8.},
                     allay ? .25f : 1.f, pitch, static_cast<std::int64_t>(sound_seed_++),
                     allay ? Category::neutral : Category::hostile));
                break;
            }
            if (e.kind == boat_paddle_land || e.kind == boat_paddle_water) {
                if (!e.a || e.key.phase != Phase::entities || e.key.root != e.a ||
                    !std::isfinite(pitch) || pitch < .8f || pitch > 1.2f)
                    throw std::logic_error("invalid boat paddle sound");
                const auto cue = e.kind == boat_paddle_land ? "minecraft:entity.boat.paddle_land" :
                                                              "minecraft:entity.boat.paddle_water";
                send(listeners, wire_.play_named_sound(cue, 6, {x / 8., y / 8., z / 8.}, 1.f, pitch,
                                                       static_cast<std::int64_t>(sound_seed_++)));
                break;
            }
            if (e.kind >= breeze_inhale && e.kind <= wind_throw) {
                const bool player = e.kind == wind_throw;
                const bool firing = player || e.kind == breeze_shoot;
                if (!e.a || (!player && !e.key.root) || e.key.phase != (player ? Phase::commands : Phase::entities) ||
                    (!player && (e.kind == breeze_deflect ? e.a == e.key.root : e.a != e.key.root)))
                    throw std::logic_error("invalid breeze sound source");
                if (firing) {
                    if (i < 3 || events[i - 3].kind != entity_spawned ||
                        events[i - 2].kind != entity_spawn_position || events[i - 1].kind != entity_spawn_velocity ||
                        !events[i - 3].a || (events[i - 3].a == e.a) != player ||
                        events[i - 3].c != std::to_underlying(player ? EntityKind::wind_charge : EntityKind::breeze_wind_charge))
                        throw std::logic_error("missing wind projectile");
                    auto key = e.key;
                    for (std::size_t j = 1; j <= 3; ++j) {
                        if (!key.seq) throw std::logic_error("missing wind throw step");
                        --key.seq;
                        if (events[i-j].key != key || events[i-j].dimension != level)
                            throw std::logic_error("unlinked wind throw");
                    }
                }
                if (e.kind == breeze_deflect || e.kind == breeze_inhale) {
                    for (auto viewer : listeners)
                        if (auto id = view_.network_id(viewer, {level, {e.a}}))
                            out.send(viewer, wire_.breeze_sound(e, *id, static_cast<std::int64_t>(sound_seed_++)));
                } else {
                    const auto seed = static_cast<std::int64_t>(sound_seed_++);
                    if (e.kind == breeze_shoot) send(nearby({x / 8., y / 8., z / 8.}, 24, level), wire_.breeze_sound(e, 0, seed));
                    else send(listeners, wire_.breeze_sound(e, 0, seed));
                }
                if (player && hand && hand->cooldown && hand->cooldown->trigger == ItemCooldown::Trigger::projectile)
                    start_cooldown(hand->id, hand->cooldown);
                break;
            }
            if (e.kind == villager_talk) {
                if (!e.a || e.key.phase != Phase::commands) throw std::logic_error("invalid trading sound source");
                const auto seller = cart_image(engine,{level,{e.a}});
                send(listeners, wire_.villager_sound(Profession::none, x, y, z, pitch,
                                                     static_cast<std::int64_t>(sound_seed_++),
                                                     seller && seller->kind == EntityKind::wandering_trader));
                break;
            }
            if (e.kind == witch_drink || e.kind == witch_throw || e.kind == cat_eat) {
                using Cue = server::Wire::ResidentSound;
                const bool cat = e.kind == cat_eat;
                if (!e.a || (cat ? e.key.phase != Phase::commands :
                             (e.key.phase != Phase::entities || e.key.root != e.a)))
                    throw std::logic_error("invalid resident sound source");
                if (e.kind == witch_throw) {
                    if (i < 3 || events[i-3].kind != entity_spawned ||
                        events[i-3].c != std::to_underlying(EntityKind::splash) || !events[i-3].a ||
                        events[i-3].a == e.a || events[i-2].kind != entity_spawn_position ||
                        events[i-1].kind != entity_spawn_velocity)
                        throw std::logic_error("missing witch projectile");
                    auto key = e.key;
                    for (std::size_t j = 1; j <= 3; ++j) {
                        if (!key.seq) throw std::logic_error("missing witch throw step");
                        --key.seq;
                        if (events[i-j].key != key || events[i-j].dimension != level)
                            throw std::logic_error("unlinked witch throw");
                    }
                }
                const auto cue = cat ? Cue::eat : e.kind == witch_throw ? Cue::potion : Cue::drink;
                send(listeners, wire_.resident_sound(cue, x, y, z, pitch, static_cast<std::int64_t>(sound_seed_++)));
                break;
            }
            if (e.kind == piglin_angry_sound) {
                if (!e.a || e.key.phase != Phase::entities || e.key.root != e.a)
                    throw std::logic_error("invalid zombified piglin alarm");
                send(listeners, wire_.piglin_angry_sound(x, y, z, pitch, static_cast<std::int64_t>(sound_seed_++)));
                break;
            }
            if (e.kind == skeleton_shoot || e.kind == illusioner_shoot) {
                if (i < 3 || e.key.phase != Phase::entities || !e.key.root || !e.a ||
                    events[i - 3].kind != entity_spawned || events[i - 3].a != e.a ||
                    events[i - 3].c != std::to_underlying(EntityKind::arrow))
                    throw std::logic_error("missing skeleton arrow");
                auto key = e.key;
                for (std::size_t j = 1; j <= 3; ++j) {
                    if (!key.seq) throw std::logic_error("missing skeleton shot step");
                    --key.seq;
                    if (events[i - j].key != key || events[i - j].dimension != level)
                        throw std::logic_error("unlinked skeleton shot");
                }
                send(listeners, wire_.skeleton_shoot_sound(x, y, z, pitch, static_cast<std::int64_t>(sound_seed_++)));
                break;
            }
            if (!hit && e.kind != arrow_shot_sound) {
                const bool egg = e.kind == egg_throw_sound;
                const bool bottle = e.kind == bottle_throw_sound;
                const bool pearl = e.kind == pearl_throw_sound;
                const bool lingering = e.kind == lingering_throw_sound;
                const bool splash = lingering || e.kind == splash_throw_sound;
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
                if (splash) send(listeners, wire_.splash_sound(x, y, z, pitch, seed, lingering));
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
            if (static_cast<SoundEvent>(e.a & 255) > SoundEvent::fire_charge_use) {
                const auto [ids, packet] = block_sound(e, static_cast<std::int64_t>(sound_seed_++), engine);
                send(ids, packet);
                break;
            }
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
        case block_event_executed: {
            const auto param = queued;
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
            if (state->is(gameplay::BlockType::note_block)) {
                if (current_projection) play_note(level, pos, *state, out);
                break;
            }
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
        case cart_primed: {
            if (!current_projection) break;
            if (i && events[i - 1].kind == cart_struck && events[i - 1].a == e.a) break;
            const auto p = cart_event::priming(e);
            if (!p) throw std::logic_error("invalid TNT minecart ignition");
            view_.cart_primed({level, {e.a}}, out, animal_frames);
            send(nearby(*p, 16, level), cart_sound(wire_, *p, sound_seed_++));
            break;
        }
        case boat_damaged: case cart_damaged: {
            if (!current_projection) break;
            const auto amount = std::bit_cast<float>(static_cast<std::uint32_t>(e.b));
            if (!e.a || e.a == UINT64_MAX || e.b > UINT32_MAX || !std::isfinite(amount) ||
                std::signbit(amount) || e.c) throw std::logic_error("invalid minecart damage");
            view_.cart_hit({level, {e.a}}, amount, out, animal_frames);
            break;
        }
        case boat_struck: case cart_struck: {
            if (!current_projection) break;
            const auto amount = std::bit_cast<float>(static_cast<std::uint32_t>(e.b));
            if (!i || events[i - 1].kind != player_attack || !e.a || e.b > UINT32_MAX ||
                !std::isfinite(amount) || std::signbit(amount) || e.c > 2)
                throw std::logic_error("invalid minecart strike");
            if (e.kind == cart_struck && i + 1 < events.size() && events[i + 1].kind == cart_primed && events[i + 1].a == e.a) {
                const auto& cue = events[i + 1];
                const auto p = cart_event::priming(cue);
                auto next = e.key;
                ++next.seq;
                if (!p || cue.key != next || cue.pos != e.pos || cue.dimension != level || amount <= 40.f)
                    throw std::logic_error("invalid minecart strike ignition");
                view_.cart_primed({level, {e.a}}, out, animal_frames);
                send(nearby(*p, 16, level), cart_sound(wire_, *p, sound_seed_++));
            }
            const auto& swing = events[i - 1];
            if (const auto it = online_.find({swing.a, swing.b}); it != online_.end()) {
                const auto& actor = players_.at(it->second);
                using Cue = server::Wire::PlayerSound;
                const auto cue = e.c == 2 ? Cue::attack_sweep : e.c ? Cue::attack_strong : Cue::attack_weak;
                if (actor.dimension == level)
                    send(nearby(actor.position, 16, level),
                         wire_.player_sound(cue, actor.position, 1, 1, static_cast<std::int64_t>(sound_seed_++)));
            }
            if (amount > 0) view_.cart_hit({level, {e.a}}, amount, out, animal_frames);
            release_swings(swing);
            break;
        }
        case dragon_struck: {
            if (!current_projection) break;
            if (!i || events[i - 1].kind != player_attack || !e.a || !e.b || e.b > 8 || e.c > 3)
                throw std::logic_error("invalid dragon part strike");
            const auto& swing = events[i - 1];
            const bool applied = i + 1 < events.size() && events[i+1].kind == dragon_hurt &&
                                 events[i+1].a == e.a && events[i+1].key.root == e.key.root;
            if (const auto it = online_.find({swing.a, swing.b}); it != online_.end()) {
                const auto& actor = players_.at(it->second);
                using Cue = server::Wire::PlayerSound;
                const auto cue = !applied ? Cue::attack_nodamage : e.c == 3 ? Cue::attack_crit :
                                 e.c == 2 ? Cue::attack_sweep : e.c ? Cue::attack_strong : Cue::attack_weak;
                if (actor.dimension == level)
                    send(nearby(actor.position, 16, level),
                         wire_.player_sound(cue, actor.position, 1, 1, static_cast<std::int64_t>(sound_seed_++)));
            }
            release_swings(swing);
            break;
        }
        case dragon_shooter:
            if ((!e.a && !e.b) || !e.c || i + 1 == events.size() || events[i+1].kind != dragon_hurt ||
                events[i+1].c != e.c || events[i+1].dimension != level)
                throw std::logic_error("invalid dragon projectile source");
            break;
        case dragon_hurt: {
            if (!current_projection) break;
            const auto hp = std::bit_cast<float>(static_cast<std::uint32_t>(e.b));
            const auto impact = e.b >> 32;
            if (!e.a || !(hp >= 0 && hp <= 200) || impact > 6) throw std::logic_error("invalid dragon injury");
            const auto& registry = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
            const auto type = server::registry_index(registry, "minecraft:damage_type",
                !impact ? "minecraft:player_attack" : impact == 1 ? "minecraft:arrow" :
                impact == 5 ? "minecraft:trident" : impact == 6 ? "minecraft:fireball" : "minecraft:explosion");
            if (!type) break;
            int actor = -1;
            if (impact == 6 && (!i || events[i-1].kind != dragon_shooter || !e.c ||
                                e.key.phase != Phase::entities || e.key.root != e.c ||
                                events[i-1].key.root != e.c || events[i-1].key.phase != e.key.phase ||
                                events[i-1].key.seq + 1 != e.key.seq || events[i-1].pos != e.pos))
                throw std::logic_error("unpaired fireball impact on dragon");
            if ((impact == 1 || impact == 5 || impact == 6) && i && events[i-1].kind == dragon_shooter) {
                const auto& shot = events[i-1];
                const auto it = online_.find({shot.a, shot.b});
                if (it != online_.end()) actor = players_.at(it->second).number;
            }
            if (!impact && i >= 2 && events[i-1].kind == dragon_struck && events[i-2].kind == player_attack) {
                const auto& swing = events[i-2];
                const auto it = online_.find({swing.a, swing.b});
                if (it != online_.end()) actor = players_.at(it->second).number;
            }
            for (const auto& [viewer, player] : players_) {
                if (player.dimension != level) continue;
                const auto target = view_.network_id(viewer, {level, {e.a}});
                if (!target) continue;
                const auto direct = e.c ? view_.network_id(viewer, {level, {e.c}}).value_or(-1) : actor;
                out.send(viewer, wire_.damage_event(*target, *type, actor, direct));
            }
            break;
        }
        case fang_open: {
            if (!current_projection) break;
            if (!e.a || e.b || e.c || e.key.phase != Phase::entities || e.key.root != e.a)
                throw std::logic_error("invalid fang animation");
            for (const auto& [viewer, player] : players_) {
                if (player.dimension != level) continue;
                if (const auto target = view_.network_id(viewer, {level, {e.a}}))
                    out.send(viewer, wire_.entity_event(*target, 4));
            }
            break;
        }
        case dragon_death: {
            if (!current_projection || e.b) break;
            for (const auto& [viewer, player] : players_) {
                if (player.dimension != level) continue;
                if (const auto target = view_.network_id(viewer, {level, {e.a}}))
                    out.send(viewer, wire_.entity_event(*target, 3));
            }
            break;
        }
        case dragon_sound: {
            if (!current_projection) break;
            const auto at = [](std::uint64_t v) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(v)) / 8.; };
            const Vec3 p{at(e.b >> 32), at(e.b), at(e.c >> 32)};
            const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.c));
            if (e.a > 1 || !within_border(p) || p.y < -4096 || p.y > 4096 || !(pitch >= .8f && pitch <= 1.2f))
                throw std::logic_error("invalid dragon sound");
            const auto listeners = nearby(p, 80, level);
            if (!listeners.empty())
                out.send(listeners, out.share(wire_.dragon_sound(e.a != 0, p, pitch, static_cast<std::int64_t>(sound_seed_++))));
            break;
        }
        case dragon_phase: case dragon_charge: case dragon_heal:
            // Health and phase are coalesced by the tracking pass.
            break;
        case wind_deflected: case fireball_deflected: {
            if (!current_projection) break;
            if (!i || !(e.kind == wind_deflected ? wind_event::deflected(events[i - 1], e) :
                           fireball_event::deflected(events[i - 1], e)))
                throw std::logic_error("unpaired fireball deflection");
            strike_sound(i);
            const auto speed = gameplay::fireball_direction(fireball_event::yaw(e), fireball_event::pitch(e));
            for (const auto& [viewer, player] : players_) {
                if (player.dimension != level) continue;
                if (const auto id = view_.network_id(viewer, {level, {e.a}}))
                    out.send(viewer, wire_.entity_motion(*id, speed));
            }
            break;
        }
        case stand_position:
            if (!i || events[i-1].kind != stand_struck || events[i-1].b < 2)
                throw std::logic_error("unlinked armor stand position");
            break;
        case stand_struck: {
            if (!current_projection) break;
            const bool direct = (e.c & 1) != 0;
            if (!e.a || e.b > 4 || e.c > 7 || (!direct && e.b < 2) || (direct && e.b == 4) ||
                (direct && (!i || events[i-1].kind != player_attack || e.key.phase != Phase::commands)))
                throw std::logic_error("invalid armor stand contact");
            if (e.b == 1) view_.animal_event({level, {e.a}}, out, animal_frames, 32);
            if (e.b >= 2) {
                if (i + 1 >= events.size() || events[i+1].kind != stand_position ||
                    events[i+1].dimension != level || events[i+1].key.root != e.key.root)
                    throw std::logic_error("missing armor stand position");
                const auto at = unpack(events[i+1]);
                if (!within_border(at) || block_of(at) != pos) throw std::logic_error("invalid armor stand position");
                if (e.b == 4) {
                    // Put up by a player or a dispenser: armor_stand.place.
                    protocol::Writer holder;
                    holder.varint(82);
                    if (!(e.c & 4)) send(nearby(at, 16, level), wire_.consume_sound(holder.bytes(), at, .75f, .8f,
                        static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::block));
                    break;
                }
                if (!(e.c & 4)) send(nearby(at, 16, level), wire_.hostile_hurt_sound(
                    server::Wire::HostileVoice::armor_stand, true, static_cast<int>(at.x * 8),
                    static_cast<int>(at.y * 8), static_cast<int>(at.z * 8), 1.f, static_cast<std::int64_t>(sound_seed_++)));
                if (e.b == 3) send(nearby(at, 32, level), wire_.stand_particles(at, e.c & 2));
            }
            if (direct) strike_sound(i);
            break;
        }
        case crystal_struck: {
            if (!current_projection) break;
            if (!i || events[i - 1].kind != player_attack || !e.a || e.b > 1 || e.c > 1)
                throw std::logic_error("invalid crystal strike");
            if (crystal_feedback) throw std::logic_error("nested crystal strike");
            if (e.b) {
                if (i + 1 == events.size() || events[i + 1].kind != crystal_detonation || events[i + 1].a != e.a ||
                    events[i + 1].key.root != e.key.root || events[i + 1].dimension != level ||
                    events[i + 1].b != events[i - 1].a || events[i + 1].c != events[i - 1].b)
                    throw std::logic_error("missing crystal detonation");
                crystal_feedback = i;
            } else strike_sound(i);
            break;
        }
        case player_thorns: {
            if (!current_projection || bundle_.rules->id != portal_rules) break;
            const auto group = std::span{events}.subspan(i);
            melee_contact(group, shooter, out, animal_frames);
            if (group[1].c & strike::killed)
                view_.animal_event({level, {group[1].a}}, out, animal_frames, 3);
            break;
        }
        case player_attack: {
            if (prefix_ && i < prefix_->records && prefix_->spin_roots.contains(e.key.root)) break;
            if (i + 1 >= events.size()) throw std::logic_error("missing strike");
            const auto& target = events[i + 1];
            if (target.kind == crystal_struck || (target.kind == stand_struck && (target.c & 1)) ||
                target.kind == cart_struck || target.kind == boat_struck ||
                target.kind == dragon_struck || target.kind == creaking_recoil ||
                target.kind == bullet_broken || target.kind == wind_deflected || target.kind == fireball_deflected) {
                auto key = e.key;
                ++key.seq;
                if (e.key.phase != Phase::commands || target.key != key || target.dimension != level)
                    throw std::logic_error("unpaired nonliving strike");
                break;
            }
            if (target.kind == animal_strike || target.kind == endermite_hurt ||
                target.kind == slime_hurt || target.kind == silverfish_hurt || target.kind == iron_golem_hurt ||
                target.kind == blaze_hurt || target.kind == ghast_hurt ||
                target.kind == breeze_hurt || target.kind == witch_hurt || target.kind == cat_hurt ||
                target.kind == villager_hurt || target.kind == zombie_villager_hurt ||
                contracts::equipped_species(contracts::strike::ground_species(target.kind)) ||
                target.kind == enderman_hurt || target.kind == warden_hurt ||
                target.kind == undead_variant_hurt ||
                target.kind == hostile_hurt || target.kind == spider_hurt || target.kind == fish_hurt) {
                if (bundle_.rules->id != portal_rules || config_.chunk_projection != ChunkProjection::current) break;
                const auto group = std::span{events}.subspan(i);
                const bool secondary = target.c & strike::secondary;
                if (secondary ? !same_sweep(e) : !melee.empty())
                    throw std::logic_error("unpaired animal sweep");
                melee_contact(group, shooter, out, animal_frames);
                if (!secondary) {
                    sweep_source = (target.c & strike::hit) && (target.c & strike::sweep) ? &e : nullptr;
                    sweep_creature = true;
                }
                if (melee.empty()) melee = group;
                if (target.c & strike::killed) {
                    melee_death = EntityView::Target{level, {target.a}};
                    hostile_reward = target.kind != animal_strike;
                }
                break;
            }
            if (target.kind != player_strike) throw std::logic_error("missing strike");
            const auto* impulse = i + 2 < events.size() && events[i + 2].kind == player_impulse ? &events[i + 2] : nullptr;
            if (bool(target.c & strike::impulse) != bool(impulse)) throw std::logic_error("missing impulse");
            if (!(target.c & (strike::secondary | strike::thorns))) {
                sweep_source = (target.c & strike::hit) && (target.c & strike::sweep) ? &e : nullptr;
                sweep_creature = false;
                auto group = std::span{events}.subspan(i);
                avatar_strike(group, out);
                release_swings(e);
            } else if ((target.c & strike::secondary) && sweep_creature && same_sweep(e)) {
                auto group = std::span{events}.subspan(i);
                avatar_strike(group, out);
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
            if (!heard.empty()) heard.erase(PlayerKey{e.a, e.b});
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
    } catch (const std::exception& fault) {
        // The feedback that waits at the start of a record belongs to the
        // ones before it. That record itself is then presented as usual.
        const bool earlier = finishing && current && !same_root(current - 1, current);
        const auto at = earlier ? current - 1 : current;
        if (!recover(fault, "the records of a turn", events, at)) throw;
        auto first = at, last = at + 1;
        while (first && same_root(first - 1, at)) --first;
        while (last < events.size() && same_root(last, at)) ++last;
        const auto root = std::span{events}.subspan(first, last - first);
        catch_up(root, at - first, engine, out);
        abandon(root);
        for (auto j = std::max(first, observed); j < last; ++j) visit(j);
        for (auto j = first; j < last; ++j) {
            const auto& skipped = events[j];
            if (skipped.kind == TraceKind::command_applied || skipped.kind == TraceKind::command_rejected) settle(skipped);
            // Only the end of a body frees what the view keeps about it.
            if (skipped.kind == TraceKind::entity_removed && projects(skipped.dimension) && !alive(skipped))
                (void)view_.retire({skipped.dimension, {skipped.a}}, out, {});
        }
        // Later movements match the head of this list.
        while (!pistons.empty() && pistons.front().event < last) pistons = pistons.subspan(1);
        i = last - 1;
    }
    try {
        if (crystal_feedback) throw std::logic_error("unfinished crystal strike");
        if (!melee.empty()) finish_melee(nullptr);
        if (fatal_impact) finish_impact();
        if (!grants.empty()) finish_grants();
        if (!dispensed.empty()) finish_dispensed();
        view_.finish_births(family, out);
    } catch (const std::exception& fault) {
        const auto at = events.empty() ? 0 : events.size() - 1;
        if (!recover(fault, "the end of a turn", events, at)) throw;
        auto first = at;
        while (first && same_root(first - 1, at)) --first;
        abandon(std::span{events}.subspan(first));
    }
}

} // namespace circuit::view
