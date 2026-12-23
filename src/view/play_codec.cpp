// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/commands.hpp>
#include "effect_options.hpp"
#include "limits.hpp"
#include "wire_ids.hpp"
#include <circuit/contracts/equippable.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <stdexcept>

namespace circuit::server {
using protocol::Bound;
using protocol::CodecError;
using protocol::State;
using protocol::Writer;
namespace nbt = protocol::nbt;

namespace {
std::string_view dimension_key(contracts::DimensionId dimension) {
    if (!contracts::valid_dimension(static_cast<std::uint8_t>(dimension)))
        throw std::invalid_argument("invalid world dimension");
    return contracts::dimension_name(dimension);
}

// The dimension type is a registry index. The world key is a separate
// field, even when the client already knows the pack.
void spawn_info(Writer& w, const Wire::JoinGame& j) {
    if (j.dimension_type < 0 || j.game_mode > 3 || j.previous_game_mode < -1 || j.previous_game_mode > 3 ||
        j.portal_cooldown < 0)
        throw std::invalid_argument("invalid player spawn information");
    w.varint(j.dimension_type).string(dimension_key(j.dimension));
    w.i64(j.hashed_seed);
    w.u8(j.game_mode).i8(j.previous_game_mode);
    w.boolean(false).boolean(j.flat); // debug, flat
    w.boolean(j.last_death.has_value());
    if (const auto& death = j.last_death) {
        const auto pos = death->position;
        const WirePosition packed{pos.x, pos.y, pos.z};
        if (!protocol::packable(packed)) throw std::invalid_argument("invalid death location");
        w.string(dimension_key(death->dimension)).position(packed);
    }
    w.varint(j.portal_cooldown);
    w.varint(j.sea_level);
}
} // namespace

Bytes Wire::join_game(const JoinGame& j) const {
    Writer w;
    w.i32(j.entity_id).boolean(false);           // hardcore
    if (j.dimensions.empty() || j.dimensions.size() > contracts::dimension_count ||
        std::ranges::find(j.dimensions, j.dimension) == j.dimensions.end())
        throw std::invalid_argument("login requires the current world in its dimension list");
    w.varint(static_cast<std::int32_t>(j.dimensions.size()));
    std::array<bool, contracts::dimension_count> seen{};
    for (auto dimension : j.dimensions) {
        const auto key = dimension_key(dimension);
        auto& known = seen[static_cast<std::size_t>(dimension)];
        if (known) throw std::invalid_argument("duplicate world dimension");
        known = true;
        w.string(key);
    }
    w.varint(j.max_players).varint(j.view_distance).varint(j.simulation_distance);
    w.boolean(false).boolean(true).boolean(false); // reduced debug info, respawn screen, limited crafting
    spawn_info(w, j);
    w.boolean(false);                            // enforces secure chat
    return packet(id_->login, w);
}
Bytes Wire::respawn(const JoinGame& j) const {
    Writer w;
    spawn_info(w, j);
    if (j.keep_data > 3) throw std::invalid_argument("invalid respawn data mask");
    w.u8(j.keep_data);
    return packet(id_->respawn, w);
}
Bytes Wire::combat_enter() const {
    Writer w;
    return packet(ids().id(State::play, Bound::clientbound, "player_combat_enter"), w);
}
Bytes Wire::combat_end(std::int32_t elapsed_ticks) const {
    if (elapsed_ticks < 0) throw std::invalid_argument("negative combat duration");
    Writer w;
    w.varint(elapsed_ticks);
    return packet(ids().id(State::play, Bound::clientbound, "player_combat_end"), w);
}
Bytes Wire::combat_kill(std::int32_t entity_id, const nbt::Tag& message) const {
    Writer w;
    w.varint(entity_id);
    nbt::write_network(w, message);
    return packet(id_->combat_kill, w);
}
Bytes Wire::damage_event(std::int32_t entity_id, std::int32_t damage_type, std::int32_t cause, std::int32_t direct,
                         std::optional<Vec3> source) const {
    // Entity ids plus one (0 for none). A block source carries its center.
    Writer w;
    w.varint(entity_id).varint(damage_type).varint(cause + 1).varint(direct + 1).boolean(source.has_value());
    if (source) w.f64(source->x).f64(source->y).f64(source->z);
    return packet(id_->damage_event, w);
}
Bytes Wire::hurt_animation(std::int32_t entity_id, float angle) const {
    return packet(id_->hurt_animation, Writer().varint(entity_id).f32(angle));
}
Bytes Wire::particles(Particle particle, Vec3 at, Vec3 offset, float speed, std::int32_t count) const {
    // Particle type ids of each protocol (PrismarineJS minecraft-data
    // particles.json, MIT; client/combat: damage_indicator and sweep_attack
    // as both official servers send them). Neither long-distance nor always
    // shown. The mud splash carries no options either.
    const bool v772 = protocol_ >= 772;
    const std::int32_t id = particle == Particle::damage_indicator ? 6 :
                            particle == Particle::splash ? (v772 ? 67 : 66) : (v772 ? 64 : 63);
    Writer w;
    w.boolean(false).boolean(false).f64(at.x).f64(at.y).f64(at.z).f32(static_cast<float>(offset.x)).f32(static_cast<float>(offset.y))
        .f32(static_cast<float>(offset.z)).f32(speed).i32(count).varint(id);
    return packet(id_->level_particles, w);
}
Bytes Wire::landing_particles(Vec3 at, std::int32_t state, std::int32_t count) const {
    if (state < 0 || count <= 0 || !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z))
        throw std::invalid_argument("invalid landing particles");
    Writer w;
    // Both releases use local block particles, zero spread and a state option.
    w.boolean(false).boolean(false).f64(at.x).f64(at.y).f64(at.z)
        .f32(0).f32(0).f32(0).f32(.15F).i32(count).varint(1).varint(state);
    return packet(id_->level_particles, w);
}
Bytes Wire::game_event(std::uint8_t event, float value) const { return packet(id_->game_event, Writer().u8(event).f32(value)); }
Bytes Wire::win_game() const { return game_event(4, 0); }
Bytes Wire::player_abilities(std::uint8_t flags, float flying_speed, float fov_modifier) const {
    return packet(id_->player_abilities, Writer().u8(flags).f32(flying_speed).f32(fov_modifier));
}
Bytes Wire::set_health(float health, std::int32_t food, float saturation) const {
    return packet(id_->set_health, Writer().f32(health).varint(food).f32(saturation));
}
Bytes Wire::set_held_slot(std::int32_t slot) const { return packet(id_->set_held_slot, Writer().varint(slot)); }
Bytes Wire::spawn_position(WirePosition pos, float angle) const {
    return packet(id_->spawn_position, Writer().position(pos).f32(angle));
}

Bytes Wire::server_data(std::string_view motd) const {
    const auto units = protocol::utf16_units(motd);
    if (!units || *units > protocol::max_string_units) throw std::invalid_argument("invalid server description");
    using nbt::Tag;
    Writer w;
    if (nbt::to_modified_utf8(motd).size() <= UINT16_MAX) {
        nbt::write_network(w, Tag::string(std::string(motd)));
    } else {
        // Either half of a 32,767-unit description fits in a single NBT
        // string, even with a supplementary character or a formatting pair
        // crossing the midpoint. Count only starts of validated scalars.
        std::size_t split = 0, seen = 0;
        bool code = false;
        for (; split < motd.size(); ++split) {
            const auto lead = static_cast<unsigned char>(motd[split]);
            if ((lead & 0xc0) == 0x80) continue;
            if (seen >= *units / 2 && !code) break;
            seen += lead >= 0xf0 ? 2 : 1;
            code = !code && motd.substr(split).starts_with("\xc2\xa7");
        }
        auto description = Tag::compound();
        description.set("text", Tag::string(std::string(motd.substr(0, split))));
        auto suffix = Tag::compound();
        suffix.set("text", Tag::string(std::string(motd.substr(split))));
        auto extra = Tag::list(nbt::TagType::compound);
        extra.push(std::move(suffix));
        description.set("extra", std::move(extra));
        nbt::write_network(w, description);
    }
    w.boolean(false); // no server icon
    return packet(id_->server_data, w);
}

Bytes Wire::initialize_border() const {
    Writer w;
    w.f64(0).f64(0).f64(59'999'968).f64(59'999'968);
    w.varlong(0).varint(29'999'984).varint(5).varint(15);
    return packet(id_->initialize_border, w);
}

Bytes Wire::ticking_state(float rate, bool frozen) const {
    return packet(id_->ticking_state, Writer().f32(rate).boolean(frozen));
}

Bytes Wire::ticking_step(std::int32_t steps) const {
    return packet(id_->ticking_step, Writer().varint(steps));
}


Bytes Wire::set_time(std::int64_t world_age, std::int64_t time_of_day, bool advancing) const {
    return packet(id_->set_time, Writer().i64(world_age).i64(time_of_day).boolean(advancing));
}
void Wire::chunk_center(Writer& w, std::int32_t x, std::int32_t z) const {
    w.varint(id_->chunk_center).varint(x).varint(z);
}
Bytes Wire::chunk_center(std::int32_t x, std::int32_t z) const {
    Writer w;
    chunk_center(w, x, z);
    return w.take();
}
Bytes Wire::chunk_batch_start() const { return packet(id_->chunk_batch_start, Writer()); }
void Wire::chunk_batch_finished(Writer& w, std::int32_t count) const {
    w.varint(id_->chunk_batch_finished).varint(count);
}
Bytes Wire::chunk_batch_finished(std::int32_t count) const {
    Writer w;
    chunk_batch_finished(w, count);
    return w.take();
}
void Wire::begin_chunk(Writer& out) const { out.varint(id_->level_chunk); }
void Wire::begin_light(Writer& out, std::int32_t x, std::int32_t z) const {
    out.varint(id_->light_update).varint(x).varint(z);
}
Bytes Wire::chunk(Bytes fields) const {
    Writer out;
    begin_chunk(out);
    return out.raw(fields).take();
}
Bytes Wire::light_update(std::int32_t x, std::int32_t z, Bytes light) const {
    Writer out;
    begin_light(out, x, z);
    return out.raw(light).take();
}
Bytes Wire::forget_chunk(std::int32_t x, std::int32_t z) const { return packet(id_->forget_chunk, Writer().i32(z).i32(x)); }
void Wire::block_update(Writer& w, WirePosition pos, std::int32_t state) const {
    w.varint(id_->block_update).position(pos).varint(state);
}
Bytes Wire::block_update(WirePosition pos, std::int32_t state) const {
    Writer w;
    block_update(w, pos, state);
    return w.take();
}
Bytes Wire::map_item_data(std::int32_t map, std::uint8_t scale, bool locked, std::optional<std::span<const gameplay::MapMarker>> markers,
                          const MapPatch& patch) const {
    Writer w;
    w.varint(map).u8(scale).boolean(locked).boolean(markers.has_value());
    if (markers) {
        w.varint(static_cast<std::int32_t>(markers->size()));
        for (const auto& m : *markers)
            w.varint(m.type).u8(static_cast<std::uint8_t>(m.x)).u8(static_cast<std::uint8_t>(m.z)).u8(m.direction).boolean(false);
    }
    w.u8(patch.columns);
    if (patch.columns > 0) {
        w.u8(patch.rows).u8(patch.x).u8(patch.z);
        w.prefixed_bytes(std::as_bytes(std::span(patch.colors)));
    }
    return packet(id_->map_item_data, w);
}

void Wire::block_event(Writer& w, WirePosition pos, std::uint8_t event, std::uint8_t param, std::int32_t block) const {
    w.varint(id_->block_event).position(pos).u8(event).u8(param).varint(block);
}
Bytes Wire::block_event(WirePosition pos, std::uint8_t event, std::uint8_t param, std::int32_t block) const {
    Writer w;
    block_event(w, pos, event, param, block);
    return w.take();
}
void Wire::level_event(Writer& w, std::int32_t event, WirePosition pos, std::int32_t data, bool global) const {
    w.varint(id_->level_event).i32(event).position(pos).i32(data).boolean(global);
}
Bytes Wire::level_event(std::int32_t event, WirePosition pos, std::int32_t data, bool global) const {
    Writer w;
    level_event(w, event, pos, data, global);
    return w.take();
}
void Wire::block_changed_ack(Writer& w, std::int32_t sequence) const {
    w.varint(id_->block_changed_ack).varint(sequence);
}
Bytes Wire::block_changed_ack(std::int32_t sequence) const {
    Writer w;
    block_changed_ack(w, sequence);
    return w.take();
}
Bytes Wire::player_rotation(float yaw, float pitch) const {
    return packet(id_->player_rotation, Writer().f32(yaw).f32(pitch));
}
Bytes Wire::player_look_at(Vec3 point, std::optional<std::int32_t> entity, bool eyes) const {
    Writer w;
    w.varint(0).f64(point.x).f64(point.y).f64(point.z).boolean(entity.has_value());
    if (entity) w.varint(*entity).varint(eyes ? 1 : 0);
    return packet(id_->player_look_at, w);
}
Bytes Wire::player_position(std::int32_t teleport_id, Vec3 pos, float yaw, float pitch,
                            std::uint32_t relative, Vec3 delta) const {
    if (relative > 0x1ff) throw std::invalid_argument("invalid teleport flags");
    Writer w;
    w.varint(teleport_id).f64(pos.x).f64(pos.y).f64(pos.z).f64(delta.x).f64(delta.y).f64(delta.z)
        .f32(yaw).f32(pitch).i32(static_cast<std::int32_t>(relative));
    return packet(id_->player_position, w);
}
void Wire::keep_alive(Writer& w, std::int64_t id) const {
    w.varint(id_->keep_alive).i64(id);
}
Bytes Wire::keep_alive(std::int64_t id) const {
    Writer w;
    keep_alive(w, id);
    return w.take();
}
Bytes Wire::system_chat(const nbt::Tag& text, bool overlay) const {
    Writer w;
    nbt::write_network(w, text);
    w.boolean(overlay);
    return packet(id_->system_chat, w);
}
Bytes Wire::player_chat(Uuid sender, std::string_view text, const nbt::Tag& display_name,
                        std::int64_t timestamp_ms, std::int32_t global_index) const {
    Writer w;
    if (protocol_ == 772) w.varint(global_index);
    w.uuid(sender).varint(0).boolean(false); // no signed session index or signature
    w.string(text, 256).i64(timestamp_ms).i64(0);
    w.varint(0).boolean(false).varint(0); // no prior signatures, extra content or filter
    // Both registry layouts start chat_type with minecraft:chat.
    w.varint(1); // encoded holder is the registry index plus one
    nbt::write_network(w, display_name);
    w.boolean(false); // no target
    return packet(id_->player_chat, w);
}
Bytes Wire::play_named_sound(std::string_view name, std::uint8_t source, Vec3 at,
                             float volume, float pitch, std::int64_t seed) const {
    if (!protocol::valid_identifier(name) || source >= effect_data::sources(protocol_).size() ||
        !std::isfinite(volume) || volume < 0 || !(pitch >= 0 && pitch <= 2))
        throw std::invalid_argument("invalid sound parameters");
    const auto fixed = [](double x) {
        if (!std::isfinite(x)) throw std::invalid_argument("invalid sound position");
        return static_cast<std::int32_t>(std::clamp(x * 8, double(INT32_MIN), double(INT32_MAX)));
    };
    Writer w;
    w.varint(0).string(name).boolean(false).varint(source)
        .i32(fixed(at.x)).i32(fixed(at.y)).i32(fixed(at.z)).f32(volume).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}

Bytes Wire::stop_sound(std::optional<std::uint8_t> source, std::string_view name) const {
    if ((!name.empty() && !protocol::valid_identifier(name)) ||
        (source && *source >= effect_data::sources(protocol_).size()))
        throw std::invalid_argument("invalid sound filter");
    Writer w;
    w.u8((source ? 1 : 0) | (name.empty() ? 0 : 2));
    if (source) w.varint(*source);
    if (!name.empty()) w.string(name);
    return packet(ids().id(State::play, Bound::clientbound, "stop_sound"), w);
}

Bytes Wire::simple_particle(std::string_view name, Vec3 at, Vec3 delta, float speed,
                            std::int32_t count, bool force) const {
    const auto id = effect_data::particle(protocol_, name);
    if (!id || !std::isfinite(speed) || speed < 0 || count < 0 ||
        !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z) ||
        !effect_data::delta_valid(delta)) throw std::invalid_argument("invalid simple particle parameters");
    Writer w;
    w.boolean(force).boolean(false).f64(at.x).f64(at.y).f64(at.z)
        .f32(static_cast<float>(delta.x)).f32(static_cast<float>(delta.y)).f32(static_cast<float>(delta.z))
        .f32(speed).i32(count).varint(*id);
    return packet(id_->level_particles, w);
}

Bytes Wire::command_chat(CommandChat kind, const nbt::Tag& text, const nbt::Tag& sender, const nbt::Tag* target) const {
    if ((kind == CommandChat::outgoing) != bool(target)) throw std::invalid_argument("command chat recipient");
    Writer w;
    nbt::write_network(w, text);
    // Each holder is one more than the entry in the synchronized chat registry.
    switch (kind) {
    case CommandChat::action: w.varint(2); break;
    case CommandChat::incoming: w.varint(3); break;
    case CommandChat::outgoing: w.varint(4); break;
    case CommandChat::announce: w.varint(5); break;
    default: throw std::invalid_argument("unsupported command chat kind");
    }
    nbt::write_network(w, sender);
    w.boolean(target != nullptr);
    if (target) nbt::write_network(w, *target);
    return packet(ids().id(State::play, Bound::clientbound, "disguised_chat"), w);
}
Bytes Wire::player_info_add(const std::vector<PlayerListEntry>& players, bool initialize) const {
    Writer w;
    constexpr auto basic = 0x01 | 0x04 | 0x08 | 0x10; // add player, game mode, listed, latency
    w.u8(initialize ? 0xff : basic);
    w.varint(static_cast<std::int32_t>(players.size()));
    for (const auto& p : players) {
        w.uuid(p.uuid).string(p.name, 16).varint(static_cast<std::int32_t>(p.properties.size()));
        for (const auto& prop : p.properties) {
            w.string(prop.name, 64).string(prop.value).boolean(prop.signature.has_value());
            if (prop.signature) w.string(*prop.signature, 1024);
        }
        if (initialize) w.boolean(false); // no signed chat session
        w.varint(p.game_mode).boolean(p.listed).varint(p.latency);
        if (initialize) w.boolean(false).varint(0).boolean(p.show_hat); // no custom display name, default order
    }
    return packet(id_->player_info_update, w);
}
Bytes Wire::player_info_hat(Uuid player, bool visible) const {
    return packet(id_->player_info_update, Writer().u8(0x80).varint(1).uuid(player).boolean(visible));
}
Bytes Wire::player_info_game_mode(Uuid player, std::int32_t game_mode) const {
    Writer w;
    w.u8(0x04).varint(1).uuid(player).varint(game_mode); // update game mode
    return packet(id_->player_info_update, w);
}
Bytes Wire::set_camera(std::int32_t entity) const { return packet(id_->set_camera, Writer().varint(entity)); }
Bytes Wire::cooldown(std::string_view group, std::int32_t ticks) const { return packet(id_->cooldown, Writer().string(group).varint(ticks)); }
Bytes Wire::set_equipment(std::int32_t entity, std::span<const std::pair<std::uint8_t, WireStack>> slots) const {
    Writer w;
    w.varint(entity);
    // Each slot with the top bit set while another follows.
    for (std::size_t k = 0; k < slots.size(); ++k) {
        w.u8(static_cast<std::uint8_t>(slots[k].first | (k + 1 < slots.size() ? 0x80 : 0)));
        slot(w, view::observed_stack(slots[k].second));
    }
    return packet(id_->set_equipment, w);
}
Bytes Wire::animate(std::int32_t entity, std::uint8_t animation) const { return packet(id_->animate, Writer().varint(entity).u8(animation)); }
namespace {
Writer waypoint_header(int id, Uuid subject, int operation) {
    if (id < 0) throw std::invalid_argument("player waypoints require protocol 772");
    Writer w;
    w.varint(id).varint(operation).boolean(true).uuid(subject).string("minecraft:default", 17).boolean(false);
    return w;
}
} // namespace

Bytes Wire::player_waypoint(Uuid subject, WirePosition block, bool update) const {
    auto w = waypoint_header(id_->waypoint, subject, update ? 2 : 0);
    return w.varint(1).varint(block.x).varint(block.y).varint(block.z).take();
}

Bytes Wire::chunk_waypoint(Uuid subject, std::int32_t x, std::int32_t z, bool update) const {
    auto w = waypoint_header(id_->waypoint, subject, update ? 2 : 0);
    return w.varint(2).varint(x).varint(z).take();
}

Bytes Wire::azimuth_waypoint(Uuid subject, float radians, bool update) const {
    if (!std::isfinite(radians)) throw std::invalid_argument("nonfinite waypoint azimuth");
    auto w = waypoint_header(id_->waypoint, subject, update ? 2 : 0);
    return w.varint(3).f32(radians).take();
}

Bytes Wire::untrack_player(Uuid subject) const {
    return waypoint_header(id_->waypoint, subject, 1).varint(0).take();
}

Bytes Wire::player_info_remove(const std::vector<Uuid>& players) const {
    Writer w;
    w.varint(static_cast<std::int32_t>(players.size()));
    for (const auto& u : players) w.uuid(u);
    return packet(id_->player_info_remove, w);
}
void Wire::spawn_entity(Writer& w, std::int32_t id, Uuid uuid, std::int32_t type, Vec3 pos, float pitch, float yaw, float head_yaw,
                         std::int32_t data, Vec3 velocity) const {
    // Velocity in 1/8000 blocks per tick, clamped as the target version does.
    const auto v = [](double d) { return static_cast<std::int16_t>(std::clamp(d, -3.9, 3.9) * 8000.0); };
    w.varint(id_->add_entity);
    w.varint(id).uuid(uuid).varint(type).f64(pos.x).f64(pos.y).f64(pos.z);
    w.angle(pitch).angle(yaw).angle(head_yaw).varint(data).i16(v(velocity.x)).i16(v(velocity.y)).i16(v(velocity.z));
}
Bytes Wire::spawn_entity(std::int32_t id, Uuid uuid, std::int32_t type, Vec3 pos, float pitch, float yaw, float head_yaw,
                         std::int32_t data, Vec3 velocity) const {
    Writer w;
    this->spawn_entity(w, id, uuid, type, pos, pitch, yaw, head_yaw, data, velocity);
    return w.take();
}
void Wire::take_item_entity(Writer& w, std::int32_t collected, std::int32_t collector, std::int32_t count) const {
    w.varint(id_->take_item_entity).varint(collected).varint(collector).varint(count);
}
Bytes Wire::take_item_entity(std::int32_t collected, std::int32_t collector, std::int32_t count) const {
    Writer w;
    take_item_entity(w, collected, collector, count);
    return w.take();
}
std::int32_t Wire::arrow_type(std::uint16_t ammunition) const {
    using namespace gameplay::items;
    const auto* tables = protocol::ContentTables::for_protocol(protocol_);
    if (!ammunition || ammunition == arrow || ammunition == tipped_arrow) return tables->entity_type("minecraft:arrow").value();
    if (ammunition == spectral_arrow) return tables->entity_type("minecraft:spectral_arrow").value();
    throw std::invalid_argument("not arrow ammunition");
}
Bytes Wire::arrow_metadata(std::int32_t id, const ArrowData& data) const {
    Writer w;
    w.varint(id);
    if (data.flags) w.u8(0).varint(0).u8(*data.flags);
    if (data.critical) w.u8(8).varint(0).u8(*data.critical ? 1 : 0);
    if (data.in_ground) w.u8(10).varint(8).boolean(*data.in_ground);
    if (data.color) w.u8(11).varint(1).varint(*data.color);
    return packet(id_->set_entity_data, w.u8(0xff));
}
void Wire::item_metadata(Writer& w, std::int32_t id, const WireStack& stack, bool no_gravity) const {
    w.varint(id_->set_entity_data);
    w.varint(id);
    if (no_gravity) w.u8(5).varint(8).boolean(true);
    w.u8(8).varint(7); // index 8 (item entity: item stack), type Slot
    slot(w, view::observed_stack(stack));
    w.u8(0xFF);
}
Bytes Wire::item_metadata(std::int32_t id, const WireStack& stack, bool no_gravity) const {
    Writer w;
    item_metadata(w, id, stack, no_gravity);
    return w.take();
}
Bytes Wire::experience_orb(std::int32_t id, Uuid uuid, std::int32_t type, Vec3 pos, std::int32_t value) const {
    // 1.21.4: the orb's own packet with its value as a short; 1.21.5 and
    // later: an entity with its value at data index 8 (a VarInt).
    if (id_->add_experience_orb >= 0) {
        Writer w;
        w.varint(id).f64(pos.x).f64(pos.y).f64(pos.z).i16(static_cast<std::int16_t>(std::clamp(value, -32768, 32767)));
        return packet(id_->add_experience_orb, w);
    }
    return spawn_entity(id, uuid, type, pos, 0, 0, 0, 0, {});
}
void Wire::orb_metadata(Writer& w, std::int32_t id, std::int32_t value) const {
    w.varint(id_->set_entity_data);
    w.varint(id);
    w.u8(8).varint(1).varint(value); // index 8 (experience orb: value), type VarInt
    w.u8(0xFF);
}
Bytes Wire::orb_metadata(std::int32_t id, std::int32_t value) const {
    Writer w;
    orb_metadata(w, id, value);
    return w.take();
}
bool Wire::orbs_are_entities() const noexcept { return id_->add_experience_orb < 0; }
Bytes Wire::set_experience(float progress, std::int32_t level, std::int32_t total) const {
    return packet(id_->set_experience, Writer().f32(progress).varint(level).varint(total));
}
void Wire::tnt_metadata(Writer& w, std::int32_t id, std::int32_t fuse) const {
    w.varint(id_->set_entity_data);
    w.varint(id);
    w.u8(8).varint(1).varint(fuse); // index 8 (primed TNT: fuse), type VarInt
    w.u8(0xFF);
}
Bytes Wire::tnt_metadata(std::int32_t id, std::int32_t fuse) const {
    Writer w;
    tnt_metadata(w, id, fuse);
    return w.take();
}
void Wire::explosion(Writer& w, Vec3 center, std::optional<Vec3> impulse) const {
    // The explosion_emitter particle (21 on both protocols) and the sound
    // entity.generic.explode by its registry id plus one (PrismarineJS
    // minecraft-data, MIT: 602 on 769, 615 on 772).
    const std::int32_t sound = protocol_ == 769 ? 602 : 615;
    w.varint(id_->explode);
    w.f64(center.x).f64(center.y).f64(center.z).boolean(impulse.has_value());
    if (impulse) w.f64(impulse->x).f64(impulse->y).f64(impulse->z);
    w.varint(21).varint(sound + 1);
}
Bytes Wire::explosion(Vec3 center, std::optional<Vec3> impulse) const {
    Writer w;
    explosion(w, center, impulse);
    return w.take();
}
void Wire::sound(Writer& w, contracts::SoundEvent sound, contracts::BlockPos at, float pitch, std::int64_t seed) const {
    // Sound event ids (PrismarineJS minecraft-data sounds.json, MIT, less
    // one: its lists number from 1; the beacon's the same on both protocols,
    // the lists agreeing up to cake candles), sent plus one.
    const bool v772 = protocol_ >= 772;
    std::int32_t id = 0;
    switch (sound) {
    case contracts::SoundEvent::beacon_activate: id = 140; break;
    case contracts::SoundEvent::beacon_ambient: id = 141; break;
    case contracts::SoundEvent::beacon_deactivate: id = 142; break;
    case contracts::SoundEvent::beacon_power_select: id = 143; break;
    case contracts::SoundEvent::flint_and_steel_use: id = v772 ? 558 : 545; break;
    case contracts::SoundEvent::pumpkin_carve: id = v772 ? 1211 : 1172; break;
    case contracts::SoundEvent::fire_charge_use: id = v772 ? 542 : 530; break;
    }
    constexpr std::int32_t block_category = 4;
    w.varint(id_->sound);
    w.varint(id + 1).varint(block_category).i32(at.x * 8 + 4).i32(at.y * 8 + 4).i32(at.z * 8 + 4).f32(1.0f).f32(pitch).i64(seed);
}
Bytes Wire::sound(contracts::SoundEvent sound, contracts::BlockPos at, float pitch, std::int64_t seed) const {
    Writer w;
    this->sound(w, sound, at, pitch, seed);
    return w.take();
}
Bytes Wire::horn_sound(std::int32_t entity_id, const contracts::Instrument& horn, std::int64_t seed) const {
    auto bytes = horn.sound.bytes;
    const auto sound = contracts::item_sound(protocol_, bytes);
    if (!sound || !bytes.empty() || !std::isfinite(horn.range) || horn.range < 0)
        throw std::invalid_argument("invalid instrument sound");
    return packet(ids_.id(State::play, Bound::clientbound, "sound_entity"),
                  Writer().raw(sound->bytes).varint(2).varint(entity_id).f32(horn.range / 16.f).f32(1).i64(seed));
}
Bytes Wire::equipment_sound(const contracts::ItemStack& item, Vec3 at, std::int64_t seed) const {
    if (const auto component = contracts::equippable(item.components)) {
        const auto fixed = [](double x) { return static_cast<std::int32_t>(x * 8); };
        Writer w;
        w.raw(component->equip_sound.bytes).varint(static_cast<std::int32_t>(SoundCategory::player))
            .i32(fixed(at.x)).i32(fixed(at.y)).i32(fixed(at.z)).f32(1).f32(1).i64(seed);
        return packet(id_->sound, w);
    }
    const auto* piece = gameplay::equipment::wearable(item.item);
    if (!piece || contracts::has_equippable(item.components) || contracts::removes_equippable(item.components))
        throw std::invalid_argument("missing equipment sound");
    const auto id = static_cast<unsigned>(PlayerSound::equip_generic) + static_cast<unsigned>(piece->sound);
    return player_sound(static_cast<PlayerSound>(id), at, 1, 1, seed);
}
Bytes Wire::container_sound(contracts::ContainerUse action, Vec3 at, float pitch, std::int64_t seed) const {
    using enum contracts::ContainerUse;
    int holder{}, category = 4;
    switch (action) {
    case bottle_water: holder = 185; category = 6; break;
    case bottle_honey: holder = 185; break;
    case shear_hive: holder = 154; break;
    case take_water: holder = 218; category = 7; break;
    case take_lava: holder = 221; category = 7; break;
    case take_snow: holder = 222; category = 7; break;
    case pour_water: holder = 212; break;
    case pour_lava: holder = 215; break;
    case place_snow: holder = 216; break;
    case evaporate: holder = protocol_ == 769 ? 541 : 554; break;
    }
    if (!holder) throw std::invalid_argument("unknown container sound");
    const auto eighths = [](double v) { return static_cast<std::int32_t>(v * 8); };
    Writer w;
    w.varint(holder).varint(category).i32(eighths(at.x)).i32(eighths(at.y)).i32(eighths(at.z))
        .f32(action == evaporate ? .5f : 1.f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::vessel_sound(contracts::VesselUse action, contracts::BlockPos pos, std::int64_t seed) const {
    using enum contracts::VesselUse;
    // One-based sound holders from the two clients' block interactions.
    int holder{};
    switch (action) {
    case fill_bottle: holder = 185; break;
    case empty_bottle: holder = 184; break;
    case take_water: holder = 218; break;
    case take_lava: holder = 221; break;
    case take_snow: holder = 222; break;
    case pour_water: holder = 212; break;
    case pour_lava: holder = 215; break;
    case pour_snow: holder = 216; break;
    case mud: holder = protocol_ == 769 ? 607 : 620; break;
    case wash_dye: case wash_banner: case wash_box: break;
    }
    if (!holder) throw std::invalid_argument("action has no vessel sound");
    Writer w;
    w.varint(holder).varint(4).i32(pos.x * 8 + 4).i32(pos.y * 8 + 4).i32(pos.z * 8 + 4).f32(1).f32(1).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::tool_sound(contracts::ToolUse action, contracts::BlockPos pos, std::int64_t seed) const {
    using enum contracts::ToolUse;
    // The recorded holders include the sound registry's one-based offset.
    int holder{};
    switch (action) {
    case strip: holder = 86; break;
    case scrape: holder = 87; break;
    case wax_off: holder = 88; break;
    case till: holder = protocol_ == 769 ? 714 : 739; break;
    case flatten: holder = protocol_ == 769 ? 1265 : 1306; break;
    case wax_on: case extinguish: break;
    }
    if (!holder) throw std::invalid_argument("action has no tool sound");
    Writer w;
    w.varint(holder).varint(4).i32(pos.x * 8 + 4).i32(pos.y * 8 + 4).i32(pos.z * 8 + 4).f32(1).f32(1).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::player_sound(PlayerSound sound, Vec3 at, float volume, float pitch, std::int64_t seed, SoundCategory category) const {
    // Sound event ids of each protocol (PrismarineJS minecraft-data
    // sounds.json, MIT, less one: its lists number from 1), sent plus one.
    const bool v772 = protocol_ >= 772;
    std::int32_t id = 0;
    switch (sound) {
    case PlayerSound::hurt: id = v772 ? 1175 : 1135; break;
    case PlayerSound::death: id = v772 ? 1174 : 1134; break;
    case PlayerSound::big_fall: id = v772 ? 1171 : 1131; break;
    case PlayerSound::small_fall: id = v772 ? 1181 : 1141; break;
    case PlayerSound::eat: id = v772 ? 614 : 601; break;
    case PlayerSound::drink: id = v772 ? 613 : 600; break;
    case PlayerSound::honey_drink: id = v772 ? 754 : 729; break;
    case PlayerSound::burp: id = v772 ? 1173 : 1133; break;
    case PlayerSound::ominous_bottle: id = v772 ? 1075 : 1035; break;
    case PlayerSound::chorus_teleport: id = v772 ? 323 : 321; break;
    case PlayerSound::bad_omen: id = v772 ? 1724 : 1648; break;
    case PlayerSound::trial_omen: id = v772 ? 1725 : 1649; break;
    case PlayerSound::raid_omen: id = v772 ? 1726 : 1650; break;
    case PlayerSound::hurt_on_fire: id = v772 ? 1178 : 1138; break;
    case PlayerSound::generic_burn: id = v772 ? 611 : 598; break;
    case PlayerSound::extinguish_fire: id = v772 ? 616 : 603; break;
    case PlayerSound::hurt_drown: id = v772 ? 1176 : 1136; break;
    case PlayerSound::hurt_freeze: id = v772 ? 1177 : 1137; break;
    case PlayerSound::hurt_sweet_berry_bush: id = v772 ? 1179 : 1139; break;
    case PlayerSound::attack_crit: id = v772 ? 1165 : 1125; break;
    case PlayerSound::attack_knockback: id = v772 ? 1166 : 1126; break;
    case PlayerSound::attack_nodamage: id = v772 ? 1167 : 1127; break;
    case PlayerSound::attack_strong: id = v772 ? 1168 : 1128; break;
    case PlayerSound::attack_sweep: id = v772 ? 1169 : 1129; break;
    case PlayerSound::attack_weak: id = v772 ? 1170 : 1130; break;
    case PlayerSound::shield_block: id = v772 ? 1298 : 1257; break;
    case PlayerSound::shield_break: id = v772 ? 1299 : 1258; break;
    case PlayerSound::levelup: id = v772 ? 1180 : 1140; break;
    case PlayerSound::thorns_hit: id = v772 ? 1462 : 1421; break;
    case PlayerSound::spyglass_start: id = v772 ? 1436 : 1395; break;
    case PlayerSound::spyglass_stop: id = v772 ? 1437 : 1396; break;
    case PlayerSound::pearl_teleport: id = v772 ? 1185 : 1145; break;
    case PlayerSound::item_pickup: id = v772 ? 817 : 786; break;
    // The same on both protocols.
    case PlayerSound::equip_chain: id = 67; break;
    case PlayerSound::equip_diamond: id = 68; break;
    case PlayerSound::equip_elytra: id = 69; break;
    case PlayerSound::equip_generic: id = 70; break;
    case PlayerSound::equip_gold: id = 71; break;
    case PlayerSound::equip_iron: id = 72; break;
    case PlayerSound::equip_leather: id = 73; break;
    case PlayerSound::equip_netherite: id = 74; break;
    case PlayerSound::equip_turtle: id = 75; break;
    }
    const auto fixed = [](double v) { return static_cast<std::int32_t>(v * 8.0); };
    Writer w;
    w.varint(id + 1).varint(static_cast<std::int32_t>(category)).i32(fixed(at.x)).i32(fixed(at.y)).i32(fixed(at.z)).f32(volume).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::spawn_egg_sound(std::optional<contracts::AnimalSpecies> animal, std::int32_t x8,
                            std::int32_t y8, std::int32_t z8, float pitch, std::int64_t seed) const {
    using enum contracts::AnimalSpecies;
    const bool modern = protocol_ == 772;
    // Ambient sound holders include the registry offset on the wire.
    int holder{};
    if (!animal) holder = modern ? 517 : 505;
    else switch (*animal) {
    case chicken: holder = modern ? 308 : 306; break;
    case cow: holder = modern ? 370 : 368; break;
    case sheep: holder = modern ? 1293 : 1253; break;
    case pig: holder = modern ? 1139 : 1099; break;
    }
    if (!holder || !std::isfinite(pitch) || pitch <= 0)
        throw std::invalid_argument("invalid spawn egg sound");
    Writer w;
    w.varint(holder).varint(animal ? 6 : 5).i32(x8).i32(y8).i32(z8).f32(animal == cow ? .4F : 1.F).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::animal_hurt_sound(contracts::AnimalSpecies species, bool death, std::int32_t x8,
                              std::int32_t y8, std::int32_t z8, float pitch, std::int64_t seed) const {
    using enum contracts::AnimalSpecies;
    // Wire holders include the one-based offset. Chicken uses nonconsecutive holders.
    const bool modern = protocol_ == 772;
    int holder{};
    switch (species) {
    case chicken: holder = (modern ? 311 : 309) - (death ? 2 : 0); break;
    case cow: holder = (modern ? 372 : 370) - (death ? 1 : 0); break;
    case sheep: holder = (modern ? 1295 : 1255) - (death ? 1 : 0); break;
    case pig: holder = (modern ? 1141 : 1101) - (death ? 1 : 0); break;
    }
    if (!holder || !std::isfinite(pitch) || pitch <= 0)
        throw std::invalid_argument("invalid animal hurt sound");
    Writer w;
    w.varint(holder).varint(6).i32(x8).i32(y8).i32(z8).f32(species == cow ? .4F : 1.F).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::endermite_hurt_sound(bool death, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                                 float pitch, std::int64_t seed) const {
    if (!std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid endermite sound pitch");
    // The captured hostile holders include the one-based offset.
    const int hurt = protocol_ == 769 ? 507 : 519;
    Writer w;
    w.varint(hurt - (death ? 1 : 0)).varint(5).i32(x8).i32(y8).i32(z8).f32(1).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::arrow_sound(bool impact, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                        float pitch, std::int64_t seed) const {
    // Both protocol versions use these holders (registry index plus one).
    if (!std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid arrow sound pitch");
    Writer w;
    w.varint(impact ? 83 : 85).varint(impact ? 6 : 7).i32(x8).i32(y8).i32(z8).f32(1).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::snowball_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                           float pitch, std::int64_t seed) const {
    if (!std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid snowball sound pitch");
    Writer w;
    w.varint(protocol_ == 769 ? 1373 : 1414).varint(6).i32(x8).i32(y8).i32(z8).f32(0.5f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::egg_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                      float pitch, std::int64_t seed) const {
    if (!std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid egg sound pitch");
    Writer w;
    w.varint(protocol_ == 769 ? 477 : 489).varint(7).i32(x8).i32(y8).i32(z8).f32(0.5f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::bottle_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                         float pitch, std::int64_t seed) const {
    if (!std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid bottle sound pitch");
    Writer w;
    w.varint(protocol_ == 769 ? 522 : 534).varint(6).i32(x8).i32(y8).i32(z8).f32(0.5f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::splash_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                         float pitch, std::int64_t seed) const {
    if (!std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid splash potion sound pitch");
    Writer w;
    w.varint(protocol_ == 769 ? 1389 : 1430).varint(7).i32(x8).i32(y8).i32(z8).f32(0.5f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::pearl_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                        float pitch, std::int64_t seed) const {
    if (!std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid pearl sound pitch");
    Writer w;
    w.varint(protocol_ == 769 ? 509 : 521).varint(6).i32(x8).i32(y8).i32(z8).f32(0.5f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::shear_sound(std::int32_t entity_id, bool dispenser, std::int64_t seed) const {
    // These are wire holders (registry index plus one).
    const auto sound = protocol_ == 769 ? 1256 : 1296;
    return packet(ids_.id(State::play, Bound::clientbound, "sound_entity"),
                  Writer().varint(sound).varint(dispenser ? 4 : 7).varint(entity_id).f32(1).f32(1).i64(seed));
}
Bytes Wire::sheep_dye_sound(std::int32_t entity_id, std::int64_t seed) const {
    // The dye sound follows the sheep, in the players category.
    const auto sound = protocol_ == 769 ? 476 : 488;
    return packet(ids_.id(State::play, Bound::clientbound, "sound_entity"),
                  Writer().varint(sound).varint(7).varint(entity_id).f32(1).f32(1).i64(seed));
}
Bytes Wire::entity_event(std::int32_t entity_id, std::int8_t event) const {
    return packet(id_->entity_event, Writer().i32(entity_id).i8(event));
}
Bytes Wire::entity_motion(std::int32_t entity_id, Vec3 velocity) const {
    // In 1/8000 of a block per tick, within 3.9 blocks per tick.
    const auto part = [](double v) { return static_cast<std::int16_t>(std::clamp(v, -3.9, 3.9) * 8000.0); };
    return packet(id_->set_entity_motion, Writer().varint(entity_id).i16(part(velocity.x)).i16(part(velocity.y)).i16(part(velocity.z)));
}
void Wire::block_entity_data(Writer& w, WirePosition at, std::int32_t type, const protocol::nbt::Tag& tag) const {
    w.varint(id_->block_entity_data);
    w.position(at).varint(type);
    nbt::write_network(w, tag);
}
Bytes Wire::block_entity_data(WirePosition at, std::int32_t type, const protocol::nbt::Tag& tag) const {
    Writer w;
    block_entity_data(w, at, type, tag);
    return w.take();
}
void Wire::remove_entities(Writer& w, const std::vector<std::int32_t>& ids) const {
    w.varint(id_->remove_entities);
    w.varint(static_cast<std::int32_t>(ids.size()));
    for (const auto id : ids) w.varint(id);
}
Bytes Wire::remove_entities(const std::vector<std::int32_t>& ids) const {
    Writer w;
    remove_entities(w, ids);
    return w.take();
}
void Wire::entity_position(Writer& w, std::int32_t id, Vec3 pos, float yaw, float pitch, bool on_ground) const {
    w.varint(id_->entity_position_sync);
    w.varint(id).f64(pos.x).f64(pos.y).f64(pos.z).f64(0).f64(0).f64(0).f32(yaw).f32(pitch).boolean(on_ground);
}
Bytes Wire::entity_position(std::int32_t id, Vec3 pos, float yaw, float pitch, bool on_ground) const {
    Writer w;
    entity_position(w, id, pos, yaw, pitch, on_ground);
    return w.take();
}
Bytes Wire::head_rotation(std::int32_t id, float head_yaw) const {
    return packet(id_->rotate_head, Writer().varint(id).angle(head_yaw));
}
// Slot data: count, then item id and the components added (the damage among
// them) and removed.

} // namespace circuit::server
