// SPDX-License-Identifier: AGPL-3.0-only
#include "wire_ids.hpp"
#include <circuit/contracts/conduit_event.hpp>
#include <circuit/contracts/trial_event.hpp>
#include <circuit/gameplay/conduit.hpp>
#include <circuit/gameplay/vibration.hpp>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace circuit::server {
namespace {
using namespace contracts;
namespace sensor = gameplay::vibration;

bool valid_pos(BlockPos pos) {
    return within_border(pos) && pos.y >= -2048 && pos.y < 2048;
}

gameplay::BlockState sensor_state(std::uint64_t value, bool tendril = false) {
    const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(value));
    if (value > UINT32_MAX || !state || !(tendril ? sensor::shrieker(*state) : sensor::sensor(*state)))
        throw std::invalid_argument("invalid vibration listener");
    return *state;
}
} // namespace

Bytes Wire::trial_sound(const TraceRecord& e, std::int64_t seed) const {
    if (e.kind == TraceKind::ominous_item_appears || e.kind == TraceKind::ominous_item_ready) {
        const bool ready = e.kind == TraceKind::ominous_item_ready;
        // Sound coordinates use signed eighths of a block, even when the
        // holder is outside the range of a packed block position.
        const auto y = std::int64_t(e.pos.y) * 8 + 4;
        const bool position = ready ? within_border(e.pos) && std::in_range<std::int32_t>(y) : valid_pos(e.pos);
        if (!trial_event::item(e) || !position) throw std::invalid_argument("invalid ominous item sound");
        const auto pitch = ready ? 1.f : std::bit_cast<float>(static_cast<std::uint32_t>(e.b));
        const auto holder = (protocol_ == 772 ? 725 : 704) + (ready ? 0 : 2);
        protocol::Writer w;
        w.varint(holder).varint(ready ? 6 : 4).i32(e.pos.x * 8 + 4).i32(static_cast<std::int32_t>(y))
            .i32(e.pos.z * 8 + 4).f32(1.f).f32(pitch).i64(seed);
        return packet(id_->sound, w);
    }
    if (!trial_event::sound(e) || !valid_pos(e.pos)) throw std::invalid_argument("invalid trial sound");
    using enum trial_event::Sound;
    const bool modern = protocol_ == 772;
    int holder{};
    switch (static_cast<trial_event::Sound>(e.a)) {
    case cage_open: holder = modern ? 732 : 711; break;
    case cage_close: holder = modern ? 733 : 712; break;
    case unlock: holder = modern ? 1527 : 1486; break;
    case bad_key: holder = modern ? 1528 : 1487; break;
    case rewarded: holder = modern ? 1524 : 1483; break;
    case vault_open: holder = modern ? 1529 : 1488; break;
    case vault_eject: holder = modern ? 1523 : 1482; break;
    case vault_close: holder = modern ? 1521 : 1480; break;
    }
    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.b));
    protocol::Writer w;
    w.varint(holder).varint(4).i32(e.pos.x * 8 + 4).i32(e.pos.y * 8 + 4).i32(e.pos.z * 8 + 4)
        .f32(1.f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}

Bytes Wire::conduit_sound(const TraceRecord& e, std::int64_t seed) const {
    const bool place = e.kind == TraceKind::conduit_place;
    Vec3 at{};
    int holder{};
    if (place) {
        const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.a));
        if (e.key.phase != Phase::commands || e.a > UINT32_MAX || !state || !gameplay::conduit::block(*state) ||
            !(e.b || e.c) || !valid_pos(e.pos))
            throw std::invalid_argument("invalid conduit placement");
        at = {e.pos.x + .5, e.pos.y + .5, e.pos.z + .5};
        holder = protocol_ == 769 ? 1407 : 1448;
    } else {
        if (!conduit_event::sound(e)) throw std::invalid_argument("invalid conduit sound");
        at = contact_position::origin(e);
        holder = (protocol_ == 769 ? 336 : 338) + std::to_underlying(conduit_event::action(e));
    }
    protocol::Writer w;
    w.varint(holder).varint(4).i32(static_cast<std::int32_t>(8 * at.x))
        .i32(static_cast<std::int32_t>(8 * at.y)).i32(static_cast<std::int32_t>(8 * at.z))
        .f32(1.f).f32(place ? .8f : 1.f).i64(seed);
    return packet(id_->sound, w);
}

Bytes Wire::vibration(const TraceRecord& source, const TraceRecord& travel) const {
    const auto pos = source.pos;
    const Vec3 from{bits_double(source.a), bits_double(source.b), bits_double(source.c)};
    auto prior = travel.key;
    if (source.kind != TraceKind::vibration_source || travel.kind != TraceKind::vibration_travel ||
        source.key.phase != Phase::block_entities || !prior.seq || source.dimension != travel.dimension ||
        pos != travel.pos || !valid_pos(pos) || !within_border(from) || from.y < -4096 || from.y >= 4096 ||
        travel.c > 15) throw std::invalid_argument("invalid vibration path");
    --prior.seq;
    const auto state = sensor_state(travel.a, !travel.c);
    // Selection requires an inactive sensor. The same listener can change
    // phase before its block entity emits the particle for that selection.
    if (source.key != prior || travel.b > (sensor::calibrated(state) ? 16U : 8U))
        throw std::invalid_argument("invalid vibration travel");

    protocol::Writer w;
    w.boolean(false).boolean(false).f64(from.x).f64(from.y).f64(from.z)
        .f32(0).f32(0).f32(0).f32(0).i32(1).varint(protocol_ == 769 ? 46 : 47)
        .varint(0).position({pos.x, pos.y, pos.z}).varint(static_cast<std::int32_t>(travel.b));
    return packet(id_->level_particles, w);
}

Bytes Wire::sculk_souls(BlockPos p) const {
    if (!valid_pos(p)) throw std::invalid_argument("invalid sculk particle position");
    protocol::Writer w;
    w.boolean(false).boolean(false).f64(p.x + .5).f64(p.y + 1.15).f64(p.z + .5)
        .f32(.2f).f32(0).f32(.2f).f32(0).i32(2).varint(protocol_ == 769 ? 35 : 36);
    return packet(id_->level_particles, w);
}

Bytes Wire::catalyst_effect(const TraceRecord& e, std::int64_t seed) const {
    const auto p = e.pos;
    if (!valid_pos(p) || e.c) throw std::invalid_argument("invalid sculk effect");
    if (e.kind == TraceKind::sculk_charge) {
        if (e.key.phase != Phase::block_entities || e.a > 32000 || e.b > 63 || (!e.a && e.b))
            throw std::invalid_argument("invalid sculk charge");
        const auto intensity = e.a ? 1 + static_cast<int>(std::log(e.a + 1.) / 2.3) : 0;
        return level_event(3006, {p.x,p.y,p.z}, (intensity << 6) | static_cast<int>(e.b));
    }
    const auto bloom = e.kind == TraceKind::catalyst_bloom;
    const auto pitch = bloom ? std::bit_cast<float>(static_cast<std::uint32_t>(e.a)) : 1.f;
    if (e.b || (bloom ? e.a > UINT32_MAX || !std::isfinite(pitch) || pitch < .6f || pitch > 1.f
                     : e.kind != TraceKind::sculk_spread || e.key.phase != Phase::block_entities || e.a))
        throw std::invalid_argument("invalid catalyst sound");
    const auto holder = (protocol_ == 769 ? 1222 : 1262) + (bloom ? 7 : 0);
    protocol::Writer w;
    w.varint(holder).varint(4).i32(p.x * 8 + 4).i32(p.y * 8 + 4).i32(p.z * 8 + 4)
        .f32(bloom ? 2.f : 1.f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}

Bytes Wire::sensor_sound(const TraceRecord& e, std::int64_t seed) const {
    const auto pos = e.pos;
    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.b));
    // A warning originates up to ten blocks beyond the shrieker, even
    // if the player is at the edge of the playable region.
    const bool offset = e.kind == TraceKind::shrieker_warning &&
        pos.x >= -world_border - 10 && pos.x < world_border + 10 &&
        pos.z >= -world_border - 10 && pos.z < world_border + 10 &&
        pos.y >= -2058 && pos.y < 2058;
    if ((!valid_pos(pos) && !offset) || e.b > UINT32_MAX || !std::isfinite(pitch))
        throw std::invalid_argument("invalid vibration sound");
    if (e.kind == TraceKind::shrieker_warning) {
        if (!e.a || e.a > 4 || e.b || e.c) throw std::invalid_argument("invalid shrieker warning");
        // The final warning is the lower, failed emergence cue.
        const auto holder = (protocol_ == 769 ? 1545 : 1586) + static_cast<int>(e.a % 4);
        protocol::Writer w;
        w.varint(holder).varint(5).i32(pos.x * 8).i32(pos.y * 8).i32(pos.z * 8)
            .f32(5.f).f32(1.f).i64(seed);
        return packet(id_->sound, w);
    }
    int holder{};
    if (e.kind == TraceKind::sensor_click) {
        const auto shape = sensor::read(sensor_state(e.a));
        if (e.c > 1 || shape.wet || pitch < .8f || pitch > 1.f ||
            shape.stage != (e.c ? sensor::Stage::active : sensor::Stage::inactive) ||
            e.key.phase != (e.c ? Phase::block_entities : Phase::block_ticks))
            throw std::invalid_argument("invalid sensor click");
        holder = (protocol_ == 769 ? 1235 : 1275) + int(!e.c);
    } else if (e.kind == TraceKind::vibration_resonance && e.key.phase == Phase::block_entities && !e.c &&
               e.a && e.a <= 15 && sensor::resonance_pitch[e.a - 1] == pitch) {
        holder = 35;
    } else throw std::invalid_argument("invalid resonance");
    protocol::Writer w;
    w.varint(holder).varint(4).i32(pos.x * 8 + 4).i32(pos.y * 8 + 4).i32(pos.z * 8 + 4)
        .f32(1.f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
} // namespace circuit::server
