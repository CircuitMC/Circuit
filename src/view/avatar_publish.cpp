// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "data_command.hpp"
#include "sessions.hpp"
#include "command_echo.hpp"
#include "footsteps.hpp"
#include "player_level.hpp"
#include "../server/server_data.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/creature_attributes.hpp>
#include <circuit/gameplay/food.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/shifted_shapes.hpp>
#include "../server/consumption.hpp"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <utility>

namespace circuit::view {
namespace {
using namespace contracts;
using namespace gameplay;
using Wire = server::Wire;
using Data = Wire::PlayerData;
using attributes::Attribute;
using Sound = Wire::PlayerSound;
using equip = std::vector<std::pair<std::uint8_t, server::WireStack>>;

Data describe(const Sessions::Player& p, const PlayerAvatar& avatar, const AvatarView& view, bool sprinting) {
    const auto& life = avatar.living;
    auto flags = static_cast<std::uint8_t>((avatar.game_mode == 3 ? 0x20 : 0) | (sprinting ? 8 : 0) |
                                          (p.sneaking ? 2 : 0) | (life.fire_ticks > 0 ? 1 : 0));
    Data data;
    auto& particles = data.particles.emplace();
    bool ambient = !life.effects.empty() || view.data.ambient.value_or(false);
    for (const auto& e : life.effects) {
        flags |= effects::shared_flag(e.id);
        if (!e.levels.front().particles) continue;
        particles.push_back(effects::particle(e.id));
        ambient &= e.levels.front().ambient;
    }
    data.flags = flags;
    data.ambient = ambient;
    data.air = life.air;
    data.frozen = life.frozen_ticks;
    data.health = life.health;
    data.arrows = view.data.arrows;
    data.absorption = life.absorption;
    data.pose = p.sneaking && avatar.game_mode != 3 && !view.flying ? 5 : 0;
    data.sleeping_at.emplace();
    if (const auto& head = avatar.sleeping_at) {
        data.pose = 2;
        data.sleeping_at->emplace(head->x, head->y, head->z);
    }
    data.skin_parts = p.skin_parts;
    data.main_hand = p.main_hand;
    // Releasing clears the use bit, preserving which hand was active.
    data.living = view.use ? (view.use->slot == offhand_slot ? 3 : 1) : view.data.living.value_or(0) & 2;
    return data;
}

Data initial() {
    Data data{};
    data.flags = data.skin_parts = data.living = 0;
    data.pose = data.frozen = 0;
    data.sleeping_at.emplace();
    data.main_hand = 1;
    data.left_shoulder.emplace();
    data.right_shoulder.emplace();
    data.air = damage::max_air;
    data.particles.emplace();
    data.ambient = false;
    data.absorption = 0;
    data.score = 0;
    return data;
}

std::optional<Data> difference(const Data& before, Data now, bool repeat_particles = false) {
    bool changed = false;
    const auto visit = [&](auto member) {
        if (before.*member == now.*member) (now.*member).reset();
        else changed = true;
    };
    visit(&Data::flags);
    visit(&Data::skin_parts);
    visit(&Data::main_hand);
    visit(&Data::left_shoulder);
    visit(&Data::right_shoulder);
    visit(&Data::living);
    visit(&Data::pose);
    visit(&Data::sleeping_at);
    visit(&Data::frozen);
    visit(&Data::air);
    if (repeat_particles && now.particles && !now.particles->empty()) changed = true;
    else visit(&Data::particles);
    visit(&Data::ambient);
    visit(&Data::absorption);
    visit(&Data::score);
    visit(&Data::health);
    visit(&Data::arrows);
    if (changed) return now;
    return std::nullopt;
}

// A one-tick level may already be gone in the end-of-tick snapshot.
// Replay the validated requests against the last presented levels, then
// reconcile the result with the authoritative tick below.
using Changed = std::set<std::uint8_t>;
std::uint8_t flags(const effects::Level& level, bool added) {
    return static_cast<std::uint8_t>((level.ambient ? 1 : 0) | (level.particles ? 2 : 0) |
                                     (level.icon ? 4 : 0) | (added ? 8 : 0));
}

// Keep the last visible state until there is an actual command or
// completed use. The final state is reconciled after the tick countdown.
struct EffectUpdates {
    const Sessions::Player& p;
    const Wire& wire;
    net::Outbox& out;
    const LivingState& previous;
    std::optional<LivingState> shown;
    Changed changed;
    std::vector<protocol::Bytes>* deferred{};

    void send(protocol::Bytes packet) {
        if (deferred) deferred->push_back(std::move(packet));
        else out.send(p.id, packet);
    }

    void apply(std::uint8_t id, effects::Level level, const auto& sound) {
        if (id >= effects::count || previous.dead) return;
        if (!shown) shown = previous;
        if (!level.duration) {
            if (living::clear(*shown, id)) {
                changed.insert(id);
                send(wire.remove_mob_effect(p.number, id));
            }
            return;
        }
        const auto added = !living::amplifier(*shown, id);
        if (!living::give(*shown, id, level)) return;
        changed.insert(id);
        const auto& active = std::ranges::find(shown->effects, id, &effects::Effect::id)->levels.front();
        send(wire.update_mob_effect(p.number, id, active.amplifier, active.duration, flags(active, added)));
        if (!added) return;
        static const auto bad = effects::id("bad_omen"), trial = effects::id("trial_omen"), raid = effects::id("raid_omen");
        if (id == bad) sound(Sound::bad_omen);
        else if (id == trial) sound(Sound::trial_omen);
        else if (id == raid) sound(Sound::raid_omen);
    }
};

void effects_changed(EffectUpdates& updates, const std::vector<effects::Effect>& before,
                     const std::vector<effects::Effect>& now, bool returning, bool& periodic,
                     const AvatarView::EffectMask& splash) {
    for (const auto& old : before) {
        if (std::ranges::find(now, old.id, &effects::Effect::id) == now.end()) {
            auto prior = old;
            const auto expired = effects::tick(prior);
            if (expired.ended && expired.next) {
                const auto& level = prior.levels.front();
                updates.send(updates.wire.update_mob_effect(updates.p.number, old.id, level.amplifier, 0, flags(level, false)));
            }
            updates.changed.insert(old.id);
            updates.send(updates.wire.remove_mob_effect(updates.p.number, old.id));
        }
    }
    for (const auto& e : now) {
        if (splash.test(e.id)) {
            // Splash grants follow the player countdown. Each visible
            // grant is delivered at its recorded position, even if a
            // second potion replaced it again in the same turn.
            updates.changed.insert(e.id);
            continue;
        }
        const auto it = std::ranges::find(before, e.id, &effects::Effect::id);
        const auto& level = e.levels.front();
        const bool added = it == before.end();
        // A grant applied after the player's countdown still carries its
        // full declared duration when the tick finishes.
        if (!added && updates.changed.contains(e.id) && *it == e) continue;
        auto duration = level.duration;
        bool stepped = false, refresh = true;
        if (!added) {
            auto expected = *it;
            const auto step = effects::tick(expected);
            if (!step.ended && !step.next && !step.again && expected.levels.front() == level) continue;
            stepped = !step.ended && expected.levels.front() == level;
            refresh = !(stepped && step.again && !step.next);
        }
        // Presentation precedes countdown for an addition or refresh.
        if (!stepped && duration >= 0 && duration < INT32_MAX) ++duration;
        if (refresh) updates.changed.insert(e.id);
        else periodic = true;
        updates.send(updates.wire.update_mob_effect(updates.p.number, e.id, level.amplifier, duration, flags(level, added && !returning)));
    }
}

// Choose only a loaded, supported, dry destination. The command carries
// the selected position, so replay never repeats a presentation-side draw.
std::optional<Vec3> chorus_destination(const VersionBundle& bundle, const runtime::Engine& engine,
                                        DimensionId level, Vec3 from, std::uint64_t draw) {
    LevelRandom random(static_cast<std::int64_t>(draw));
    const auto& shape = bundle.shape(level);
    const int bottom = shape.min_y;
    const auto lookup = [&](BlockPos pos) { return engine.block(level, pos); };
    for (int i = 0; i < 16; ++i) {
        const double x = from.x + (random.next_float() - 0.5) * 16.0;
        const double z = from.z + (random.next_float() - 0.5) * 16.0;
        const auto y = std::clamp(static_cast<int>(std::floor(from.y)) + random.next_int(16) - 8,
                                  bottom, bottom + shape.height - 2);
        BlockPos cell = block_of({x, static_cast<double>(y), z});
        while (cell.y > bottom) {
            const auto below = lookup(cell.relative(Direction::down));
            if (!below || !physics::collision_boxes(*below, bundle.schema.content_release).empty()) break;
            --cell.y;
        }
        if (cell.y <= bottom || !lookup(cell.relative(Direction::down))) continue;
        const Vec3 feet{cell.x + 0.5, static_cast<double>(cell.y), cell.z + 0.5};
        const auto low = lookup(cell), high = lookup(cell.relative(Direction::up));
        if (within_border(feet) && low && high && low->is_air() && high->is_air()) return feet;
    }
    return std::nullopt;
}

// A custom action samples the requested diameter in all three axes.
// Keep the fractional offset after the downward support search. The
// entire standing player must fit inside loaded, dry cells.
std::optional<Vec3> consumption_destination(const VersionBundle& bundle, const runtime::Engine& engine,
                                             DimensionId level, Vec3 from, std::uint64_t draw, float diameter) {
    if (!std::isfinite(diameter) || diameter <= 0) return {};
    LevelRandom random(static_cast<std::int64_t>(draw));
    const auto& shape = bundle.shape(level);
    const double bottom = shape.min_y;
    const auto offset = [&] { return (random.next_double() - .5) * diameter; };
    const auto lookup = [&](BlockPos p) { return engine.block(level, p); };
    for (int attempt = 0; attempt < 16; ++attempt) {
        Vec3 at{from.x + offset(), std::clamp(from.y + offset(), bottom, bottom + shape.height - 2.), from.z + offset()};
        if (!within_border(at)) continue;
        auto pos = block_of(at);
        bool support = false;
        while (pos.y > bottom) {
            const auto below = lookup(pos.relative(Direction::down));
            if (!below) break;
            if (!physics::collision_boxes(*below, bundle.schema.content_release).empty()) {
                support = true;
                break;
            }
            --pos.y;
            --at.y;
        }
        if (!support) continue;
        const Vec3 lower{at.x - .3f, at.y, at.z - .3f}, upper{at.x + .3f, at.y + 1.8f, at.z + .3f};
        if (!within_border(lower) || !within_border(upper)) continue;
        const auto lo = block_of(lower), hi = block_of(upper);
        bool clear = true;
        for (int x = lo.x; clear && x <= hi.x; ++x)
            for (int z = lo.z; clear && z <= hi.z; ++z)
                for (int y = lo.y; clear && y <= hi.y; ++y) {
                    const auto state = lookup({x, y, z});
                    clear = state && state->is_air();
                }
        if (clear) return at;
    }
    return {};
}

Sound eating(const food::Consumable& c) {
    if (c.sound == food::Sound::eat) return Sound::eat;
    return c.sound == food::Sound::honey_drink ? Sound::honey_drink : Sound::drink;
}
} // namespace

void Sessions::consumption_sound(Vec3 at, DimensionId level, const protocol::Bytes& holder, net::Outbox& out) {
    auto bytes = std::span<const std::byte>{holder};
    const auto event = contracts::item_sound(bundle_.protocol, bytes);
    if (!event || !bytes.empty()) return;
    // An explicit play_sound action originates at the center of the
    // player's feet block. The teleport itself uses exact coordinates.
    const Vec3 center{std::floor(at.x) + .5, std::floor(at.y) + .5, std::floor(at.z) + .5};
    auto audience = nearby(center, event->range.value_or(16.f), level);
    if (!audience.empty())
        out.send(audience, out.share(wire_.consume_sound(holder, center, 1.f, 1.f,
            static_cast<std::int64_t>(sound_seed_++), Wire::SoundCategory::player)));
}

// Complete the bundle that the spawn packet of a player began.
void Sessions::avatar_observe(Player& subject, net::ConnId viewer, std::int32_t number, const protocol::Bytes& bundle,
                              net::Outbox& out) {
    auto& view = AvatarView::of(clients_.at(subject.id).avatar);
    if (!view.previous) return out.send(viewer, bundle);
    view.observed.insert(viewer);
    const auto data = difference(initial(), view.data);
    if (data) out.send(viewer, wire_.player_data(number, *data));
    equip slots;
    for (std::uint8_t i = 0; i < view.equipment.size(); ++i)
        if (!view.equipment[i].empty()) slots.emplace_back(i, stack(view.equipment[i]));
    for (std::uint8_t i = 0; i < view.extra_equipment.size(); ++i)
        if (!view.extra_equipment[i].empty()) slots.emplace_back(6 + i, stack(view.extra_equipment[i]));
    std::vector<attributes::Instance> current;
    for (const auto type : view.known) current.push_back(view.attributes[static_cast<unsigned>(type)]);
    if (!current.empty()) out.send(viewer, wire_.update_attributes(number, current));
    if (!slots.empty()) out.send(viewer, wire_.set_equipment(number, slots));
    out.send(viewer, bundle);
    // The first update is also broadcast to players already tracking
    // the newcomer. Later observers get only the initial snapshot.
    if (view.fresh && data) out.send(viewer, wire_.player_data(number, *data));
}

// The walker hears the own steps without the server.
void Sessions::footstep(const Player& p, const PlayerAvatar& avatar, const runtime::Engine& engine, net::Outbox& out) {
    auto audience = nearby(avatar.position, 16, p.dimension);
    std::erase(audience, p.id);
    if (audience.empty()) return;
    const auto floor = footsteps::floor_at(avatar.position, avatar.on_ground, avatar.stride.wet, [&](BlockPos at) {
        return engine.block(p.dimension, at).value_or(gameplay::blocks::air());
    });
    if (avatar.stride.wet) {
        const auto seed = sound_seed_++;
        out.send(audience, out.share(wire_.named_sound("entity.player.swim", avatar.position,
            footsteps::swim_volume({0, avatar.vertical_motion, 0}), footsteps::water_pitch(seed),
            static_cast<std::int64_t>(seed), server::Wire::SoundCategory::player)));
    }
    for (const auto& sound : footsteps::steps(floor, wire_.protocol()))
        out.send(audience, out.share(wire_.named_sound(sound.name, avatar.position, sound.volume, sound.pitch,
                                                       static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::player)));
}

void Sessions::splash(const Player& p, const PlayerAvatar& avatar, double fall, net::Outbox& out) {
    auto audience = nearby(avatar.position, 16, p.dimension);
    std::erase(audience, p.id);
    if (audience.empty()) return;
    const auto volume = footsteps::splash_volume({0, fall, 0});
    const auto seed = sound_seed_++;
    out.send(audience, out.share(wire_.named_sound(volume < .25f ? "entity.player.splash" : "entity.player.splash.high_speed",
        avatar.position, volume, footsteps::water_pitch(seed), static_cast<std::int64_t>(seed), server::Wire::SoundCategory::player)));
}

namespace {
std::function<gameplay::BlockState(BlockPos)> cells(const runtime::Engine& engine, DimensionId dimension) {
    return [&engine, dimension](BlockPos at) { return engine.block(dimension, at).value_or(gameplay::blocks::air()); };
}
bool quiet(const gameplay::Entity& e) {
    return e.kind == EntityKind::pig ? e.animal().pig.read().silent : e.uses_mob_payload() ? e.mob().silent :
           e.undead_family() ? e.undead().silent : e.spider_family() ? e.spider().silent :
           e.kind == EntityKind::creeper && e.creeper().silent;
}
} // namespace

void Sessions::dust(Vec3 at, DimensionId dimension, gameplay::BlockState floor, std::int32_t count, net::Outbox& out) {
    const auto state = palette().wire(floor);
    if (state <= 0) throw std::logic_error("unmapped landing surface");
    // Normal particles measure from the center of the receiver's
    // feet block. The camera index uses exact feet, so allow one
    // extra block for the initial lookup.
    auto audience = nearby(at, 33, dimension);
    std::erase_if(audience, [&](net::ConnId viewer) {
        const auto p = players_.at(viewer).position;
        const double x = std::floor(p.x) + .5 - at.x;
        const double y = std::floor(p.y) + .5 - at.y;
        const double z = std::floor(p.z) + .5 - at.z;
        return x*x + y*y + z*z >= 32 * 32;
    });
    if (!audience.empty()) out.send(audience, out.share(wire_.landing_particles(at, state, count)));
}

void Sessions::floor_sound(const runtime::Engine& engine, Vec3 at, DimensionId dimension, server::Wire::SoundCategory group,
                           net::Outbox& out, const Player* fallen) {
    auto audience = nearby(at, 16, dimension);
    if (fallen) std::erase(audience, fallen->id);
    if (audience.empty()) return;
    const auto floor = footsteps::floor_at(at, true, false, cells(engine, dimension));
    if (const auto sound = footsteps::floor_fall(floor.below, wire_.protocol()))
        out.send(audience, out.share(wire_.named_sound(sound->name, at, sound->volume, sound->pitch,
                                                       static_cast<std::int64_t>(sound_seed_++), group)));
}

void Sessions::fall_sounds(const runtime::Engine& engine, const gameplay::Entity& e, DimensionId dimension, bool big, net::Outbox& out) {
    if (quiet(e)) return;
    const auto group = footsteps::hostile(e.kind) ? server::Wire::SoundCategory::hostile : server::Wire::SoundCategory::neutral;
    // Horses are heard when they land, hurt or not.
    if (const auto sound = footsteps::fall(e.kind, big); sound && !footsteps::hoofed(e.kind))
        if (const auto audience = nearby(e.position, 16, dimension); !audience.empty())
            out.send(audience, out.share(wire_.named_sound(sound->name, e.position, sound->volume, sound->pitch,
                                                           static_cast<std::int64_t>(sound_seed_++), group)));
    floor_sound(engine, e.position, dimension, group, out);
}

void Sessions::land(const runtime::Engine& engine, DimensionId dimension, const gameplay::Entity& e, double fallen, net::Outbox& out) {
    if ((!e.waypoint_source() && e.kind != EntityKind::armor_stand) || !footsteps::falls(e.kind)) return;
    const auto safe = gameplay::own_attribute(e, contracts::AttributeKey::safe_fall_distance, wire_.protocol()).value_or(3.);
    const auto count = footsteps::dust(fallen, e.attribute(contracts::AttributeKey::safe_fall_distance, safe), wire_.protocol());
    const auto floor = footsteps::floor_at(e.position, true, false, cells(engine, dimension)).below;
    if (count && !floor.is_air() && !std::ranges::contains(dusted_, std::pair{dimension, e.position})) dust(e.position, dimension, floor, count, out);
    if (footsteps::hoofed(e.kind) && !quiet(e)) {
        const auto sound = *footsteps::fall(e.kind, false);
        if (const auto audience = nearby(e.position, 16, dimension); !audience.empty())
            out.send(audience, out.share(wire_.named_sound(sound.name, e.position, sound.volume, sound.pitch,
                                                           static_cast<std::int64_t>(sound_seed_++), server::Wire::SoundCategory::neutral)));
    }
    if (count && e.kind == EntityKind::armor_stand) fall_sounds(engine, e, dimension, false, out);
}

bool Sessions::tread(const runtime::Engine& engine, DimensionId dimension, const gameplay::Entity& e,
                     const footsteps::Gait::Turn& turn, net::Outbox& out) {
    const auto group = e.kind == EntityKind::item ? server::Wire::SoundCategory::ambient
        : footsteps::hostile(e.kind) ? server::Wire::SoundCategory::hostile : server::Wire::SoundCategory::neutral;
    const auto play = [&](const block_sounds::Heard& sound, bool varied) {
        const auto audience = nearby(e.position, 16. * std::max(1.f, sound.volume), dimension);
        if (audience.empty()) return;
        const auto seed = sound_seed_++;
        out.send(audience, out.share(wire_.named_sound(sound.name, e.position, sound.volume,
            varied ? footsteps::water_pitch(seed) : sound.pitch, static_cast<std::int64_t>(seed), group)));
    };
    if (turn.fallen > 1) land(engine, dimension, e, turn.fallen, out);
    if (turn.entered)
        if (const auto sound = footsteps::splash(e, turn.way)) play(*sound, true);
    if (!turn.due || (!e.waypoint_source() && e.kind != EntityKind::armor_stand)) return false;
    const auto floor = footsteps::floor_at(e.position, e.on_ground, false, [&](BlockPos at) {
        return engine.block(dimension, at).value_or(gameplay::blocks::air());
    });
    const bool solid = !floor.below.is_air() && !floor.below.is(gameplay::BlockType::water) && !gameplay::is_lava(floor.below);
    if (!solid && !turn.wet) return false;
    // Unlike a player, a creature wades with its usual steps.
    if (!solid) {
        if (const auto sound = footsteps::swim(e.kind, turn.way)) play(*sound, true);
        return true;
    }
    if (!footsteps::audible(e.kind)) return true;
    const bool young = e.kind == EntityKind::turtle && e.mob().equipped().profile.young();
    for (const auto& sound : footsteps::tread(e.kind, young, floor, wire_.protocol())) play(sound, false);
    return true;
}

void Sessions::avatar_finish(Player& p, net::Outbox& out) {
    auto& a = AvatarView::of(clients_.at(p.id).avatar);
    for (auto id : a.finished_effects) out.send(p.id, wire_.remove_mob_effect(p.number, id));
    a.finished_effects.clear();
    if (std::exchange(a.pending_death, false)) {
        if (const auto seen = followers_.find(p.id); seen != followers_.end())
            for (const auto viewer : seen->second) out.send(viewer, wire_.entity_event(p.number, 3));
    }
    if (!a.changed_equipment.empty() || a.swapped) {
        if (const auto seen = followers_.find(p.id); seen != followers_.end()) {
            for (const auto viewer : seen->second) {
                if (a.observed.contains(viewer)) continue;
                if (a.swapped) out.send(viewer, wire_.entity_event(p.number, 55));
                if (!a.changed_equipment.empty()) out.send(viewer, wire_.set_equipment(p.number, a.changed_equipment));
            }
        }
        a.swapped = false;
        a.changed_equipment.clear();
    }
    if (!a.changed.empty()) {
        const bool returning = std::exchange(a.returning, false);
        if (!returning) out.send(p.id, wire_.update_attributes(p.number, a.changed));
        const auto seen = followers_.find(p.id);
        if (seen != followers_.end())
            for (const auto viewer : seen->second)
                if (returning || !a.observed.contains(viewer))
                    out.send(viewer, wire_.update_attributes(clients_.at(viewer).others.at(p.id), a.changed));
        if (returning && p.profile.game_mode == 1) {
            auto& block = a.attributes[static_cast<unsigned>(Attribute::block_interaction_range)];
            auto& entity = a.attributes[static_cast<unsigned>(Attribute::entity_interaction_range)];
            block.modifiers.push_back(attributes::creative_block_range);
            entity.modifiers.push_back(attributes::creative_entity_range);
            const std::array mode{block, entity};
            out.send(p.id, wire_.update_attributes(p.number, mode));
            if (seen != followers_.end())
                for (const auto viewer : seen->second)
                    out.send(viewer, wire_.update_attributes(clients_.at(viewer).others.at(p.id), mode));
        }
        a.changed.clear();
    }
    a.observed.clear();
    a.fresh = a.new_body = false;
    // The pearl's motion follows its vitals and metadata in this publication.
    if (std::exchange(a.pearl_velocity, false)) {
        a.hurt_velocity = true;
        a.impact_y = -0.0784;
    }
    if (!a.impulse && a.hurt_velocity) avatar_velocity(p, out);
    // Player turns continue while the world is paused.
    if (a.data.arrows) {
        if (!a.arrow_delay) a.arrow_delay = AvatarView::arrow_lifetime(*a.data.arrows);
        else embedded(p, out);
    }
}

void Sessions::avatar_velocity(Player& p, net::Outbox& out) {
    auto& a = AvatarView::of(clients_.at(p.id).avatar);
    if (a.pending_hit() && !a.impulse && !a.hurt_velocity) return embedded(p, out);
    if (a.impulse || a.hurt_velocity) {
        const auto v = a.impulse.value_or(Vec3{0, a.impact_y, 0});
        const auto dx = v.x - a.told_velocity.x, dy = v.y - a.told_velocity.y, dz = v.z - a.told_velocity.z;
        const auto change = dx * dx + dy * dy + dz * dz;
        const auto seen = followers_.find(p.id);
        const auto motion = wire_.entity_motion(p.number, v);
        const auto nearby = [&] {
            if (seen != followers_.end())
                for (const auto viewer : seen->second) out.send(viewer, motion);
        };
        if (a.impulse && (change > 1e-7 || (change && v == Vec3{}))) {
            nearby();
            a.told_velocity = v;
        }
        if (a.pending_hit()) embedded(p, out);
        if (a.hurt_velocity) {
            out.send(p.id, motion);
            nearby();
        }
        a.hurt_velocity = false;
        a.impulse.reset();
    }
}

void Sessions::avatar_publish(Player& p, const PlayerInventory& inventory, const runtime::Engine& engine,
                              net::Outbox& out, const FrozenAvatarNotice* frozen) {
    const auto& player_trace = frozen ? frozen->events : engine.events();
    auto& client = clients_.at(p.id);
    auto& a = AvatarView::of(client.avatar);
    const auto& avatar = *inventory.avatar;
    const auto& life = avatar.living;
    const bool credits = a.previous && a.previous->awaiting_credits;
    const bool respawn = a.previous && (a.previous->living.dead || credits) && !life.dead;
    const bool fresh = !a.previous || respawn;
    if (respawn) a.combat = {};
    if (respawn && a.previous->living.dead) {
        a.cooldowns = {};
        a.fruit_cooldown.reset();
    }
    const auto viewers = [&](auto send) {
        if (const auto it = followers_.find(p.id); it != followers_.end())
            for (const auto id : it->second) send(id, clients_.at(id).others.at(p.id));
    };
    const auto sound = [&](Sound s, bool own = true, float volume = 1, Wire::SoundCategory group = Wire::SoundCategory::player) {
        auto audience = nearby(p.position, 16, p.dimension);
        if (!own) std::erase(audience, p.id);
        if (!audience.empty()) out.send(audience, out.share(wire_.player_sound(s, p.position, volume, 1, static_cast<std::int64_t>(sound_seed_++), group)));
    };
    // Release the wear from the preceding strike player by player.
    // Each observer sees it after their own slots, before this player's
    // vitals. This keeps a reflected hit in order with the original hit.
    if (!a.pending_wear.empty()) {
        viewers([&](auto id, int n) { out.send(id, wire_.set_equipment(n, a.pending_wear)); });
        a.pending_wear.clear();
    }
    if (respawn && a.hold_health && a.previous->living.dead) {
        const auto& old = *a.previous;
        out.send(p.id, wire_.set_health(old.living.health, old.food, old.saturation));
    }
    if (respawn) {
        if (a.previous->respawn && !avatar.respawn) out.send(p.id, wire_.game_event(0, 0));
        const auto spawn = a.spawn;
        auto known = std::move(a.known);
        a = AvatarView{};
        a.spawn = spawn;
        a.known = std::move(known);
        a.returning = true;
        a.flying = inventory.profile.flying;
        avatar_hide(p, false, out);
        moved_.insert(p.id);
        client.sprinting = p.sneaking = false;
        client.health.reset();
        client.resync = client.experience = true;
        client.correction = client.awaiting_resume = true;
        client.motion.reset();
        p.yaw = p.pitch = 0;
        out.send(p.id, wire_.player_abilities(ability_flags(avatar.game_mode, a.flying), 0.05f, 0.1f));
        const auto overworld = view_.columns().standard_registry(p.id) ? dimension_type_ : 0;
        auto j = player_level(bundle_, config_, overworld, p, &avatar);
        if (credits) j.keep_data = 1;
        out.send(p.id, wire_.respawn(j));
    }
    a.fresh = fresh;
    a.new_body = respawn;
    // Teleports between a hurt and its velocity update stop the player.
    if (std::exchange(a.next_velocity, false)) {
        a.hurt_velocity = true;
        if (client.correction || client.awaiting_resume) a.impact_y = 0;
    }
    if (!a.waiting_for_spawn) a.respawning = false;
    if (a.use && a.use->bag && a.use->admission) {
        const auto pending = *a.use->admission;
        for (const auto& event : player_trace) {
            if ((event.kind == TraceKind::command_applied || event.kind == TraceKind::command_rejected) &&
                event.a == pending) {
                a.use->admission.reset();
                break;
            }
        }
    }
    if (a.use && a.use->timed() && (life.dead || avatar.game_mode == 3 || avatar.sleeping_at ||
        (a.use->slot != offhand_slot && a.use->slot != hotbar_first + p.held) ||
        inventory.slots[a.use->slot].item != a.use->stack.item))
        a.release_hand();
    if (life.dead) {
        a.fruit_cooldown.reset();
        a.fruit_meal.reset();
    }
    // A consumed item can kill its user. Deliver its completion first,
    // then retire the hand and present the damage and death below.
    const bool completing_meal = a.use && a.use->meal && a.use->admission;
    if ((life.dead && !completing_meal) ||
        (a.use && a.use->stack.item == items::bow && (avatar.game_mode == 3 || avatar.sleeping_at ||
            inventory.slots[a.use->slot].item != items::bow))) a.use.reset();
    if (a.shield_wait && !--a.shield_wait) out.send(p.id, wire_.cooldown("minecraft:shield", 0));
    if (a.fruit_wait && !--a.fruit_wait) out.send(p.id, wire_.cooldown("minecraft:chorus_fruit", 0));
    if (const auto fruit = std::exchange(a.fruit, std::nullopt); fruit && !life.dead) {
        if (fruit->second == avatar.position) {
            client.awaiting_resume = true;
            a.fruit_origin = fruit->first;
        } else if (auto timer = std::exchange(a.fruit_cooldown, {})) {
            a.cooldowns.start(p.id, std::move(*timer), wire_, out);
        } else if (a.fruit_wait) out.send(p.id, wire_.cooldown("minecraft:chorus_fruit", a.fruit_wait));
    }
    if (!a.fruit_origin) a.fruit_meal.reset();
    const LivingState empty;
    const auto& previous = fresh ? empty : a.previous->living;
    EffectUpdates updates{p, wire_, out, previous, {}, {}};
    for (std::size_t i = 0; i < a.effect_commands.size(); ++i) {
        if (a.effects_before_attack == i) updates.deferred = &a.after_attack;
        const auto& effect = a.effect_commands[i];
        if (effect.player != p.key()) continue;
        updates.apply(effect.id, {effect.amplifier, effect.duration, effect.ambient, !effect.hidden, !effect.hidden}, sound);
    }
    a.effect_commands.clear();
    for (auto& packet : a.effect_feedback) {
        if (updates.deferred) updates.send(std::move(packet));
        else echo(p.id, out).send(p.id, packet);
    }
    // All subsequent effect transitions share this delivery order. An
    // instant effect or milk can remove a deferred grant in the same tick.
    a.effect_feedback.clear();
    // Nutrition is shown when use completes. The first periodic action of
    // a newly consumed effect follows the release and the inventory change.
    bool periodic_food = false, instant_food = false;
    const auto periodic_level = [&](std::uint8_t id) {
        static const auto poison = effects::id("poison"), regeneration = effects::id("regeneration"), decay = effects::id("wither");
        periodic_food |= id == poison || id == regeneration || id == decay;
    };
    if (a.use && !a.use->shield && !a.use->timed() && a.use->stack.item != items::bow) {
        auto& use = *a.use;
        const auto* meal = use.meal.get();
        const auto* c = food::of(use.stack.item);
        const auto special = meal ? meal->special : c->special;
        const auto cue = [&](bool final) {
            const auto group = final ? Wire::SoundCategory::neutral : Wire::SoundCategory::player;
            const auto volume = final ? 1.f : .5f;
            if (!meal) {
                sound(eating(*c), final, volume, group);
                return;
            }
            auto holder = std::span<const std::byte>{meal->sound};
            const auto event = contracts::item_sound(bundle_.protocol, holder);
            if (!event || !holder.empty()) return;
            auto audience = nearby(p.position, event->range.value_or(16.f), p.dimension);
            if (!final) std::erase(audience, p.id);
            if (!audience.empty())
                out.send(audience, out.share(wire_.consume_sound(meal->sound, p.position, volume, 1,
                    static_cast<std::int64_t>(sound_seed_++), group)));
        };
        const auto bite = std::exchange(a.played_use, false);
        if (bite && (!meal || !use.admission)) cue(false);
        if (use.admission) {
            const auto& events = player_trace;
            const auto applied = std::ranges::find_if(events, [&](const TraceRecord& e) {
                return e.kind == TraceKind::command_applied && e.a == *use.admission;
            });
            if (applied != events.end()) {
                // A rescue during consumption reports one health before
                // the slot changes. The first regeneration pulse is already
                // in the simulation, but the next player update shows it.
                if (!a.events.rescues.empty() && !life.dead && use.ticks > 0) {
                    for (auto it = std::next(applied); it != events.end(); ++it) {
                        if (it->key.phase != Phase::commands || it->kind == TraceKind::command_applied ||
                            it->kind == TraceKind::command_rejected) break;
                        if (it->kind == TraceKind::death_protection && it->a == p.key().hi && it->b == p.key().lo) {
                            a.completion_health = 1.f;
                            break;
                        }
                    }
                }
                // The remainder is visible on the death screen even when
                // only the original unconsumed stack drops. Match this
                // use's receipt, never a later attack in the same tick.
                if (meal && !meal->remainder.empty() && life.dead && !previous.dead &&
                    survival_like(p.profile.game_mode) && !game_rule_value(bundle_, game_rules_, "keepInventory")) {
                    for (auto it = std::next(applied); it != events.end(); ++it) {
                        if (it->key.phase != Phase::commands || it->kind == TraceKind::command_applied ||
                            it->kind == TraceKind::command_rejected) break;
                        if (it->kind != TraceKind::player_hurt || it->a != p.key().hi || it->b != p.key().lo ||
                            !(it->c & hurt_event::killed) || static_cast<Harm>(it->c & 255) != Harm::magic) continue;
                        a.death_remainder.emplace(use.slot, meal->remainder);
                        client.dirty.insert(use.slot);
                        break;
                    }
                }
                if (meal && bite) cue(false);
                // A duration below one tick finishes in the original use
                // packet. Both releases return the entire inventory there.
                if (meal && !use.ticks) client.resync = true;
                else out.send(p.id, wire_.entity_event(p.number, 9));
                // The settled command, never a client prediction, drives
                // presentation. Data-less hosts retain tag 42 and its
                // individual follow-up inputs.
                using enum food::Special;
                const auto announce = [&](const auto& levels, bool immediate) {
                    for (const auto& [id, level] : levels) {
                        if (id >= effects::count) continue;
                        if (immediate && effects::instant(id)) {
                            instant_food = true;
                            continue;
                        }
                        periodic_level(id);
                        instant_food |= effects::instant(id);
                        if (level.duration <= 1 && level.duration != -1 &&
                            !living::amplifier(updates.shown ? *updates.shown : previous, id) &&
                            !living::amplifier(life, id)) {
                            // Even a grant that expires immediately has a
                            // visible update. Its removal follows the hand.
                            updates.send(wire_.update_mob_effect(p.number, id, level.amplifier,
                                                                 level.duration, flags(level, true)));
                            a.finished_effects.push_back(id);
                        } else if (level.duration == -1 || level.duration > 0) {
                            updates.apply(id, level, sound);
                        }
                    }
                };
                if (meal && meal->component_effects) {
                    // An explicitly empty list also supersedes the item's
                    // ordinary effects. A drink applies its instant entries
                    // directly, while stew can show them for a duration.
                    announce(meal->component_effects->effects, meal->instant_potion);
                } else if (special == potion || special == stew || special == ominous) {
                    const bool applied_effects = use.with_components || meal;
                    const auto levels = applied_effects ? config_.data->game->item_effects_of(use.stack)
                                                        : server::consumed_effects(wire_.components(), use.stack);
                    for (const auto& [id, level] : levels) {
                        if (!applied_effects)
                            admit(PlayerEffect{p.key(), id, level.amplifier, level.duration, !level.particles, level.ambient}, {p.id});
                        else if (special == potion && effects::instant(id)) instant_food = true;
                        else {
                            periodic_level(id);
                            updates.apply(id, level, sound);
                        }
                    }
                }
                if (special == ominous && (!meal || std::ranges::none_of(use.stack.components.added(), [&](const auto& field) {
                        return wire_.components().type_name(field.type) == "consumable";
                    }))) sound(Sound::ominous_bottle);
                if (meal ? meal->food : c->food()) {
                    cue(true);
                    sound(Sound::burp, true, 0.5f);
                    // Guaranteed effects use the item's order. Conditional
                    // ones come solely from the observed tick below.
                    for (const auto& e : meal ? meal->effects : c->effects) {
                        if (e.probability != 1) continue;
                        if (const auto id = effects::id(e.effect)) {
                            periodic_level(*id);
                            updates.apply(*id, {e.amplifier, e.duration}, sound);
                        }
                    }
                }
                const bool modern = bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current;
                auto timer = modern ? ItemCooldown::for_use(use.stack) : std::optional<ItemCooldown>{};
                if (meal) {
                    const auto clear = [&](std::uint8_t id) {
                        if (std::erase(a.finished_effects, id)) updates.send(wire_.remove_mob_effect(p.number, id));
                        updates.apply(id, {}, sound);
                    };
                    bool travelled = false;
                    for (const auto& action : meal->actions) {
                        if (const auto* add = std::get_if<food::ApplyEffects>(&action)) {
                            // The final state below supplies chance-dependent grants.
                            if (add->probability != 1.f) continue;
                            announce(add->effects, false);
                        } else if (const auto* remove = std::get_if<food::RemoveEffects>(&action)) {
                            for (auto id : remove->effects) clear(id);
                        } else if (std::holds_alternative<food::ClearEffects>(action)) {
                            const auto active = (updates.shown ? *updates.shown : previous).effects;
                            for (const auto& effect : active) clear(effect.id);
                            while (!a.finished_effects.empty()) clear(a.finished_effects.back());
                        } else if (const auto* cue = std::get_if<food::PlaySound>(&action)) {
                            if (!travelled) consumption_sound(avatar.position, p.dimension, cue->sound, out);
                        } else if (const auto* hop = std::get_if<food::Teleport>(&action)) {
                            if (life.dead) continue;
                            const auto destination = consumption_destination(bundle_, engine, p.dimension, avatar.position,
                                *use.admission ^ engine.time() ^ p.key().lo, hop->diameter);
                            if (!destination) continue;
                            admit(PlayerPresence{p.key(), *destination, false, true, p.held}, {p.id});
                            a.fruit = {*destination, *destination};
                            a.fruit_meal = use.meal;
                            a.fruit_cooldown = std::exchange(timer, {});
                            travelled = true;
                        }
                    }
                }
                if (!life.dead && special == food::Special::teleport) {
                    const auto destination = chorus_destination(bundle_, engine, p.dimension, avatar.position,
                                                               *use.admission ^ engine.time() ^ p.key().lo);
                    if (destination) {
                        admit(PlayerPresence{p.key(), *destination, false, true, p.held}, {p.id});
                        a.fruit = {avatar.position, *destination};
                    }
                    if (!modern) {
                        a.fruit_wait = destination ? 21 : 20;
                        if (!destination) out.send(p.id, wire_.cooldown("minecraft:chorus_fruit", 20));
                    } else if (destination) a.fruit_cooldown = std::exchange(timer, {});
                }
                if (timer) a.cooldowns.start(p.id, std::move(*timer), wire_, out);
            }
            a.use.reset();
        }
    }

    auto& changes = updates.changed;
    const auto tick = std::exchange(a.events, {});
    // Read the effects as they were when this hand was consumed. The
    // final state alone loses a cleared level that was just re-granted,
    // and a second activation can replace the entire first one.
    auto& pending = a.protection;
    pending.clear();
    bool rescued{};
    std::size_t protection_index{};
    const auto rescue = [&](const AvatarView::TickEvents::Rescue& event) {
        // The read engine stays on the previous complete tick while frozen.
        // The command receipt owns the selected actions and actual landings.
        const auto* action = frozen ? &frozen->protections.at(protection_index++) : engine.death_protection(event.key);
        if (!action) throw std::logic_error("missing death protection payload");
        const auto delivery = event.ordered.value_or(event.key);
        auto& feedback = pending[delivery];
        feedback.origin = action->origin;
        if (!updates.shown) updates.shown = previous;
        updates.shown->effects = action->prior;
        std::vector<protocol::Bytes> packets;
        auto* saved = std::exchange(updates.deferred, &packets);
        std::size_t hop{};
        for (const auto& step : action->actions) {
            if (const auto* add = std::get_if<food::ApplyEffects>(&step)) {
                for (const auto& [id, level] : add->effects) updates.apply(id, level, sound);
            } else if (const auto* remove = std::get_if<food::RemoveEffects>(&step)) {
                for (auto id : remove->effects) updates.apply(id, {}, sound);
            } else if (std::holds_alternative<food::ClearEffects>(step)) {
                const auto active = updates.shown->effects;
                for (const auto& effect : active) updates.apply(effect.id, {}, sound);
            } else if (const auto* cue = std::get_if<food::PlaySound>(&step))
                feedback.steps.emplace_back(std::in_place_type<food::PlaySound>, *cue);
            else if (std::holds_alternative<food::Teleport>(step)) {
                if (hop >= action->landings.size() || hop >= action->rejected.size())
                    throw std::logic_error("missing protection landing");
                using Jump = AvatarView::Protection::Jump;
                for (const auto trial : action->rejected[hop])
                    feedback.steps.emplace_back(std::in_place_type<Jump>, trial, false);
                if (const auto& at = action->landings[hop++])
                    feedback.steps.emplace_back(std::in_place_type<Jump>, *at, true);
            }
            for (auto& packet : packets) feedback.steps.emplace_back(std::in_place_type<protocol::Bytes>, std::move(packet));
            packets.clear();
        }
        if (hop != action->landings.size() || hop != action->rejected.size())
            throw std::logic_error("unexpected protection landing");
        updates.deferred = saved;
        if (!event.ordered) {
            protected_hit(p, delivery, out);
            rescued = true;
        }
    };
    a.hold_health = tick.attacked || tick.splash.test(5) || tick.splash.test(22);
    const auto key = p.key();
    const bool died = life.dead && !previous.dead;
    if (died) {
        a.pending_death = tick.emptied;
    } else if (life.dead && a.dead_ticks < 20 && ++a.dead_ticks == 20) {
        avatar_hide(p, true, out);
        auto eye = p.position;
        eye.y += player::tall(1.62, {0, a.scale()});
        admit(CloseContainer{key, eye, {}, true, client.window ? client.window->location() : std::nullopt}, {p.id});
        client.window.reset();
    }
    const auto cause = [](const auto& injury) { return static_cast<Harm>(injury.flags & 255); };
    const bool completing = tick.rescues.empty() && periodic_food && !instant_food && !tick.attacked && !life.dead &&
                            std::ranges::all_of(tick.injuries, [&](const auto& injury) {
                                return cause(injury) == Harm::magic || cause(injury) == Harm::wither;
                            });
    if (completing && previous.health != life.health) a.completion_health = previous.health;
    // The last negative air value precedes bubbles and a drowning hit.
    // Keep the existing delivery order for deaths and mixed injuries.
    const bool exhausted = !life.air && damage::breathe(previous.air, true).drowns;
    const bool after_air = exhausted && !died && !tick.attacked &&
                           (tick.injuries.empty() ||
                            (tick.injuries.size() == 1 && cause(tick.injuries.front()) == Harm::drown));
    const auto bubbles = [&] {
        if (!exhausted || bundle_.protocol < 772) return;
        out.send(p.id, wire_.entity_event(p.number, 67));
        viewers([&](auto id, int n) { out.send(id, wire_.entity_event(n, 67)); });
    };
    if (!after_air || !tick.rescues.empty()) bubbles();
    // Standing on a hot floor observes the released shift key, and
    // starvation observes the final hunger effect removal. A death still
    // publishes its cause before the death notice and command feedback.
    const bool after_metadata = tick.rescues.empty() && (after_air ||
        (!died && !tick.injuries.empty() && std::ranges::all_of(tick.injuries, [&](const auto& injury) {
            return cause(injury) == Harm::hot_floor || cause(injury) == Harm::starve;
        })));
    bool early_lava = false;
    std::size_t next_rescue{};
    const auto protect_after = [&](std::size_t count) {
        while (next_rescue < tick.rescues.size() && tick.rescues[next_rescue].injuries == count)
            rescue(tick.rescues[next_rescue++]);
    };
    protect_after(0);
    for (std::size_t index = 0; index < tick.injuries.size(); ++index) {
        const auto& injury = tick.injuries[index];
        early_lava |= !injury.cauldron && !(injury.flags & hurt_event::blocked) && cause(injury) == Harm::lava && bundle_.protocol < 772;
        if (completing) a.events.injuries.push_back(injury);
        else if (!after_metadata) avatar_damage(p, avatar.position, injury.flags, injury.cell, out, injury.cauldron);
        protect_after(index + 1);
    }
    if (frozen && protection_index != frozen->protections.size())
        throw std::logic_error("unmatched frozen protection outcome");
    const auto* before = updates.shown ? &*updates.shown : &previous;
    if (died && !tick.lethal) avatar_death(p, Harm::kill, false, nullptr, out);
    if (!tick.extinguish_feedback && previous.fire_ticks > 1 && life.fire_ticks <= 0 && !life.dead &&
        survival_like(avatar.game_mode)) {
        auto audience = nearby(avatar.position, 16, p.dimension);
        if (bundle_.protocol < 772) std::erase(audience, p.id);
        out.send(audience, out.share(wire_.player_sound(Sound::extinguish_fire, avatar.position, 0.7f, 1.6f,
                                                        static_cast<std::int64_t>(sound_seed_++))));
    }
    if (life.health < previous.health)
        a.hold_health |= living::attribute(previous, Attribute::max_health) > living::attribute(life, Attribute::max_health);
    if (life.dead) a.hold_health = tick.attacked;
    for (const auto& packet : a.kill_feedback) echo(p.id, out).send(p.id, packet);
    a.kill_feedback.clear();
    bool periodic{};
    if (!life.dead || before->effects != life.effects)
        effects_changed(updates, before->effects, life.effects, fresh && a.returning, periodic, tick.splash);
    for (const auto& packet : a.beacon_sounds) out.send(p.id, packet);
    a.beacon_sounds.clear();
    // The preceding tick's effect, air and health metadata follows the
    // direct effect packets. A refresh can resend identical particles.
    // An accepted upward departure, unlike a teleport or knockback, is a
    // jump. The measured vertical component is a float widened to double.
    if (!fresh && client.motion && client.motion->position == avatar.position) {
        if (!a.lifted && a.previous->on_ground && !avatar.on_ground && avatar.position.y > a.previous->position.y) {
            float power = 0.42f;
            if (const auto jump = living::amplifier(life, effects::id("jump_boost").value()))
                power += 0.1f * static_cast<float>(*jump + 1);
            const double angle = avatar.yaw * std::numbers::pi / 180.0;
            const double speed = avatar.sprinting ? 0.2 : 0;
            a.impulse = Vec3{-std::sin(angle) * speed, power, std::cos(angle) * speed};
        }
        if (avatar.on_ground) a.lifted = false;
    }
    if (!fresh && avatar.stride.wet && !a.previous->stride.wet && avatar.game_mode != 3 && !life.dead)
        splash(p, avatar, a.previous->vertical_motion, out);
    if (!fresh && avatar.on_ground && !a.previous->on_ground && avatar.game_mode != 3 && !avatar.stride.wet) {
        const auto count = footsteps::dust(a.previous->fall_distance, living::attribute(a.previous->living, attributes::Attribute::safe_fall_distance),
                                           wire_.protocol());
        const auto floor = footsteps::floor_at(avatar.position, true, false, cells(engine, p.dimension)).below;
        if (count && !floor.is_air()) dust(avatar.position, p.dimension, floor, count, out);
    }
    if (!fresh && std::ranges::any_of(tick.injuries, [](const auto& injury) {
            return static_cast<Harm>(injury.flags & 255) == Harm::fall && (injury.flags & (hurt_event::fresh | hurt_event::sound_only)) &&
                   !(injury.flags & hurt_event::blocked);
        })) floor_sound(engine, avatar.position, p.dimension, server::Wire::SoundCategory::player, out, &p);
    if (!fresh && avatar.stride.next != a.previous->stride.next && !life.dead) footstep(p, avatar, engine, out);
    if (tick.sprint_hit) client.sprinting = false;
    const bool shown_sprint = a.effects_before_attack ? (a.data.flags.value_or(0) & 8) != 0 : client.sprinting;
    auto data = describe(p, fresh ? avatar : *a.previous, a, shown_sprint);
    data.score = inventory.profile.score;
    // Perched bodies have no actor turns. Build their complete network NBT
    // once on attachment, then share the immutable packet field with viewers.
    for (unsigned i = 0; i < 2; ++i) {
        auto& field = i ? data.right_shoulder : data.left_shoulder;
        const auto& last = i ? a.data.right_shoulder : a.data.left_shoulder;
        const auto* bird = inventory.on_shoulder(i == 1);
        if (!bird) {
            field.emplace();
            a.shoulder_ids[i] = {};
            continue;
        }
        const std::array identity{bird->uuid.high, bird->uuid.low};
        if (!fresh && last && *last && a.shoulder_ids[i] == identity) {
            field = last;
            continue;
        }
        const auto* name = i ? "ShoulderEntityRight" : "ShoulderEntityLeft";
        const auto root = player_data_source(inventory, avatar.held, true, name, tables_, wire_);
        if (!root || !root->find(name)) {
            // An empty shoulder is the one state a viewer can be left with.
            if (!config_.presentation_fault) throw std::logic_error("cannot encode player shoulder");
            report_fault("cannot encode player shoulder", "a player's state");
            field.emplace();
            continue;
        }
        protocol::Writer out_tag;
        protocol::nbt::write_network(out_tag, *root->find(name));
        field.emplace(std::make_shared<const protocol::Bytes>(out_tag.bytes()));
        a.shoulder_ids[i] = identity;
    }
    if (rescued && !life.dead) {
        // The totem reports one health before the first regeneration
        // pulse. Its absorption is already visible on that same body.
        data.health = 1.f;
        data.absorption = life.absorption;
    }
    if (avatar.sleeping_at) {
        const auto head = *avatar.sleeping_at;
        data.pose = 2;
        data.sleeping_at.emplace().emplace(head.x, head.y, head.z);
        a.forced_pose = 0;
    } else if (!fresh && a.previous->sleeping_at) {
        data.pose = 0;
        data.sleeping_at.emplace();
        a.forced_pose = 0;
    } else if (avatar.game_mode != 3 && !a.flying && !life.dead) {
        // A low ceiling detected during this tick changes the next
        // entity update. A shift input can change the pose immediately.
        if (a.forced_pose) data.pose = a.forced_pose;
        a.forced_pose = player::forced_pose(avatar.position, [&](BlockPos cell) -> std::span<const registry::Box> {
            const auto state = engine.block(p.dimension, cell);
            if (!state) return {};
            return physics::collision_boxes(*state, cell, bundle_);
        }, player::scale(life));
    } else a.forced_pose = 0;
    // The burning flag follows health. Fire from a direct attack reaches
    // the player in the same update as that attack's delayed health.
    a.burning = (early_lava ? life : previous).fire_ticks > 0;
    if (!fresh) data.flags = (*data.flags & ~1) | (a.data.flags.value_or(0) & 1);
    if (a.previous && avatar.game_mode != a.previous->game_mode) {
        const auto invisible = avatar.game_mode == 3 ? 0x20 : 0;
        data.flags = (*data.flags & ~0x20) | invisible | (living::amplifier(life, effects::id("invisibility").value()) ? 0x20 : 0);
    }
    if (fresh && a.returning) {
        data.particles.emplace();
        data.ambient = false;
    }
    const bool repeat = std::exchange(a.repeat_particles, !fresh && (periodic || !changes.empty()));
    if (bundle_.rules->id == portal_rules && a.released && !a.fruit) {
        if (a.use || fresh) a.released.reset();
        else data.living = a.released;
    }
    if (avatar.glide) {
        data.flags = static_cast<std::uint8_t>(*data.flags | 0x80);
        if (!life.dead && !avatar.sleeping_at) data.pose = 1;
    }
    // The ordered launch cue follows this update. A cue already delivered
    // while frozen must not delay the pose again on thaw.
    const bool entered_spin = tick.spin_launch && !tick.spin_announced;
    a.spin_turns = avatar.spin_ticks;
    if (a.spin_turns || entered_spin) {
        data.living = static_cast<std::uint8_t>(data.living.value_or(0) | 4);
        if (!entered_spin && !life.dead && !avatar.sleeping_at) data.pose = 4;
    }
    if (!a.glide_replies.empty()) {
        // A takeoff request and a boost can share an input batch. Publish
        // the flags and then the pose only after the rocket's birth bundle.
        if (a.glide_replies.back().active != avatar.glide.has_value())
            a.glide_replies.push_back({avatar.glide.has_value()});
        a.glide_replies.back().pose = a.data.pose != data.pose;
        a.data.flags = data.flags;
        a.data.pose = data.pose;
    }
    // Releasing use comes after vitals and before inventory slots.
    if (!fresh && data.living != a.data.living && !(data.living.value_or(0) & 1) &&
        !(a.data.living.value_or(0) & 4))
        a.released = a.data.living = data.living;
    if (auto d = difference(fresh ? initial() : a.data, data, repeat)) {
        if (respawn) a.respawn_data.push_back(wire_.player_data(p.number, *d));
        else out.send(p.id, wire_.player_data(p.number, *d));
        viewers([&](auto id, int n) { out.send(id, wire_.player_data(n, *d)); });
    }
    a.data = std::move(data);
    if (after_air && tick.rescues.empty()) bubbles();
    if (after_metadata)
        for (const auto& injury : tick.injuries) avatar_damage(p, avatar.position, injury.flags, injury.cell, out, injury.cauldron);

    equip slots;
    const ItemStack hidden{};
    static const auto shield = items::by_name("minecraft:shield").value();
    const bool swapped = a.equipment[0] != a.equipment[1] && avatar.game_mode != 3 &&
                         inventory.slots[offhand_slot] == a.equipment[0] &&
                         inventory.slots[hotbar_first + avatar.held] == a.equipment[1];
    std::vector<std::string_view> replaced, enchanted_slots;
    const auto worn = std::exchange(a.worn_slots, 0);
    for (std::uint8_t i = 0; i < a.equipment.size(); ++i) {
        auto& last = a.equipment[i];
        const auto slot = static_cast<equipment::Slot>(i);
        const auto& item = avatar.game_mode == 3 ? hidden : inventory.slots[equipment::inventory_slot(slot, avatar.held)];
        const bool changed = last != item;
        if (!changed && !(worn & (1u << i))) continue;
        if (changed && tick.wear && !last.empty() && (item.empty() || item.item == last.item)) {
            // Show wear after the strike. Re-evaluate unchanged item
            // modifiers on the following tick, after sprint ends.
            a.worn_slots |= 1u << i;
            const bool ordered_break = i < 2 &&
                (tick.ordered_breaks & (1u << (equipment::inventory_slot(slot, avatar.held) - hotbar_first)));
            if (item.empty() && !life.dead && !ordered_break) {
                const auto event = static_cast<std::int8_t>(47 + (i < 2 ? i : 7 - i));
                out.send(p.id, wire_.entity_event(p.number, event));
                viewers([&](auto id, int n) { out.send(id, wire_.entity_event(n, event)); });
            }
            a.pending_wear.emplace_back(i, stack(item));
            last = item;
            continue;
        }
        enchanted_slots.push_back(equipment::slot_name(slot));
        if (slot == equipment::Slot::mainhand) {
            if (last.item != item.item) a.charge = 0;
            replaced.push_back("base_attack_speed");
        }
        if (slot >= equipment::Slot::feet)
            replaced.push_back(equipment::armor_modifier(slot));
        if (!changed) continue;
        if (!fresh && a.previous->game_mode != 3 && !item.empty()) {
            const auto index = equipment::inventory_slot(slot, avatar.held);
            // Ordered delivery plays every accepted swap, even when a
            // second use restores the starting equipment in this frame.
            const bool ordered = tick.dispensed[index] || std::ranges::any_of(a.equipment_uses, [&](const auto& action) {
                const auto& use = action.second;
                return use.confirmed && use.target == index && use.worn() == item;
            });
            if (!ordered && slot == equipment::Slot::offhand && item.item == shield && !tick.hand_swap &&
                (item.item != last.item || tick.placed[index])) sound(Sound::equip_generic);
            const auto* piece = equipment::wearable(item.item);
            if (!ordered && piece && slot == piece->slot && (last.item != item.item || last.components != item.components || tick.placed[index])) {
                const auto effect = static_cast<Sound>(static_cast<unsigned>(Sound::equip_generic) + static_cast<unsigned>(piece->sound));
                sound(effect);
            }
        }
        if (!swapped || i > 1) slots.emplace_back(i, stack(item));
        last = item;
    }
    // These two protocol 772 slots are visible to trackers but have no
    // matching window coordinates. Never treat them as crafting inputs.
    for (std::uint8_t i = 0; i < a.extra_equipment.size(); ++i) {
        auto& last = a.extra_equipment[i];
        const auto& item = avatar.game_mode == 3 ? hidden : inventory.extra_equipment[i];
        if (item == last) continue;
        slots.emplace_back(6 + i, stack(item));
        last = item;
    }
    a.swapped = swapped;
    // Before protocol 772 a lava hit updates other players' armor views
    // before the burning flag and the impact.
    if (early_lava && !slots.empty() && !life.dead) {
        viewers([&](auto id, int n) { out.send(id, wire_.set_equipment(n, slots)); });
        slots.clear();
    }
    a.changed_equipment = std::move(slots);

    // On re-entry the server first sends learned attributes with active
    // effects. Reach and equipment are applied after the player appears.
    const auto attributes_now = [&] {
        if (!fresh || !a.returning)
            return player::attributes(inventory, config_.data ? config_.data->game.get() : nullptr);
        PlayerInventory base{};
        base.avatar = avatar;
        base.avatar->game_mode = 0;
        return player::attributes(base);
    };
    auto attrs = attributes_now();
    if (client.sprinting != avatar.sprinting) {
        auto& speed = attrs[static_cast<unsigned>(Attribute::movement_speed)].modifiers;
        if (client.sprinting) speed.push_back(attributes::sprinting);
        else std::erase(speed, attributes::sprinting);
    }
    a.changed = std::exchange(a.next_attributes, {});
    // A reduced health cap must reach the player before the vitals it
    // clamped. Other delayed changes keep their end-of-tick ordering.
    if (!fresh && client.health && std::get<0>(*client.health) > life.health &&
        std::ranges::find(a.changed, Attribute::max_health, &attributes::Instance::attribute) != a.changed.end()) {
        out.send(p.id, wire_.update_attributes(p.number, a.changed));
        viewers([&](auto id, int n) { out.send(id, wire_.update_attributes(n, a.changed)); });
        a.changed.clear();
    }
    for (std::size_t i = 0; i < attrs.size(); ++i) {
        auto& prop = attrs[i];
        const auto type = prop.attribute;
        if (!attributes::synced(type)) continue;
        const bool reach = type == Attribute::block_interaction_range || type == Attribute::entity_interaction_range;
        auto& old = a.attributes[i].modifiers;
        // Unchanged modifiers keep their insertion order. Renewed effects
        // are removed and appended even for the same amplifier.
        bool refreshed = std::erase_if(old, [&](const auto& mod) {
            if (std::ranges::find(replaced, mod.id) != replaced.end()) return true;
            const auto suffix = mod.id.rfind('/');
            return suffix != std::string_view::npos &&
                   std::ranges::find(enchanted_slots, std::string_view(mod.id).substr(suffix + 1)) != enchanted_slots.end();
        }) != 0;
        for (auto id : changes) {
            const auto effect = attributes::effect_modifier(id, 0);
            if (!effect || effect->attribute != type) continue;
            refreshed = true;
            std::erase_if(old, [&](const auto& m) { return m.id == effect->modifier.id; });
        }
        if (!fresh && old.size() && prop.modifiers.size() > 1) {
            const auto rank = [&](const auto& mod) { return std::ranges::find(old, mod) - old.begin(); };
            std::stable_sort(prop.modifiers.begin(), prop.modifiers.end(), [&](const auto& x, const auto& y) { return rank(x) < rank(y); });
        }
        if (type == Attribute::oxygen_bonus && life.air < previous.air && !a.known.contains(type)) refreshed = true;
        // At full frost the speed modifier is refreshed every other tick.
        if (type == Attribute::movement_speed && life.frozen_ticks == damage::frozen_max && life.ticks_alive % 2 == 0)
            refreshed = true;
        const bool known = reach || type == Attribute::movement_speed || a.known.contains(type);
        if (fresh ? (known || !prop.modifiers.empty()) :
                    refreshed || prop.modifiers != old) {
            a.known.insert(type);
            (fresh ? a.changed : a.next_attributes).push_back(prop);
        }
    }
    if (fresh && a.returning && !a.changed.empty()) {
        if (respawn) a.respawn_attributes = wire_.update_attributes(p.number, a.changed);
        else out.send(p.id, wire_.update_attributes(p.number, a.changed));
    }
    a.attributes = std::move(attrs);
    a.previous = avatar;
}
} // namespace circuit::view
