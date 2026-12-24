// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include <circuit/gameplay/rules.hpp>
#include <bit>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
namespace {
bool filled(TraceKind cue) {
    return cue == TraceKind::fish_captured || cue == TraceKind::axolotl_captured || cue == TraceKind::tadpole_captured;
}
bool from_bucket(const gameplay::Entity& body) {
    using namespace contracts::wildlife;
    if (body.kind == gameplay::EntityKind::axolotl)
        return as<Axolotl>(body.mob().equipped().profile).from_bucket;
    if (body.kind == gameplay::EntityKind::tadpole)
        return as<Tadpole>(body.mob().equipped().profile).from_bucket;
    return body.fish_family() && body.fish().from_bucket;
}
} // namespace


void Sessions::fish_capture(const TraceRecord& capture, net::Outbox& out) {
    if (!filled(capture.kind) || capture.key.phase != Phase::commands || !capture.a)
        throw std::logic_error("invalid fish capture");
    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(capture.c));
    if (!pitch) return; // Silent fish still disappear and fill the bucket.
    if (pitch != 1.f) throw std::logic_error("invalid fish capture pitch");
    auto part = [](std::uint64_t value) {
        return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(value)) / 8.;
    };
    const Vec3 at{part(capture.b >> 32), part(capture.c >> 32), part(capture.b)};
    if (capture.kind != TraceKind::fish_captured) {
        protocol::Writer holder;
        holder.varint(capture.kind == TraceKind::axolotl_captured ? (bundle_.protocol == 769 ? 219 : 219) :
                      (bundle_.protocol == 769 ? 223 : 223));
        const auto listeners = nearby(at, 16, capture.dimension);
        if (!listeners.empty()) out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
            static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::neutral)));
        return;
    }
    emit_fish_sound(FishSpecies::none, server::Wire::FishSound::fill, at, capture.dimension, out, pitch);
}

void Sessions::fish_release(const TraceRecord& release, const gameplay::Entity& body, net::Outbox& out,
                            std::vector<EntityView::BirthUpdate>& repeated) {
    const bool machine = release.key.phase == Phase::block_ticks;
    if (release.kind != TraceKind::fish_released || (!machine && release.key.phase != Phase::commands) ||
        machine == static_cast<bool>(release.a || release.b) || !release.c || release.c != body.id.value ||
        !from_bucket(body) || block_of(body.position) != release.pos)
        throw std::logic_error("invalid fish release");
    const auto species = gameplay::fish_species(body.kind);
    if (release.dimension != DimensionId::the_nether) {
        // The client predicts its own bucket sound. Evaporation has its own cue.
        std::optional<net::ConnId> actor;
        if (!machine) {
            if (auto it = online_.find({release.a, release.b}); it != online_.end()) actor = it->second;
        }
        const auto cell = release.pos;
        if (gameplay::bucket_amphibian(body.kind)) {
            protocol::Writer holder;
            holder.varint(body.kind == gameplay::EntityKind::axolotl ? (bundle_.protocol == 769 ? 213 : 213) :
                          (bundle_.protocol == 769 ? 217 : 217));
            const Vec3 at{cell.x + .5, cell.y + .5, cell.z + .5};
            auto listeners = nearby(at, 16, release.dimension);
            if (actor) std::erase(listeners, *actor);
            if (!listeners.empty()) out.send(listeners, out.share(wire_.consume_sound(holder.bytes(), at, 1.f, 1.f,
                static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::block)));
        } else emit_fish_sound(species, server::Wire::FishSound::empty, {cell.x + .5, cell.y + .5, cell.z + .5},
                        release.dimension, out, 1.f, actor);
    }
    view_.announce(release.dimension, body, out, true, &repeated);
    if (body.fish_family() && !body.fish().silent && (species != FishSpecies::pufferfish || bundle_.protocol == 769))
        emit_fish_sound(species, server::Wire::FishSound::ambient, body.position, release.dimension, out);
}

void Sessions::check_fish(const Command& command, std::span<const TraceRecord> events,
                          std::span<const gameplay::Entity>& births, FishChanges& changes,
                          std::map<EntityView::Target, gameplay::Entity>& spawned,
                          std::vector<FrozenNotice>& notices) const {
    using enum TraceKind;
    const auto invalid = [] { throw std::logic_error("inconsistent frozen fish interaction"); };
    const auto* use = contracts::get_if<PlayerUseItem>(&command.body);
    const auto* capture = contracts::get_if<PlayerUseAnimal>(&command.body);
    if ((!use && (!capture || !capture->inspect_hand)) || bundle_.rules->id != portal_rules ||
        !valid_player_extension(command.body, command.dimension)) invalid();
    FishNotice notice{command.admission, use && use->survival, {}, {}};
    if (events.front().kind == command_rejected) {
        if (!use || events.size() != 1) invalid();
        notices.emplace_back(std::move(notice));
        return;
    }
    if (events.front().kind != command_applied || events.size() < 3) invalid();
    const auto level = command.dimension;
    const auto id = events.front().key.root;
    // commit_prefix checked the order of visible events. Placing water
    // can leave gaps for scheduled ticks and random draws before a birth.
    bool debit = false;
    for (std::size_t i = 1; i < events.size(); ++i) {
        const auto& entry = events[i];
        if ((capture || notice.effect) && entry.key.seq != events[i - 1].key.seq + 1) invalid();
        switch (entry.kind) {
        case axolotl_captured: case tadpole_captured: case fish_captured: {
            const auto pitch = static_cast<std::uint32_t>(entry.c);
            if (!capture || i != 1 || entry.a != capture->target.value ||
                (pitch && pitch != std::bit_cast<std::uint32_t>(1.f))) invalid();
            const EntityView::Target target{level, capture->target};
            if ((prefix_ && prefix_->snapshot.captured.contains(target)) ||
                !changes.captured.emplace(target).second) invalid();
            notice.effect = entry;
            break;
        }
        case entity_removed:
            if (!capture || !notice.effect || i + 1 != events.size() || entry.a != capture->target.value ||
                entry.b != std::to_underlying(gameplay::RemovalReason::picked_up) || entry.c ||
                entry.pos != notice.effect->pos) invalid();
            break;
        case player_slot_changed:
            if (!notice.effect || entry.c >> 48 >= player_slots || entry.c >> 48 < 9 ||
                (use && !use->survival)) invalid();
            if (use && entry.c >> 48 == use->slot) debit = true;
            break;
        case entity_spawned: {
            if (births.empty() || i + 2 >= events.size() ||
                events[i + 1].key.seq != entry.key.seq + 1 || events[i + 2].key.seq != entry.key.seq + 2) invalid();
            const auto& body = births.front();
            const EntityView::Target target{level, body.id};
            const auto matches = [&](const TraceRecord& e, Vec3 v) {
                return e.pos == entry.pos && e.a == double_bits(v.x) &&
                       e.b == double_bits(v.y) && e.c == double_bits(v.z);
            };
            if (!entry.a || entry.a != body.id.value || entry.c != std::to_underlying(body.kind) ||
                entry.b != gameplay::entity_payload(body) || !within_border(body.position) ||
                !gameplay::entity_level(bundle_, bundle_.shape(level), body.position.y) || entry.pos != block_of(body.position) ||
                events[i + 1].kind != entity_spawn_position || !matches(events[i + 1], body.position) ||
                events[i + 2].kind != entity_spawn_velocity || !matches(events[i + 2], body.velocity) ||
                (prefix_ && prefix_->snapshot.spawned.contains(target)) ||
                !spawned.emplace(target, body).second) invalid();
            i += 2;
            if (body.fish_family() || gameplay::bucket_amphibian(body.kind)) {
                if (!use || notice.effect || (body.fish_family() && !body.supports_fish(bundle_)) || !from_bucket(body) ||
                    i + 1 == events.size()) invalid();
                const auto& cue = events[++i];
                if (cue.kind != fish_released || cue.key.seq != entry.key.seq + 3 ||
                    cue.c != entry.a || cue.pos != entry.pos ||
                    PlayerKey{cue.a, cue.b} != use->player) invalid();
                notice.effect = cue;
            } else if (body.kind != gameplay::EntityKind::item || body.item().stack.empty()) invalid();
            notice.births.push_back(target);
            births = births.subspan(1);
            break;
        }
        case block_changed: {
            if (!use || notice.effect || entry.a > UINT32_MAX || entry.b > UINT32_MAX ||
                !gameplay::in_world(bundle_.shape(level), entry.pos)) invalid();
            const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(entry.b));
            if (!state || *state == gameplay::BlockState::unloaded_sentinel()) invalid();
            changes.blocks.insert_or_assign(entry.pos, *state);
            break;
        }
        case copper_bulb_sound: case campfire_sound: case bell_sound: case sponge_sound: case tripwire_sound:
            // A water placement can douse its host or cause an adjacent
            // reaction. The shared command validator owns those cues.
            if (!use || notice.effect) invalid();
            break;
        case level_event:
            if (!use || notice.effect || entry.a != 2009) invalid();
            break;
        case tick_scheduled: case block_event_queued: case signal_changed: case inventory_changed:
        case level_random_draw:
            // Replacing a plant can schedule its neighbours before the fish spawns.
            if (!use || notice.effect) invalid();
            break;
        default:
            invalid();
        }
    }
    if (!notice.effect || (capture && events.back().kind != entity_removed) || (use && debit != use->survival))
        invalid();
    changes.roots.insert(id);
    notices.emplace_back(std::move(notice));
}

void Sessions::frozen_fish(const FishNotice& notice, net::Outbox& out,
                           std::vector<EntityView::BirthUpdate>& items,
                           std::vector<EntityView::BirthUpdate>& released) {
    std::optional<ItemCooldown> timer;
    const auto action = actions_.extract(notice.admission);
    if (!action.empty() && find(action.mapped().id)) {
        const auto id = action.mapped().id;
        auto& client = clients_.at(id);
        if (client.avatar) timer = client.avatar->cooldowns.resolve(notice.admission);
        if (!notice.effect || notice.survival) client.resync = true;
    }
    if (!notice.effect) return;
    const auto& cue = *notice.effect;
    const bool capture = filled(cue.kind);
    if (capture) fish_capture(cue, out);
    for (const auto& target : notice.births) {
        const auto& body = prefix_->snapshot.spawned.at(target);
        if (body.fish_family() || gameplay::bucket_amphibian(body.kind)) {
            fish_release(cue, body, out, released);
            if (timer) {
                const auto id = action.mapped().id;
                clients_.at(id).avatar->cooldowns.start(id, std::move(*timer), wire_, out);
                timer.reset();
            }
        } else view_.announce(target.first, body, out, true, &items);
    }
    if (capture) (void)view_.retire({cue.dimension, {cue.a}}, out, {});
}
} // namespace circuit::view
