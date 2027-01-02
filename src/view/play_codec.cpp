// SPDX-License-Identifier: AGPL-3.0-only
#include "../server/exhibit_data.hpp"
#include "../server/particle_options.hpp"
#include <circuit/protocol/nbt_text.hpp>
#include <circuit/contracts/decorated_pot.hpp>
#include <circuit/contracts/tripwire.hpp>
#include <limits>
#include <circuit/contracts/commands.hpp>
#include "effect_options.hpp"
#include "limits.hpp"
#include "../protocol/sound_tables.hpp"
#include "wire_ids.hpp"
#include <circuit/contracts/equippable.hpp>
#include <circuit/gameplay/equip_use.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/scaffolding.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/framing.hpp>
#include <algorithm>
#include <bit>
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
        w.string(dimension_key(death->dimension)).position(protocol::folded({pos.x, pos.y, pos.z}));
    }
    w.varint(j.portal_cooldown);
    w.varint(j.sea_level);
}
} // namespace

Bytes Wire::join_game(const JoinGame& j) const {
    Writer w;
    w.i32(j.entity_id).boolean(j.hardcore);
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
    w.boolean(j.reduced_debug_info).boolean(j.respawn_screen).boolean(j.limited_crafting);
    spawn_info(w, j);
    w.boolean(j.secure_chat);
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
Bytes Wire::block_destruction(std::int32_t digger, WirePosition at, std::int32_t stage) const {
    return packet(id_->block_destruction, Writer().varint(digger).position(at).u8(static_cast<std::uint8_t>(stage)));
}
Bytes Wire::particles(Particle particle, Vec3 at, Vec3 offset, float speed, std::int32_t count) const {
    // Particle type ids of each protocol (PrismarineJS minecraft-data
    // particles.json, MIT; client/combat: damage_indicator and sweep_attack
    // as both official servers send them). Neither long-distance nor always
    // shown. The mud splash carries no options either.
    const bool v772 = protocol_ >= 772;
    const std::int32_t id = particle == Particle::bubble ? 3 : particle == Particle::fishing ? 30 :
                            particle == Particle::dust_plume ? (v772 ? 104 : 103) :
                            particle == Particle::note ? (v772 ? 55 : 54) :
                            particle == Particle::damage_indicator ? 6 :
                            particle == Particle::splash ? (v772 ? 67 : 66) : (v772 ? 64 : 63);
    // The two of a strike have a place in single precision (seen/sessions).
    if (particle == Particle::damage_indicator || particle == Particle::sweep_attack)
        at = {static_cast<float>(at.x), static_cast<float>(at.y), static_cast<float>(at.z)};
    Writer w;
    w.boolean(false).boolean(false).f64(at.x).f64(at.y).f64(at.z).f32(static_cast<float>(offset.x)).f32(static_cast<float>(offset.y))
        .f32(static_cast<float>(offset.z)).f32(speed).i32(count).varint(id);
    return packet(id_->level_particles, w);
}
Bytes Wire::stand_particles(Vec3 at, bool small) const {
    if (!contracts::within_border(at)) throw std::invalid_argument("invalid stand position");
    const float height = 1.975f * (small ? .5f : 1.f);
    const float radius = small ? .0625f : .125f;
    Writer w;
    // Oak planks are state 15 in both releases.
    w.boolean(false).boolean(false).f64(at.x).f64(at.y + height * (2. / 3.)).f64(at.z)
        .f32(radius).f32(height * .25f).f32(radius).f32(.05f).i32(10).varint(1).varint(15);
    return packet(id_->level_particles, w);
}
Bytes Wire::resin_trail(Vec3 start, Vec3 end, bool outward, int duration) const {
    if (!std::isfinite(start.x) || !std::isfinite(start.y) || !std::isfinite(start.z) ||
        !std::isfinite(end.x) || !std::isfinite(end.y) || !std::isfinite(end.z) ||
        duration < 10 || duration > 49) throw std::invalid_argument("invalid resin trail");
    Writer w;
    w.boolean(true).boolean(true).f64(start.x).f64(start.y).f64(start.z)
        .f32(0).f32(0).f32(0).f32(0).i32(1).varint(protocol_ == 769 ? 47 : 48)
        .f64(end.x).f64(end.y).f64(end.z).i32(outward ? 0xfc7812 : 0x5f5f5f).varint(duration);
    return packet(id_->level_particles,w);
}

Bytes Wire::pale_fragments(Vec3 at, bool core) const {
    if (!std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z))
        throw std::invalid_argument("invalid creaking fragments");
    Writer w;
    w.boolean(false).boolean(false).f64(at.x).f64(at.y+1.35f).f64(at.z)
        .f32(.9f*.3f).f32(2.7f*.3f).f32(.9f*.3f).f32(0).i32(core ? 10 : 100)
        .varint(protocol_ == 769 ? 111 : 112).varint(core ? (protocol_ == 769 ? 2920 : 2931) : 23);
    return packet(id_->level_particles,w);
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
    return packet(id_->spawn_position, Writer().position(protocol::folded(pos)).f32(angle));
}

Bytes Wire::server_data(std::string_view motd, std::span<const std::byte> icon) const {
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
    w.boolean(!icon.empty());
    if (!icon.empty()) w.varint(static_cast<std::int32_t>(icon.size())).raw(icon);
    return packet(id_->server_data, w);
}

Bytes Wire::initialize_border(const contracts::WorldBorder& border, std::int32_t limit) const {
    Writer w;
    w.f64(border.x).f64(border.z).f64(border.size()).f64(border.to);
    w.varlong(border.left()).varint(limit)
        .varint(border.warning_blocks).varint(border.warning_seconds);
    return packet(id_->initialize_border, w);
}
Bytes Wire::border_size(double diameter) const {
    Writer w;
    w.f64(diameter);
    return packet(id_->border_size, w);
}
Bytes Wire::border_lerp(double from, double to, std::int64_t milliseconds) const {
    Writer w;
    w.f64(from).f64(to).varlong(milliseconds);
    return packet(id_->border_lerp, w);
}
Bytes Wire::border_center(double x, double z) const {
    Writer w;
    w.f64(x).f64(z);
    return packet(id_->border_center, w);
}
Bytes Wire::border_warning_distance(std::int32_t blocks) const {
    Writer w;
    w.varint(blocks);
    return packet(id_->border_warning_distance, w);
}
Bytes Wire::border_warning_delay(std::int32_t seconds) const {
    Writer w;
    w.varint(seconds);
    return packet(id_->border_warning_delay, w);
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
void Wire::begin_biomes(Writer& out) const { out.varint(id_->chunk_biomes); }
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
        for (const auto& m : *markers) {
            w.varint(m.type).u8(static_cast<std::uint8_t>(m.x)).u8(static_cast<std::uint8_t>(m.z)).u8(m.direction);
            if (m.label.empty()) { w.boolean(false); continue; }
            protocol::Reader input(m.label.bytes());
            const auto tag = nbt::read_network(input);
            const bool valid = tag && !input.remaining() && (tag->type() == nbt::TagType::string ||
                tag->type() == nbt::TagType::compound || tag->type() == nbt::TagType::list);
            w.boolean(valid);
            if (valid) w.raw(m.label.bytes());
        }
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
namespace {
// The literal parts of a component until they reach 256 bytes.
void literal_text(const nbt::Tag& text, std::string& out) {
    if (out.size() >= 256) return;
    if (text.type() == nbt::TagType::string) out += text.text();
    else if (text.type() == nbt::TagType::list)
        for (const auto& item : text.items()) literal_text(item, out);
    else for (const auto key : {"", "text", "with", "extra"})
        if (const auto* part = text.find(key)) literal_text(*part, out);
}
} // namespace

void write_shown(Writer& w, const nbt::Tag& text) {
    if (nbt::encodable(text)) {
        Writer whole;
        nbt::write_network(whole, text);
        // Leave room for the packet's other fields.
        if (whole.size() + 64 <= protocol::FrameLimits{}.max_frame) return void(w.raw(whole.bytes()));
    }
    // Official servers send the start of a message they cannot encode.
    // They also spell out its translated parts, which have no text here.
    std::string start;
    literal_text(text, start);
    auto list = nbt::Tag::list(nbt::TagType::compound);
    list.push(nbt::colored_text(std::string(nbt::encodable_prefix(start, 256)), "yellow"));
    auto notice = nbt::Tag::compound();
    notice.set("translate", nbt::Tag::string("multiplayer.message_not_delivered"));
    notice.set("with", std::move(list));
    notice.set("color", nbt::Tag::string("red"));
    nbt::write_network(w, notice);
}

Bytes Wire::system_chat(const nbt::Tag& text, bool overlay) const {
    Writer w;
    write_shown(w, text);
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
                            std::int32_t count, bool force, std::span<const std::byte> options) const {
    const auto id = options.empty() ? effect_data::particle(protocol_, name) : particle_options::type(protocol_, name);
    if (!id || !std::isfinite(speed) || speed < 0 || count < 0 ||
        !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z) ||
        !effect_data::delta_valid(delta)) throw std::invalid_argument("invalid simple particle parameters");
    Writer w;
    w.boolean(force).boolean(false).f64(at.x).f64(at.y).f64(at.z)
        .f32(static_cast<float>(delta.x)).f32(static_cast<float>(delta.y)).f32(static_cast<float>(delta.z))
        .f32(speed).i32(count).varint(*id).raw(options);
    return packet(id_->level_particles, w);
}

namespace {
void put_profile(Writer& w, const signed_chat::Profile& profile) {
    w.uuid(profile.session).i64(profile.expires_ms).prefixed_bytes(profile.public_key).prefixed_bytes(profile.certificate);
}

std::int32_t bound_chat_type(Wire::CommandChat kind) {
    using Kind = Wire::CommandChat;
    switch (kind) {
    case Kind::action: return 2;
    case Kind::incoming: return 3;
    case Kind::outgoing: return 4;
    case Kind::announce: return 5;
    case Kind::team_incoming: return 6;
    case Kind::team_outgoing: return 7;
    }
    throw std::invalid_argument("unsupported command chat kind");
}
} // namespace

bool Wire::is_chat_session(std::int32_t id) const { return id == id_->sb_chat_session; }
bool Wire::is_chat_ack(std::int32_t id) const { return id == id_->sb_chat_ack; }

Bytes Wire::player_chat_session(Uuid player, const signed_chat::Profile& profile) const {
    Writer w;
    w.u8(2).varint(1).uuid(player).boolean(true);
    put_profile(w, profile);
    return packet(id_->player_info_update, w);
}

Bytes Wire::signed_player_chat(Uuid player, const signed_chat::Delivery& delivery, std::int32_t global_index,
                              const nbt::Tag& display, std::optional<CommandChat> kind, const nbt::Tag* target,
                              const nbt::Tag* decorated) const {
    if (delivery.index < 0 || !delivery.signature || delivery.previous.size() > 20 ||
        (kind == CommandChat::outgoing || kind == CommandChat::team_incoming ||
         kind == CommandChat::team_outgoing) != bool(target)) throw std::invalid_argument("signed delivery");
    Writer w;
    if (protocol_ == 772) w.varint(global_index);
    w.uuid(player).varint(delivery.index).boolean(true).raw(*delivery.signature);
    w.string(delivery.text, 256).i64(delivery.timestamp_ms).i64(delivery.salt);
    w.varint(static_cast<std::int32_t>(delivery.previous.size()));
    for (const auto& ref : delivery.previous) {
        if (!ref) throw std::invalid_argument("missing previous message");
        // Inline signatures keep the packet independent of the peer cache.
        w.varint(0).raw(*ref);
    }
    w.boolean(decorated != nullptr);
    if (decorated) nbt::write_network(w, *decorated);
    w.varint(0).varint(kind ? bound_chat_type(*kind) : 1);
    nbt::write_network(w, display);
    w.boolean(target != nullptr);
    if (target) nbt::write_network(w, *target);
    return packet(id_->player_chat, w);
}

Bytes Wire::command_chat(CommandChat kind, const nbt::Tag& text, const nbt::Tag& sender, const nbt::Tag* target) const {
    if ((kind == CommandChat::outgoing || kind == CommandChat::team_incoming ||
         kind == CommandChat::team_outgoing) != bool(target)) throw std::invalid_argument("command chat recipient");
    Writer w;
    write_shown(w, text);
    // Each holder is one more than the entry in the synchronized chat registry.
    w.varint(bound_chat_type(kind));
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
        if (initialize) {
            w.boolean(bool(p.chat_session));
            if (p.chat_session) put_profile(w, *p.chat_session);
        }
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
Bytes Wire::player_info_latency(std::span<const std::pair<Uuid, std::int32_t>> players) const {
    Writer w;
    w.u8(0x10).varint(static_cast<std::int32_t>(players.size())); // update latency
    for (const auto& [player, latency] : players) w.uuid(player).varint(latency);
    return packet(id_->player_info_update, w);
}
Bytes Wire::set_camera(std::int32_t entity) const { return packet(id_->set_camera, Writer().varint(entity)); }
Bytes Wire::cooldown(std::string_view group, std::int32_t ticks) const {
    // An item may name a group without a namespace, and the full name of the
    // longest one is no protocol string. The short form means the same.
    constexpr std::string_view standard = "minecraft:";
    if (group.size() > 32767 && group.starts_with(standard)) group.remove_prefix(standard.size());
    return packet(id_->cooldown, Writer().string(group).varint(ticks));
}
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
Writer waypoint_header(int id, Uuid subject, int operation, const contracts::LocatorIcon& icon = {}) {
    if (id < 0) throw std::invalid_argument("player waypoints require protocol 772");
    Writer w;
    if (!icon.valid()) throw std::invalid_argument("invalid waypoint icon");
    w.varint(id).varint(operation).boolean(true).uuid(subject).string(icon.resource()).boolean(icon.color.has_value());
    if (icon.color) {
        const auto rgb = static_cast<std::uint32_t>(*icon.color);
        w.u8((rgb >> 16) & 255).u8((rgb >> 8) & 255).u8(rgb & 255);
    }
    return w;
}
} // namespace

Bytes Wire::player_waypoint(Uuid subject, WirePosition block, bool update, const contracts::LocatorIcon& icon) const {
    auto w = waypoint_header(id_->waypoint, subject, update ? 2 : 0, icon);
    return w.varint(1).varint(block.x).varint(block.y).varint(block.z).take();
}

Bytes Wire::chunk_waypoint(Uuid subject, std::int32_t x, std::int32_t z, bool update, const contracts::LocatorIcon& icon) const {
    auto w = waypoint_header(id_->waypoint, subject, update ? 2 : 0, icon);
    return w.varint(2).varint(x).varint(z).take();
}

Bytes Wire::azimuth_waypoint(Uuid subject, float radians, bool update, const contracts::LocatorIcon& icon) const {
    if (!std::isfinite(radians)) throw std::invalid_argument("nonfinite waypoint azimuth");
    auto w = waypoint_header(id_->waypoint, subject, update ? 2 : 0, icon);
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
    if (data.pierce) w.u8(9).varint(0).u8(*data.pierce);
    if (data.in_ground) w.u8(10).varint(8).boolean(*data.in_ground);
    if (data.color) w.u8(11).varint(1).varint(*data.color);
    return packet(id_->set_entity_data, w.u8(0xff));
}
Bytes Wire::fishing_sound(FishingSound cue, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                          float volume, float pitch, std::int64_t seed) const {
    if (cue > FishingSound::splash || !(volume >= 0 && volume <= 1) || !std::isfinite(pitch) || pitch <= 0)
        throw std::invalid_argument("invalid fishing sound");
    const auto holder = cue == FishingSound::splash ? (protocol_ == 769 ? 607 : 620) :
                        (protocol_ == 769 ? 543 : 556) + std::to_underlying(cue);
    Writer w;
    w.varint(holder).varint(6).i32(x8).i32(y8).i32(z8).f32(volume).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::fishing_metadata(std::int32_t id, std::optional<std::int32_t> hooked,
                             std::optional<bool> biting) const {
    if ((!hooked && !biting) || (hooked && *hooked < 0))
        throw std::invalid_argument("invalid fishing metadata");
    Writer w;
    w.varint(id);
    if (hooked) w.u8(8).varint(1).varint(*hooked);
    if (biting) w.u8(9).varint(8).boolean(*biting);
    return packet(id_->set_entity_data, w.u8(0xff));
}
Bytes Wire::trident_metadata(std::int32_t id, const TridentData& data) const {
    if (data.loyalty && *data.loyalty > 127) throw std::invalid_argument("invalid trident loyalty");
    Writer w;
    w.varint(id);
    if (data.flags) w.u8(0).varint(0).u8(*data.flags);
    if (data.returning) w.u8(8).varint(0).u8(*data.returning ? 2 : 0);
    if (data.in_ground) w.u8(10).varint(8).boolean(*data.in_ground);
    if (data.loyalty) w.u8(11).varint(0).u8(*data.loyalty);
    if (data.glint) w.u8(12).varint(8).boolean(*data.glint);
    return packet(id_->set_entity_data, w.u8(0xff));
}
Bytes Wire::trident_launch(std::int32_t id, std::uint8_t riptide, std::int64_t seed) const {
    const auto holder = (protocol_ == 769 ? 1431 : 1472) - (riptide ? 4 - std::min<int>(riptide, 3) : 0);
    return packet(ids_.id(State::play, Bound::clientbound, "sound_entity"),
                  Writer().varint(holder).varint(7).varint(id).f32(1).f32(1).i64(seed));
}
Bytes Wire::trident_sound(TridentSound cue, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                          float pitch, std::int64_t seed) const {
    using enum TridentSound;
    if (cue > thunder || !std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid trident sound");
    const auto holder = cue == drowned ? (protocol_ == 769 ? 473 : 485) :
                        cue == thunder ? (protocol_ == 769 ? 1432 : 1473) :
                        (protocol_ == 769 ? 1425 : 1466) + std::to_underlying(cue);
    Writer w;
    w.varint(holder).varint(cue == drowned ? 5 : 6).i32(x8).i32(y8).i32(z8)
        .f32(cue == loyalty ? 10.f : cue == thunder ? 5.f : 1.f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::exhibit_metadata(std::int32_t id, contracts::ExhibitType type, const contracts::Exhibit& d,
                             std::optional<WireStack> stack, std::int32_t state_id, bool dirty) const {
    using contracts::Exhibit;
    using enum contracts::ExhibitType;
    if (id <= 0 || !d.valid(type) || type == marker || (d.text_protocol && d.text_protocol != protocol_) ||
        state_id < 0 || (state_id && type != contracts::ExhibitType::block) ||
        (!stack && !d.item.empty()) || (stack && (type != item || stack->count != d.item.count)))
        throw std::invalid_argument("invalid display metadata");
    Writer w;
    w.varint(id);
    const auto head = w.bytes().size();
    if (d.flags & Exhibit::glowing) w.u8(0).varint(0).u8(64);
    if (d.flags & Exhibit::silent) w.u8(4).varint(8).boolean(true);
    if (d.flags & Exhibit::no_gravity) w.u8(5).varint(8).boolean(true);
    const auto real = [&](int key,float value,float initial = 0.f) {
        if (value != initial) w.u8(key).varint(3).f32(value);
    };
    const auto small = [&](int key,int value,int initial = 0) {
        if (value != initial) w.u8(key).varint(0).u8(value);
    };
    const auto integer = [&](int key,int value,int initial = 0) {
        if (value != initial) w.u8(key).varint(1).varint(value);
    };
    if (type == interaction) {
        real(8,d.width,1.f);
        real(9,d.height,1.f);
        if (d.flags & Exhibit::response) w.u8(10).varint(8).boolean(true);
    } else {
        const auto& v = d.transform;
        const contracts::DisplayTransform base;
        if (v.start || (dirty && protocol_ == 772)) w.u8(8).varint(1).varint(v.start);
        integer(9,v.duration);
        integer(10,v.teleport);
        const auto array = [&](int key,const auto& values,const auto& defaults) {
            if (values == defaults) return;
            w.u8(key).varint((protocol_ == 769 ? 29 : 33)+(values.size() == 4));
            for (const auto x : values) w.f32(x);
        };
        array(11,v.translation,base.translation);
        array(12,v.scale,base.scale);
        array(13,v.left,base.left);
        array(14,v.right,base.right);
        small(15,v.billboard);
        if (v.sky < 16) integer(16,(v.sky << 20) | (v.light << 4),-1);
        real(17,v.range,1.f);
        real(18,v.shadow);
        real(19,v.strength,1.f);
        real(20,d.width);
        real(21,d.height);
        integer(22,v.glow,-1);
        if (type == item) {
            if (stack) {
                w.u8(23).varint(7);
                slot(w, view::observed_stack(*stack));
            }
            small(24,d.model);
        } else if (type == contracts::ExhibitType::block) {
            if (state_id) w.u8(23).varint(14).varint(state_id);
        } else {
            auto tag = exhibit_data::text(d);
            if (!tag) throw std::invalid_argument("invalid display component");
            if (tag->type() != protocol::nbt::TagType::string || !tag->text().empty()) {
                w.u8(23).varint(5);
                protocol::nbt::write_network(w,*tag);
            }
            integer(24,d.caption.length,200);
            integer(25,d.caption.background,0x40000000);
            small(26,d.caption.opacity,255);
            small(27,d.caption.flags);
        }
    }
    if (w.bytes().size() == head) return {};
    return packet(id_->set_entity_data,w.u8(0xff));
}

Bytes Wire::wall_metadata(std::int32_t id, std::optional<std::uint8_t> flags, bool silent,
                          bool no_gravity, std::optional<std::uint8_t> direction, std::optional<std::uint8_t> variant,
                          std::optional<WireStack> item, std::optional<std::uint8_t> rotation) const {
    const bool modern = protocol_ == 772;
    if (id <= 0 || (flags && (*flags & ~97)) || (direction && *direction > 5) ||
        (variant && (item || rotation || (!modern && *variant == 14))) ||
        (item && (item->count < 0 || item->count > 1)) || (rotation && *rotation > 7))
        throw std::invalid_argument("invalid wall metadata");
    Writer w;
    w.varint(id);
    if (flags) w.u8(0).varint(0).u8(*flags);
    if (silent) w.u8(4).varint(8).boolean(true);
    if (no_gravity) w.u8(5).varint(8).boolean(true);
    if (modern && direction) w.u8(8).varint(12).varint(*direction);
    const auto index = modern ? 9 : 8;
    if (variant) {
        // Registry holders use index + 1. The older registry skips dennis.
        // The variants of packs follow the game's own in both.
        w.u8(index).varint(modern ? 30 : 26).varint(*variant+1-(!modern && *variant > 14));
    }
    if (item) {
        w.u8(index).varint(7);
        slot(w, view::observed_stack(*item));
    }
    if (rotation) w.u8(index+1).varint(1).varint(*rotation);
    if (!flags && !silent && !no_gravity && !(modern && direction) && !variant && !item && !rotation) return {};
    return packet(id_->set_entity_data,w.u8(0xff));
}

Bytes Wire::fireball_metadata(std::int32_t id, std::optional<std::uint8_t> flags, bool silent,
                              bool no_gravity, const std::optional<WireStack>& item, bool dangerous) const {
    if (id <= 0 || (flags && (*flags & ~65)) || (item && item->count < 1) ||
        (item && dangerous) || (!dangerous && !item && !flags && !silent && !no_gravity))
        throw std::invalid_argument("invalid fireball metadata");
    Writer w;
    w.varint(id);
    if (flags) w.u8(0).varint(0).u8(*flags);
    if (silent) w.u8(4).varint(8).boolean(true);
    if (no_gravity) w.u8(5).varint(8).boolean(true);
    if (dangerous) w.u8(8).varint(8).boolean(true);
    if (item) {
        w.u8(8).varint(7);
        slot(w, view::observed_stack(*item));
    }
    return packet(id_->set_entity_data, w.u8(0xff));
}

Bytes Wire::cloud_metadata(std::int32_t id, std::optional<float> radius,
                           std::optional<bool> waiting, std::optional<std::int32_t> color,
                           bool dragon_breath) const {
    if (id <= 0 || (!radius && !waiting && !color && !dragon_breath) || (color && dragon_breath) ||
        (radius && (!std::isfinite(*radius) || *radius < 0)))
        throw std::invalid_argument("invalid area effect cloud metadata");
    Writer w;
    w.varint(id);
    if (radius) w.u8(8).varint(3).f32(*radius);
    if (waiting) w.u8(9).varint(8).boolean(*waiting);
    // Both releases carry either dragon_breath without options or
    // entity_effect with its ARGB color.
    if (dragon_breath) w.u8(10).varint(17).varint(7);
    else if (color) w.u8(10).varint(17).varint(20).i32(*color);
    return packet(id_->set_entity_data, w.u8(0xff));
}

Bytes Wire::firework_metadata(std::int32_t id, const WireStack& stack, bool angled,
                                std::optional<std::int32_t> attached_to) const {
    Writer w;
    w.varint(id).u8(8).varint(7);
    slot(w, view::observed_stack(stack));
    if (attached_to) {
        if (angled || *attached_to < 0 || *attached_to == std::numeric_limits<std::int32_t>::max())
            throw std::invalid_argument("invalid firework attachment");
        w.u8(9).varint(20).varint(*attached_to + 1);
    }
    if (angled) w.u8(10).varint(8).boolean(true);
    return packet(id_->set_entity_data, w.u8(0xff));
}
Bytes Wire::firework_launch(std::int32_t x8, std::int32_t y8, std::int32_t z8, std::int64_t seed) const {
    Writer w;
    w.varint(protocol_ == 769 ? 536 : 549).varint(8).i32(x8).i32(y8).i32(z8).f32(3.f).f32(1.f).i64(seed);
    return packet(id_->sound, w);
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
void Wire::explosion(Writer& w, Vec3 center, std::optional<Vec3> impulse, bool large) const {
    // Both protocols use explosion_emitter (21) or explosion (22) and the sound
    // entity.generic.explode by its registry id plus one (PrismarineJS
    // minecraft-data, MIT: 602 on 769, 615 on 772).
    const std::int32_t sound = protocol_ == 769 ? 602 : 615;
    w.varint(id_->explode);
    w.f64(center.x).f64(center.y).f64(center.z).boolean(impulse.has_value());
    if (impulse) w.f64(impulse->x).f64(impulse->y).f64(impulse->z);
    w.varint(large ? 21 : 22).varint(sound + 1);
}
Bytes Wire::wind_burst(Vec3 center, std::optional<Vec3> impulse, bool breeze, bool enchanted) const {
    if (!contracts::within_border(center) || (impulse && !contracts::finite(*impulse)))
        throw std::invalid_argument("invalid wind burst");
    Writer w;
    w.varint(id_->explode).f64(center.x).f64(center.y).f64(center.z).boolean(impulse.has_value());
    if (impulse) w.f64(impulse->x).f64(impulse->y).f64(impulse->z);
    w.varint(breeze || enchanted ? 25 : 26).varint(breeze ? 199 : protocol_ == 769 ? 1571 : 1612);
    return w.take();
}

Bytes Wire::breeze_sound(const contracts::TraceRecord& e, std::int32_t number, std::int64_t seed) const {
    using enum contracts::TraceKind;
    const bool thrown = e.kind == wind_throw;
    const bool attached = e.kind == breeze_inhale || e.kind == breeze_deflect;
    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.c));
    const auto coord = [](std::uint64_t value) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(value)); };
    if (!e.a || e.a == UINT64_MAX || attached != (number > 0) ||
        (thrown ? !(pitch >= .333f && pitch <= .5f) : pitch != 1.f))
        throw std::invalid_argument("invalid breeze cue");
    const int holder = thrown ? (protocol_ == 769 ? 1572 : 1613) :
                       e.kind == breeze_inhale ? 187 : e.kind == breeze_deflect ? 188 :
                       e.kind == breeze_charge ? 189 : e.kind == breeze_shoot ? 192 :
                       e.kind == breeze_jump ? 193 : e.kind == breeze_land ? 194 :
                       e.kind == breeze_slide ? 195 : 0;
    if (!holder) throw std::invalid_argument("unknown breeze sound");
    Writer w;
    w.varint(holder).varint(thrown ? 6 : 5);
    if (attached) w.varint(number);
    else w.i32(coord(e.b >> 32)).i32(coord(e.c >> 32)).i32(coord(e.b));
    w.f32(thrown ? .5f : e.kind == breeze_shoot ? 1.5f : 1.f).f32(pitch).i64(seed);
    return packet(ids_.id(State::play, Bound::clientbound, attached ? "sound_entity" : "sound"), w);
}

Bytes Wire::wind_click(const contracts::TraceRecord& e, std::int64_t seed) const {
    using gameplay::BlockType;
    const auto s = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.b));
    const bool projectile = e.kind == contracts::TraceKind::wind_block && e.a &&
                            e.key.phase == contracts::Phase::entities && e.key.root == e.a;
    const bool weapon = e.kind == contracts::TraceKind::weapon_wind_block && !e.a &&
                        e.key.phase == contracts::Phase::commands;
    if ((!projectile && !weapon) || !s || (e.b >> 32) || e.c ||
        !contracts::within_border(e.pos) || e.pos.y < -4096 || e.pos.y > 4095)
        throw std::invalid_argument("invalid wind action");
    const bool early = protocol_ == 769;
    int holder = 0;
    float volume = 1.f, pitch = 1.f;
    if (s->is(BlockType::lever)) {
        holder = early ? 805 : 842;
        volume = .3f;
        pitch = s->flag() ? .5f : .6f;
    } else if (s->is(BlockType::button) && !s->flag()) {
        holder = gameplay::wooden_button(*s) ? (early ? 1607 : 1683) : (early ? 1404 : 1445);
    } else if (gameplay::is_opening(s->type()) && gameplay::opens_by_hand(*s) && !s->extra() &&
               !(s->is(BlockType::door) && gameplay::upper_half(*s))) {
        const bool copper = s->variant() >= std::to_underlying(gameplay::blocks::DoorKind::copper);
        const auto opening = s->is(BlockType::door) ?
            (copper ? (early ? 355 : 357) : (early ? 1603 : 1679)) :
            s->is(BlockType::trapdoor) ?
            (copper ? (early ? 362 : 364) : (early ? 1605 : 1681)) : (early ? 530 : 542);
        holder = opening - (s->flag() ? 1 : 0);
        pitch = .9f + .1f * gameplay::LevelRandom(seed).next_float();
    } else if (s->is(BlockType::other)) {
        const auto block = gameplay::registry::block_of(s->registry_state());
        if (block) {
            const auto name = gameplay::registry::game_name(*block);
            if (name.ends_with("candle") || name.ends_with("candle_cake"))
                for (const auto& [key, value] : gameplay::registry::properties(s->registry_state()))
                    if (key == "lit" && value == "true") holder = early ? 248 : 250;
        }
    }
    if (!holder) throw std::invalid_argument("unknown wind action");
    Writer w;
    w.varint(holder).varint(4).i32(e.pos.x * 8 + 4).i32(e.pos.y * 8 + 4).i32(e.pos.z * 8 + 4)
        .f32(volume).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}

Bytes Wire::explosion(Vec3 center, std::optional<Vec3> impulse, bool large) const {
    Writer w;
    explosion(w, center, impulse, large);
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
Bytes Wire::consume_sound(std::span<const std::byte> holder, Vec3 at, float volume, float pitch,
                          std::int64_t seed, SoundCategory category) const {
    const auto event = contracts::item_sound(protocol_, holder);
    if (!event || !holder.empty() || !std::isfinite(volume) || !std::isfinite(pitch))
        throw std::invalid_argument("invalid consumable sound");
    const auto fixed = [](double coordinate) {
        const auto scaled = coordinate * 8.;
        if (!(scaled >= INT32_MIN && scaled <= INT32_MAX)) throw std::invalid_argument("invalid sound position");
        return static_cast<std::int32_t>(scaled);
    };
    Writer out;
    out.raw(event->bytes).varint(static_cast<std::int32_t>(category)).i32(fixed(at.x)).i32(fixed(at.y)).i32(fixed(at.z))
       .f32(volume).f32(pitch).i64(seed);
    return packet(id_->sound, out);
}
Bytes Wire::named_sound(std::string_view name, Vec3 at, float volume, float pitch, std::int64_t seed, SoundCategory category) const {
    const auto table = protocol::detail::sound_table(protocol_);
    const auto found = std::ranges::find_if(table, [&](std::string_view known) {
        return known.size() == name.size() + 10 && known.ends_with(name);
    });
    if (found == table.end()) throw std::invalid_argument("unknown sound " + std::string(name));
    Writer holder;
    holder.varint(static_cast<std::int32_t>(found - table.begin()) + 1);
    return consume_sound(holder.bytes(), at, volume, pitch, seed, category);
}
Bytes Wire::horn_sound(std::int32_t entity_id, const contracts::Instrument& horn, std::int64_t seed) const {
    auto bytes = horn.sound.bytes;
    const auto sound = contracts::item_sound(protocol_, bytes);
    if (!sound || !bytes.empty() || !std::isfinite(horn.range) || horn.range < 0)
        throw std::invalid_argument("invalid instrument sound");
    return packet(ids_.id(State::play, Bound::clientbound, "sound_entity"),
                  Writer().raw(sound->bytes).varint(2).varint(entity_id).f32(horn.range / 16.f).f32(1).i64(seed));
}
Bytes Wire::equipment_sound(const contracts::ItemStack& item, Vec3 at, std::int64_t seed, SoundCategory category) const {
    if (const auto component = contracts::equippable(item.components)) {
        const auto fixed = [](double x) { return static_cast<std::int32_t>(x * 8); };
        Writer w;
        w.raw(component->equip_sound.bytes).varint(static_cast<std::int32_t>(category))
            .i32(fixed(at.x)).i32(fixed(at.y)).i32(fixed(at.z)).f32(1).f32(1).i64(seed);
        return packet(id_->sound, w);
    }
    if (protocol_ == 772 && (gameplay::equipment::accepts_extra(contracts::extra_equipment_first, item) ||
                             gameplay::equipment::accepts_extra(contracts::extra_equipment_first + 1, item))) {
        // Protocol 772 sends a registered sound holder even for commands
        // writing the player's normally hidden body and saddle slots.
        using namespace gameplay::items;
        const auto holder = item.item == wolf_armor ? 77 : item.item == saddle ? 775 :
            item.item == leather_horse_armor || item.item == golden_horse_armor ||
            item.item == iron_horse_armor || item.item == diamond_horse_armor ? 766 : 854;
        const auto fixed = [](double x) { return static_cast<std::int32_t>(x * 8); };
        Writer w;
        w.varint(holder).varint(static_cast<std::int32_t>(category))
            .i32(fixed(at.x)).i32(fixed(at.y)).i32(fixed(at.z)).f32(1).f32(1).i64(seed);
        return packet(id_->sound, w);
    }
    const auto* piece = gameplay::equipment::wearable(item.item);
    if (!piece || contracts::has_equippable(item.components) || contracts::removes_equippable(item.components))
        throw std::invalid_argument("missing equipment sound");
    const auto id = static_cast<unsigned>(PlayerSound::equip_generic) + static_cast<unsigned>(piece->sound);
    return player_sound(static_cast<PlayerSound>(id), at, 1, 1, seed, category);
}
Bytes Wire::dragon_sound(bool fatal, Vec3 at, float pitch, std::int64_t seed) const {
    const int holder = fatal ? (protocol_ == 769 ? 600 : 613) : (protocol_ == 769 ? 495 : 507);
    Writer w;
    w.varint(holder).varint(5).i32(static_cast<int>(at.x * 8)).i32(static_cast<int>(at.y * 8))
        .i32(static_cast<int>(at.z * 8)).f32(5).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}

Bytes Wire::container_sound(contracts::ContainerUse action, Vec3 at, float pitch, std::int64_t seed) const {
    using enum contracts::ContainerUse;
    int holder{}, category = 4;
    switch (action) {
    case bottle_water: holder = 185; category = 6; break;
    case bottle_breath: holder = 186; category = 6; break;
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
Bytes Wire::bulb_sound(const contracts::TraceRecord& e, std::int64_t seed) const {
    const bool place = e.a == 2;
    if (e.kind != contracts::TraceKind::copper_bulb_sound || e.a > 2 || !contracts::within_border(e.pos) ||
        e.pos.y < -4096 || e.pos.y > 4095 ||
        (place ? (e.key.phase != contracts::Phase::commands || !(e.b || e.c)) : (e.b || e.c)))
        throw std::invalid_argument("invalid copper bulb sound");
    // The switch-on and switch-off holders follow the placement holder by three and four.
    const auto holder = (protocol_ == 769 ? 344 : 346) + (place ? 0 : (e.a ? 3 : 4));
    Writer w;
    w.varint(holder).varint(4)
        .i32(e.pos.x * 8 + 4).i32(e.pos.y * 8 + 4).i32(e.pos.z * 8 + 4)
        .f32(1.f).f32(place ? .8f : 1.f).i64(seed);
    return packet(id_->sound, w);
}

Bytes Wire::bell_sound(const contracts::TraceRecord& e, std::int64_t seed) const {
    if (e.kind != contracts::TraceKind::bell_sound || e.a > 1 ||
        !contracts::within_border(e.pos) || e.pos.y < -4096 || e.pos.y > 4095 ||
        (!e.a && (e.b || e.c)) || (e.a && e.key.phase != contracts::Phase::commands))
        throw std::invalid_argument("invalid bell sound");
    // Both versions use holder 156 for ringing and 52 for placement.
    Writer w;
    w.varint(e.a ? 52 : 156).varint(4)
        .i32(e.pos.x * 8 + 4).i32(e.pos.y * 8 + 4).i32(e.pos.z * 8 + 4)
        .f32(e.a ? .65f : 2.f).f32(e.a ? .8f : 1.f).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::scaffold_sound(const contracts::TraceRecord& e, std::int64_t seed) const {
    const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(e.a));
    if (e.kind != contracts::TraceKind::scaffold_place || e.key.phase != contracts::Phase::commands ||
        e.a >> 32 || !state || !gameplay::scaffold::present(*state) || (!e.b && !e.c) ||
        !contracts::within_border(e.pos) || e.pos.y < -4096 || e.pos.y > 4095)
        throw std::invalid_argument("invalid scaffolding placement");
    Writer w;
    w.varint(protocol_ == 769 ? 1220 : 1260).varint(4)
        .i32(e.pos.x * 8 + 4).i32(e.pos.y * 8 + 4).i32(e.pos.z * 8 + 4)
        .f32(1.f).f32(.8f).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::campfire_sound(const contracts::TraceRecord& e, std::int64_t seed) const {
    if (e.kind != contracts::TraceKind::campfire_sound || e.a > 1 ||
        !contracts::within_border(e.pos) || e.pos.y < -4096 || e.pos.y > 4095 ||
        (!e.a && (e.b || e.c)) || (e.a && e.key.phase != contracts::Phase::commands))
        throw std::invalid_argument("invalid campfire sound");
    // Dousing is audible to the player. A placement is predicted locally.
    Writer w;
    w.varint(e.a ? (protocol_ == 769 ? 1613 : 1689) : (protocol_ == 769 ? 604 : 617)).varint(4)
        .i32(e.pos.x * 8 + 4).i32(e.pos.y * 8 + 4).i32(e.pos.z * 8 + 4)
        .f32(1.f).f32(e.a ? .8f : 1.f).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::sponge_sound(const contracts::TraceRecord& e, std::int64_t seed) const {
    const float pitch = e.a == 1 ? std::bit_cast<float>(static_cast<std::uint32_t>(e.b)) : e.a ? .8f : 1.f;
    if (e.kind != contracts::TraceKind::sponge_sound || e.a > 3 ||
        !contracts::within_border(e.pos) || e.pos.y < -4096 || e.pos.y > 4095 ||
        (!e.a && (e.b || e.c)) || (e.a >= 2 && e.key.phase != contracts::Phase::commands) ||
        (e.a == 1 && (e.dimension != contracts::DimensionId::the_nether || e.c || e.b >> 32 ||
                      !(pitch >= .7f && pitch <= 1.2f * .7f))))
        throw std::invalid_argument("invalid sponge event");
    // Holder ids on the wire in absorption, drying, dry and wet placement order.
    constexpr std::array<int, 4> early{1395, 1566, 1393, 1569};
    constexpr std::array<int, 4> late{1436, 1607, 1434, 1610};
    Writer w;
    w.varint((protocol_ == 769 ? early : late)[e.a]).varint(4)
        .i32(e.pos.x * 8 + 4).i32(e.pos.y * 8 + 4).i32(e.pos.z * 8 + 4)
        .f32(1.f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::pot_sound(const contracts::TraceRecord& e, std::int64_t seed) const {
    if (e.kind != contracts::TraceKind::decorated_pot_use || !contracts::pot::valid(e) ||
        !contracts::within_border(e.pos) || e.pos.y < -4096 || e.pos.y > 4096)
        throw std::invalid_argument("invalid decorated pot sound");
    const float pitch = e.a == 1 ? .7f + .5f * static_cast<float>(e.b) / static_cast<float>(e.c) : 1.f;
    Writer w;
    w.varint((protocol_ == 769 ? 410 : 413) + (e.a == 2)).varint(4)
        .i32(e.pos.x * 8 + 4).i32(e.pos.y * 8 + 4).i32(e.pos.z * 8 + 4)
        .f32(1.f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::hook_sound(const contracts::TraceRecord& e, std::int64_t seed) const {
    using namespace contracts::tripwire;
    if (!valid(e) || !contracts::within_border(e.pos) || e.pos.y < -4096 || e.pos.y > 4096)
        throw std::invalid_argument("invalid tripwire sound");
    const auto action = static_cast<Action>(e.a);
    // Wire holder order is attach, click off, click on, detach.
    const auto offset = action == Action::attach ? 0 : action == Action::power_off ? 1 :
                        action == Action::power_on ? 2 : 3;
    Writer w;
    w.varint((protocol_ == 769 ? 1433 : 1474) + offset).varint(4)
        .i32(e.pos.x * 8 + 4).i32(e.pos.y * 8 + 4).i32(e.pos.z * 8 + 4)
        .f32(.4f).f32(pitch(action, e.b)).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::workstation_sound(contracts::WorkstationEvent event, contracts::BlockPos pos, std::int64_t seed) const {
    using enum contracts::WorkstationUse;
    std::int32_t holder;
    switch (event.action) {
    case weave: holder = protocol_ == 769 ? 1470 : 1511; break;
    case map: holder = protocol_ == 769 ? 1471 : 1512; break;
    case cut: holder = protocol_ == 769 ? 1472 : 1513; break;
    case enchant: holder = protocol_ == 769 ? 487 : 499; break;
    default: throw std::invalid_argument("not a workstation sound");
    }
    if (!(event.pitch >= .9f && event.pitch <= 1.f) || (event.action != enchant && event.pitch != 1.f))
        throw std::invalid_argument("invalid workstation pitch");
    const auto center = [](std::int32_t v) { return static_cast<std::int32_t>(std::int64_t{v} * 8 + 4); };
    Writer w;
    w.varint(holder).varint(4).i32(center(pos.x)).i32(center(pos.y)).i32(center(pos.z))
        .f32(1).f32(event.pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::place_shulker_sound(contracts::BlockPos pos, std::int64_t seed) const {
    Writer w;
    w.varint(protocol_ == 769 ? 1407 : 1448).varint(4).i32(pos.x * 8 + 4).i32(pos.y * 8 + 4)
        .i32(pos.z * 8 + 4).f32(1).f32(.8f).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::charge_anchor_sound(contracts::BlockPos pos, std::int64_t seed) const {
    Writer w;
    w.varint(protocol_ == 769 ? 1200 : 1239).varint(4).i32(pos.x * 8 + 4).i32(pos.y * 8 + 4)
        .i32(pos.z * 8 + 4).f32(1).f32(1).i64(seed);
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
Bytes Wire::bundle_sound(contracts::BundleUse action, Vec3 at, float pitch, std::int64_t seed) const {
    using enum contracts::BundleUse;
    // The registered sounds have the same positions in both releases.
    int holder{};
    switch (action) {
    case insert: holder = 225; break;
    case failed: holder = 226; break;
    case extract: holder = 227; break;
    case drop: holder = 224; break;
    }
    if (!holder) throw std::invalid_argument("unknown bundle sound");
    return consume_sound(Writer{}.varint(holder).bytes(), at, action == failed ? 1.f : .8f,
                         action == failed ? 1.f : pitch, seed, SoundCategory::player);
}
Bytes Wire::cake_sound(contracts::CakeUse action, contracts::BlockPos pos, std::int64_t seed) const {
    using enum contracts::CakeUse;
    // Registered holders are one above the recorded zero-based sound id.
    int holder{};
    switch (action) {
    case place_cake: holder = protocol_ == 769 ? 1618 : 1694; break;
    case place_candle: holder = protocol_ == 769 ? 251 : 253; break;
    case add_candle: holder = protocol_ == 769 ? 228 : 230; break;
    case extinguish: holder = protocol_ == 769 ? 248 : 250; break;
    case bite: break;
    }
    if (!holder) throw std::invalid_argument("cake action without sound");
    const bool placement = action == place_cake || action == place_candle;
    Writer w;
    w.varint(holder).varint(4).i32(pos.x * 8 + 4).i32(pos.y * 8 + 4).i32(pos.z * 8 + 4)
        .f32(1).f32(placement ? .8f : 1.f).i64(seed);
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
    case PlayerSound::mace_air: id = v772 ? 862 : 824; break;
    case PlayerSound::mace_ground: id = v772 ? 863 : 825; break;
    case PlayerSound::mace_heavy: id = v772 ? 864 : 826; break;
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
    case PlayerSound::enderman_teleport: id = v772 ? 515 : 503; break;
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
                            std::int32_t y8, std::int32_t z8, float pitch, std::int64_t seed, HostileVoice voice) const {
    using enum contracts::AnimalSpecies;
    const bool modern = protocol_ == 772;
    // Ambient sound holders include the registry offset on the wire.
    int holder{};
    if (!animal) {
        switch (voice) {
        case HostileVoice::endermite: holder = modern ? 517 : 505; break;
        case HostileVoice::husk: holder = modern ? 784 : 758; break;
        case HostileVoice::wither_skeleton: holder = modern ? 1625 : 1584; break;
        case HostileVoice::zombie: holder = modern ? 1702 : 1626; break;
        case HostileVoice::drowned: holder = modern ? 479 : 467; break;
        case HostileVoice::zombified_piglin: holder = modern ? 1714 : 1638; break;
        case HostileVoice::skeleton: holder = modern ? 1323 : 1282; break;
        case HostileVoice::stray: holder = modern ? 1452 : 1411; break;
        case HostileVoice::bogged: holder = 170; break;
        case HostileVoice::spider: holder = modern ? 1425 : 1384; break;
        case HostileVoice::enderman: holder = modern ? 511 : 499; break;
        case HostileVoice::cat: holder = modern ? 255 : 253; break;
        case HostileVoice::horse: holder = modern ? 764 : 739; break;
        case HostileVoice::armor_stand: break;
        case HostileVoice::camel: holder = modern ? 236 : 234; break;
        case HostileVoice::allay: holder = modern ? 2 : 2; break;
        case HostileVoice::hoglin: holder = modern ? 740 : 715; break;
        case HostileVoice::piglin: holder = modern ? 1145 : 1105; break;
        case HostileVoice::piglin_brute: holder = modern ? 1154 : 1114; break;
        case HostileVoice::donkey: holder = modern ? 446 : 443; break;
        case HostileVoice::mule: holder = modern ? 924 : 886; break;
        case HostileVoice::skeleton_horse: holder = modern ? 1326 : 1285; break;
        case HostileVoice::zombie_horse: holder = modern ? 1709 : 1633; break;
        case HostileVoice::llama: holder = modern ? 846 : 809; break;
        case HostileVoice::trader_llama: holder = modern ? 846 : 809; break;
        case HostileVoice::strider: holder = modern ? 1384 : 1343; break;
        case HostileVoice::happy_ghast: holder = modern ? 700 : 0; break;
        case HostileVoice::ghastling: holder = modern ? 628 : 0; break;
        case HostileVoice::pillager: holder = modern ? 1160 : 1120; break;
        case HostileVoice::vindicator: holder = modern ? 1556 : 1515; break;
        case HostileVoice::evoker: holder = modern ? 525 : 513; break;
        case HostileVoice::ravager: holder = modern ? 1219 : 1180; break;
        case HostileVoice::vex: holder = modern ? 1532 : 1491; break;
        case HostileVoice::illusioner: holder = modern ? 789 : 763; break;
        case HostileVoice::wither: holder = modern ? 1620 : 1579; break;
        case HostileVoice::snow_golem: holder = modern ? 1417 : 1376; break;
        case HostileVoice::shulker: holder = modern ? 1307 : 1266; break;
        case HostileVoice::guardian: holder = modern ? 682 : 665; break;
        case HostileVoice::elder_guardian: holder = modern ? 490 : 478; break;
        case HostileVoice::phantom: holder = modern ? 1133 : 1093; break;
        case HostileVoice::giant: break;
        case HostileVoice::creaking: holder = modern ? 377 : 375; break;
        case HostileVoice::bat: holder = modern ? 136 : 136; break;
        case HostileVoice::parrot: holder = modern ? 1091 : 1051; break;
        case HostileVoice::wolf: holder = modern ? 1636 : 1593; break;
        case HostileVoice::ocelot: holder = modern ? 1074 : 1034; break;
        case HostileVoice::turtle: holder = modern ? 1497 : 1456; break;
        case HostileVoice::squid: holder = modern ? 1439 : 1398; break;
        case HostileVoice::glow_squid: holder = modern ? 648 : 631; break;
        case HostileVoice::dolphin: holder = modern ? 436 : 433; break;
        case HostileVoice::axolotl: holder = modern ? 92 : 92; break;
        case HostileVoice::frog: holder = modern ? 597 : 584; break;
        case HostileVoice::tadpole: break;
        case HostileVoice::bee: break;
        case HostileVoice::armadillo: holder = modern ? 58 : 58; break;
        case HostileVoice::goat: holder = modern ? 652 : 635; break;
        case HostileVoice::panda: holder = modern ? 1082 : 1042; break;
        case HostileVoice::fox: holder = modern ? 566 : 553; break;
        case HostileVoice::rabbit: holder = modern ? 1213 : 1174; break;
        case HostileVoice::polar_bear: holder = modern ? 1187 : 1147; break;
        case HostileVoice::mooshroom: holder = modern ? 370 : 368; break;
        case HostileVoice::sniffer: holder = modern ? 1401 : 1360; break;
        case HostileVoice::wandering_trader: holder = modern ? 1566 : 1525; break;
        case HostileVoice::zoglin: holder = modern ? 1696 : 1620; break;
        case HostileVoice::villager: holder = modern ? 1536 : 1495; break;
        case HostileVoice::zombie_villager: holder = modern ? 1719 : 1643; break;
        case HostileVoice::breeze: break; // No call on either release at egg placement.
        case HostileVoice::witch: holder = modern ? 1614 : 1573; break;
        case HostileVoice::blaze: holder = 163; break;
        case HostileVoice::ghast: holder = modern ? 622 : 609; break;
        case HostileVoice::warden: holder = modern ? 1577 : 1536; break;
        case HostileVoice::silverfish: holder = modern ? 1319 : 1278; break;
        case HostileVoice::submerged: case HostileVoice::creeper: case HostileVoice::iron_golem: break;
        }
    } else if (voice == HostileVoice::endermite) switch (*animal) {
    case chicken: holder = modern ? 308 : 306; break;
    case cow: holder = modern ? 370 : 368; break;
    case sheep: holder = modern ? 1293 : 1253; break;
    case pig: holder = modern ? 1139 : 1099; break;
    }
    if (!holder || !std::isfinite(pitch) || pitch <= 0)
        throw std::invalid_argument("invalid spawn egg sound");
    Writer w;
    w.varint(holder).varint(animal || voice == HostileVoice::cat || voice == HostileVoice::villager ||
                            voice == HostileVoice::horse || voice == HostileVoice::camel || voice == HostileVoice::allay
                            || voice == HostileVoice::strider || voice == HostileVoice::armor_stand ||
                            voice == HostileVoice::happy_ghast || voice == HostileVoice::ghastling ||
                            (voice >= HostileVoice::bat && voice <= HostileVoice::wandering_trader) ||
                            (voice >= HostileVoice::donkey && voice <= HostileVoice::trader_llama) ? 6 : 5).i32(x8).i32(y8).i32(z8).f32(animal == cow || voice == HostileVoice::allay ? .4F :
            ((voice >= HostileVoice::donkey && voice <= HostileVoice::trader_llama) || voice == HostileVoice::horse) ?
                .8F : voice == HostileVoice::warden ? 4.F : voice == HostileVoice::ghast ? 5.F : 1.F).f32(pitch).i64(seed);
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
    return hostile_hurt_sound(HostileVoice::endermite, death, x8, y8, z8, pitch, seed);
}
Bytes Wire::hostile_hurt_sound(HostileVoice voice, bool death, std::int32_t x8, std::int32_t y8,
                               std::int32_t z8, float pitch, std::int64_t seed) const {
    // The observed sound holders include the one-based offset.
    const bool early = protocol_ == 769;
    int holder{};
    switch (voice) {
    case HostileVoice::enderman: holder = (early ? 501 : 513) - (death ? 1 : 0); break;
    case HostileVoice::cat: holder = (early ? 259 : 261) - (death ? 4 : 0); break;
    case HostileVoice::horse: holder = death ? (early ? 743 : 769) : (early ? 746 : 772); break;
    case HostileVoice::armor_stand: holder = death ? (early ? 79 : 79) : (early ? 81 : 81); break;
    case HostileVoice::camel: holder = death ? (early ? 237 : 239) : (early ? 239 : 241); break;
    case HostileVoice::allay: holder = death ? (early ? 3 : 3) : (early ? 4 : 4); break;
    case HostileVoice::hoglin: holder = death ? (early ? 719 : 744) : (early ? 720 : 745); break;
    case HostileVoice::piglin: holder = death ? (early ? 1108 : 1148) : (early ? 1110 : 1150); break;
    case HostileVoice::piglin_brute: holder = death ? (early ? 1116 : 1156) : (early ? 1117 : 1157); break;
    case HostileVoice::donkey: holder = death ? (early ? 446 : 449) : (early ? 448 : 451); break;
    case HostileVoice::mule: holder = death ? (early ? 889 : 927) : (early ? 891 : 929); break;
    case HostileVoice::skeleton_horse: holder = death ? (early ? 1286 : 1327) : (early ? 1287 : 1328); break;
    case HostileVoice::zombie_horse: holder = death ? (early ? 1634 : 1710) : (early ? 1635 : 1711); break;
    case HostileVoice::llama: holder = death ? (early ? 812 : 849) : (early ? 814 : 851); break;
    case HostileVoice::trader_llama: holder = death ? (early ? 812 : 849) : (early ? 814 : 851); break;
    case HostileVoice::pillager: holder = death ? (early ? 1122 : 1162) : (early ? 1123 : 1163); break;
    case HostileVoice::vindicator: holder = death ? (early ? 1517 : 1558) : (early ? 1518 : 1559); break;
    case HostileVoice::evoker: holder = death ? (early ? 516 : 528) : (early ? 518 : 530); break;
    case HostileVoice::ravager: holder = death ? (early ? 1183 : 1222) : (early ? 1184 : 1223); break;
    case HostileVoice::vex: holder = death ? (early ? 1493 : 1534) : (early ? 1494 : 1535); break;
    case HostileVoice::illusioner: holder = death ? (early ? 765 : 791) : (early ? 766 : 792); break;
    case HostileVoice::wither: holder = death ? (early ? 1581 : 1622) : (early ? 1582 : 1623); break;
    case HostileVoice::snow_golem: holder = death ? (early ? 1377 : 1418) : (early ? 1378 : 1419); break;
    case HostileVoice::shulker: holder = death ? (early ? 1272 : 1313) : (early ? 1273 : 1314); break;
    case HostileVoice::guardian: holder = death ? (early ? 668 : 685) : (early ? 671 : 688); break;
    case HostileVoice::elder_guardian: holder = death ? (early ? 481 : 493) : (early ? 484 : 496); break;
    case HostileVoice::phantom: holder = death ? (early ? 1095 : 1135) : (early ? 1097 : 1137); break;
    case HostileVoice::creaking: holder = death ? (early ? 379 : 381) : (early ? 384 : 386); break;
    case HostileVoice::giant: holder = death ? (early ? 600 : 613) : (early ? 605 : 618); break;
    case HostileVoice::bat: holder = death ? (early ? 137 : 137) : (early ? 138 : 138); break;
    case HostileVoice::parrot: holder = death ? (early ? 1052 : 1092) : (early ? 1055 : 1095); break;
    case HostileVoice::wolf: holder = death ? (early ? 1594 : 1637) : (early ? 1597 : 1639); break;
    case HostileVoice::ocelot: holder = death ? (early ? 1035 : 1075) : (early ? 1033 : 1073); break;
    case HostileVoice::turtle: holder = death ? (early ? 1457 : 1498) : (early ? 1462 : 1503); break;
    case HostileVoice::squid: holder = death ? (early ? 1399 : 1440) : (early ? 1400 : 1441); break;
    case HostileVoice::glow_squid: holder = death ? (early ? 632 : 649) : (early ? 633 : 650); break;
    case HostileVoice::dolphin: holder = death ? (early ? 436 : 439) : (early ? 438 : 441); break;
    case HostileVoice::axolotl: holder = death ? (early ? 90 : 90) : (early ? 91 : 91); break;
    case HostileVoice::frog: holder = death ? (early ? 585 : 598) : (early ? 587 : 600); break;
    case HostileVoice::tadpole: holder = death ? (early ? 1418 : 1459) : (early ? 1421 : 1462); break;
    case HostileVoice::bee: holder = death ? (early ? 145 : 145) : (early ? 146 : 146); break;
    case HostileVoice::armadillo: holder = death ? (early ? 60 : 60) : (early ? 56 : 56); break;
    case HostileVoice::goat: holder = death ? (early ? 636 : 653) : (early ? 638 : 655); break;
    case HostileVoice::panda: holder = death ? (early ? 1043 : 1083) : (early ? 1049 : 1089); break;
    case HostileVoice::fox: holder = death ? (early ? 555 : 568) : (early ? 557 : 570); break;
    case HostileVoice::rabbit: holder = death ? (early ? 1176 : 1215) : (early ? 1177 : 1216); break;
    case HostileVoice::polar_bear: holder = death ? (early ? 1149 : 1189) : (early ? 1150 : 1190); break;
    case HostileVoice::mooshroom: holder = death ? (early ? 369 : 371) : (early ? 370 : 372); break;
    case HostileVoice::sniffer: holder = death ? (early ? 1362 : 1403) : (early ? 1361 : 1402); break;
    case HostileVoice::wandering_trader: holder = death ? (early ? 1526 : 1567) : (early ? 1530 : 1571); break;
    case HostileVoice::strider: holder = death ? (early ? 1346 : 1387) : (early ? 1347 : 1388); break;
    case HostileVoice::happy_ghast: holder = early ? 0 : death ? 701 : 702; break;
    case HostileVoice::ghastling: holder = early ? 0 : death ? 629 : 630; break;
    case HostileVoice::zoglin: holder = death ? (early ? 1623 : 1699) : (early ? 1624 : 1700); break;
    case HostileVoice::villager: holder = (early ? 1498 : 1539) - int(death); break;
    case HostileVoice::zombie_villager: holder = (early ? 1647 : 1723) - int(death); break;
    case HostileVoice::breeze: holder = death ? 196 : 197; break;
    case HostileVoice::witch: holder = (early ? 1577 : 1618) - (death ? 2 : 0); break;
    case HostileVoice::blaze: holder = 166 - (death ? 1 : 0); break;
    case HostileVoice::ghast: holder = (early ? 611 : 624) - (death ? 1 : 0); break;
    case HostileVoice::warden: holder = (early ? 1543 : 1584) - (death ? 4 : 0); break;
    case HostileVoice::silverfish: holder = (early ? 1280 : 1321) - (death ? 1 : 0); break;
    case HostileVoice::iron_golem: holder = (early ? 776 : 807) - (death ? 1 : 0); break;
    case HostileVoice::spider: holder = (early ? 1386 : 1427) - (death ? 1 : 0); break;
    case HostileVoice::creeper: holder = (early ? 395 : 397) - (death ? 1 : 0); break;
    case HostileVoice::skeleton: holder = (early ? 1293 : 1334) - (death ? 9 : 0); break;
    case HostileVoice::stray: holder = (early ? 1413 : 1454) - (death ? 1 : 0); break;
    case HostileVoice::bogged: holder = 172 - (death ? 1 : 0); break;
    case HostileVoice::endermite: holder = (early ? 507 : 519) - (death ? 1 : 0); break;
    case HostileVoice::husk: holder = (early ? 761 : 787) - (death ? 1 : 0); break;
    case HostileVoice::wither_skeleton: holder = (early ? 1586 : 1627) - (death ? 1 : 0); break;
    case HostileVoice::zombie: holder = (early ? 1636 : 1712) - (death ? 5 : 0); break;
    case HostileVoice::drowned: holder = (early ? 471 : 483) - (death ? 2 : 0); break;
    case HostileVoice::zombified_piglin: holder = (early ? 1641 : 1717) - (death ? 1 : 0); break;
    case HostileVoice::submerged: holder = (early ? 472 : 484) - (death ? 2 : 0); break;
    }
    if (!holder || !std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid hostile sound");
    Writer w;
    w.varint(holder).varint(voice == HostileVoice::iron_golem || voice == HostileVoice::cat || voice == HostileVoice::villager ||
                            voice == HostileVoice::horse || voice == HostileVoice::camel || voice == HostileVoice::allay
                            || voice == HostileVoice::strider || voice == HostileVoice::armor_stand ||
                            voice == HostileVoice::happy_ghast || voice == HostileVoice::ghastling ||
                            voice >= HostileVoice::bat ||
                            (voice >= HostileVoice::donkey && voice <= HostileVoice::trader_llama) ? 6 : 5)
        .i32(x8).i32(y8).i32(z8).f32(voice == HostileVoice::warden ? 4.f : voice == HostileVoice::ghast ? 5.f :
            voice == HostileVoice::allay || voice == HostileVoice::wolf || voice == HostileVoice::mooshroom ? .4f :
            ((voice >= HostileVoice::donkey && voice <= HostileVoice::trader_llama) || voice == HostileVoice::horse || voice == HostileVoice::camel) ?
                .8f : 1.f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::warden_sound(contracts::WardenSound cue, std::int32_t x8, std::int32_t y8,
                         std::int32_t z8, float pitch, std::int64_t seed) const {
    using enum contracts::WardenSound;
    int holder{};
    float volume = 5.f;
    switch (cue) {
    case emerge: holder = 1541; break;
    case dig: holder = 1540; break;
    case listen: holder = 1544; volume = 10; break;
    case listen_angry: holder = 1545; volume = 10; break;
    case sniff: holder = 1550; break;
    case roar: holder = 1549; volume = 3; break;
    case attack: holder = 1538; volume = 10; break;
    case charge: holder = 1552; volume = 3; break;
    case boom: holder = 1551; volume = 3; break;
    case notice: holder = 1554; break;
    case agitated: holder = 1535; break;
    }
    if (!holder || !(pitch >= .8f && pitch <= 1.2f)) throw std::invalid_argument("invalid warden sound");
    Writer w;
    w.varint(holder + (protocol_ == 772 ? 41 : 0)).varint(5)
        .i32(x8).i32(y8).i32(z8).f32(volume).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::slime_sound(SlimeSound cue, std::uint8_t size, bool magma, std::int32_t x8, std::int32_t y8,
                        std::int32_t z8, float pitch, std::int64_t seed) const {
    const bool early = protocol_ == 769;
    const bool small = size == 1;
    int index{};
    switch (cue) {
    case SlimeSound::attack: index = early ? 1295 : 1336; break;
    case SlimeSound::jump:
        index = magma ? (early ? 830 : 868) : small ? (early ? 1353 : 1394) : (early ? 1298 : 1339);
        break;
    case SlimeSound::land:
        index = magma ? (early ? 831 : 869) + small : small ? (early ? 1354 : 1395) : (early ? 1299 : 1340);
        break;
    case SlimeSound::hurt:
        index = magma ? (early ? 828 : 866) + small : small ? (early ? 1352 : 1393) : (early ? 1297 : 1338);
        break;
    case SlimeSound::death:
        index = magma ? (small ? (early ? 817 : 855) : (early ? 827 : 865)) :
                        (small ? (early ? 1351 : 1392) : (early ? 1296 : 1337));
        break;
    }
    if (!index || !size || size > 127 || !std::isfinite(pitch) || pitch <= 0.f)
        throw std::invalid_argument("invalid slime sound");
    Writer w;
    w.varint(index + 1).varint(5).i32(x8).i32(y8).i32(z8)
        .f32(cue == SlimeSound::attack ? 1.f : .4f * size).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}

Bytes Wire::golem_sound(GolemSound cue, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                        float pitch, std::int64_t seed) const {
    int holder{};
    switch (cue) {
    case GolemSound::attack: holder = protocol_ == 769 ? 773 : 804; break;
    case GolemSound::crack: holder = protocol_ == 769 ? 774 : 805; break;
    case GolemSound::repair: holder = protocol_ == 769 ? 777 : 808; break;
    }
    if (!holder || !std::isfinite(pitch) || !(pitch > 0)) throw std::invalid_argument("invalid golem sound");
    Writer w;
    w.varint(holder).varint(6).i32(x8).i32(y8).i32(z8).f32(1).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::creeper_sound(CreeperSound cue, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                          float pitch, std::int64_t seed) const {
    const bool early = protocol_ == 769;
    int holder{};
    switch (cue) {
    case CreeperSound::prime: holder = early ? 396 : 398; break;
    case CreeperSound::flint: holder = early ? 546 : 559; break;
    case CreeperSound::charge: holder = early ? 531 : 543; break;
    }
    if (!holder || !std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid creeper sound");
    Writer w;
    w.varint(holder).varint(5).i32(x8).i32(y8).i32(z8).f32(1).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::villager_sound(contracts::Profession work, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                            float pitch, std::int64_t seed, bool wandering) const {
    using Job = contracts::Profession;
    if (work > Job::weaponsmith || work == Job::nitwit || !(std::abs(pitch) > 0.f && std::abs(pitch) <= 2.f))
        throw std::invalid_argument("invalid villager sound");
    // The work sounds omit both non-working occupations. Refusal and
    // approval have separate holders, carried on the same signed cue.
    const auto base = wandering ? (protocol_ == 769 ? 1531 : 1572) : (protocol_ == 769 ? 1499 : 1540);
    const int index = work == Job::none ? (pitch < 0.f ? 0 : 2) :
        2 + std::to_underlying(work) - int(work > Job::nitwit);
    Writer w;
    w.varint(base + index).varint(6).i32(x8).i32(y8).i32(z8).f32(1.f).f32(std::abs(pitch)).i64(seed);
    return packet(id_->sound, w);
}

Bytes Wire::resident_sound(ResidentSound sound, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                           float pitch, std::int64_t seed) const {
    const bool early = protocol_ == 769;
    const bool cat = sound == ResidentSound::eat;
    const auto id = cat ? (early ? 256 : 258) :
                    sound == ResidentSound::drink ? (early ? 1576 : 1617) :
                    sound == ResidentSound::potion ? (early ? 1578 : 1619) : 0;
    if (!id || !(pitch >= .8f && pitch <= 1.2f) || (cat && pitch != 1.f))
        throw std::invalid_argument("invalid resident sound");
    Writer w;
    w.varint(id).varint(cat ? 6 : 5).i32(x8).i32(y8).i32(z8).f32(1.f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::nether_conversion_sound(contracts::GroundSpecies from, Vec3 at, float pitch, std::int64_t seed) const {
    using enum contracts::GroundSpecies;
    const bool legacy = protocol_ == 769;
    const int sound = from == hoglin ? (legacy ? 718 : 743) :
                      from == piglin ? (legacy ? 1113 : 1153) :
                      from == piglin_brute ? (legacy ? 1119 : 1159) : 0;
    if (!sound || !contracts::within_border(at) || !(pitch >= .8f && pitch <= 1.7f))
        throw std::invalid_argument("invalid nether conversion sound");
    Writer w;
    w.varint(sound).varint(5).i32(static_cast<int>(at.x * 8)).i32(static_cast<int>(at.y * 8))
        .i32(static_cast<int>(at.z * 8)).f32(1).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::piglin_angry_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8, float pitch, std::int64_t seed) const {
    if (!std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid anger pitch");
    Writer w;
    w.varint(protocol_ == 769 ? 1639 : 1715).varint(5).i32(x8).i32(y8).i32(z8).f32(2).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::fish_sound(contracts::FishSpecies species, FishSound cue, std::int32_t x8, std::int32_t y8,
                       std::int32_t z8, float pitch, std::int64_t seed) const {
    using enum FishSound;
    // Sound holders in command, contact and dry movement captures. Zero
    // entries have no matching clientbound packet in that release.
    struct Voices { int ambient, hurt, death, flop; };
    constexpr Voices early[]{{328, 331, 329, 330}, {1208, 1211, 1209, 1210},
                             {1437, 1440, 1438, 1439}, {1166, 1171, 1169, 1170}};
    constexpr Voices late[]{{330, 333, 331, 332}, {1247, 1250, 1248, 1249},
                            {1478, 1481, 1479, 1480}, {0, 1210, 1208, 1209}};
    const bool bucket = cue == fill || cue == empty;
    if ((species != contracts::FishSpecies::none || !bucket) && !contracts::valid_fish_species(species))
        throw std::invalid_argument("invalid fish sound source");
    int holder{};
    if (bucket) holder = cue == fill ? 220 : 214;
    else if (cue == inflate || cue == deflate) {
        if (species == contracts::FishSpecies::pufferfish)
            holder = (protocol_ == 769 ? 1167 : 1206) + (cue == inflate);
    } else {
        const auto& voices = (protocol_ == 769 ? early : late)[std::to_underlying(species) - 1];
        if (cue == ambient) holder = voices.ambient;
        if (cue == hurt) holder = voices.hurt;
        if (cue == death) holder = voices.death;
        if (cue == flop) holder = voices.flop;
    }
    if (!holder || !std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid fish sound");
    Writer w;
    w.varint(holder).varint(6).i32(x8).i32(y8).i32(z8).f32(1).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::crossbow_sound(CrossbowSound cue, std::int32_t x8, std::int32_t y8, std::int32_t z8,
                           float pitch, std::int64_t seed) const {
    using enum CrossbowSound;
    if (cue > shoot || !std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid crossbow sound");
    // The eight consecutive holders start at the crossbow impact sound.
    const auto holder = (protocol_ == 769 ? 399 : 401) + std::to_underlying(cue);
    const float volume = cue >= middle && cue <= quick3 ? .5f : 1.f;
    Writer w;
    w.varint(holder).varint(cue == hit ? 6 : 7).i32(x8).i32(y8).i32(z8).f32(volume).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::skeleton_shoot_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                                 float pitch, std::int64_t seed) const {
    if (!std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid skeleton sound pitch");
    Writer w;
    w.varint(protocol_ == 769 ? 1294 : 1335).varint(5).i32(x8).i32(y8).i32(z8).f32(1).f32(pitch).i64(seed);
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
                         float pitch, std::int64_t seed, bool lingering) const {
    if (!std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid splash potion sound pitch");
    Writer w;
    const int sound = lingering ? (protocol_ == 769 ? 808 : 845) : (protocol_ == 769 ? 1389 : 1430);
    w.varint(sound).varint(lingering ? 6 : 7).i32(x8).i32(y8).i32(z8).f32(0.5f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::pearl_sound(std::int32_t x8, std::int32_t y8, std::int32_t z8,
                        float pitch, std::int64_t seed) const {
    if (!std::isfinite(pitch) || pitch <= 0) throw std::invalid_argument("invalid pearl sound pitch");
    Writer w;
    w.varint(protocol_ == 769 ? 509 : 521).varint(6).i32(x8).i32(y8).i32(z8).f32(0.5f).f32(pitch).i64(seed);
    return packet(id_->sound, w);
}
Bytes Wire::shear_sound(std::int32_t entity_id, bool dispenser, std::int64_t seed, bool bogged, bool golem) const {
    // These are wire holders (registry index plus one).
    const auto sound = golem ? (protocol_ == 769 ? 1380 : 1421) : bogged ? 173 : protocol_ == 769 ? 1256 : 1296;
    return packet(ids_.id(State::play, Bound::clientbound, "sound_entity"),
                  Writer().varint(sound).varint(dispenser ? 4 : 7).varint(entity_id).f32(1).f32(1).i64(seed));
}
Bytes Wire::ghastling_sound(std::int32_t entity_id, std::int64_t seed) const {
    if (protocol_ != 772) throw std::invalid_argument("unsupported ghastling");
    return packet(ids_.id(State::play, Bound::clientbound, "sound_entity"),
                  Writer().varint(631).varint(4).varint(entity_id).f32(1).f32(1).i64(seed));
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
void write_client_data(Writer& out, const nbt::Tag& tag) {
    Writer data;
    nbt::write_network(data, tag);
    if (data.bytes().size() <= max_block_client_data) out.raw(data.bytes());
    else nbt::write_network(out, nbt::Tag::compound());
}

void Wire::block_entity_data(Writer& w, WirePosition at, std::int32_t type, const protocol::nbt::Tag& tag) const {
    w.varint(id_->block_entity_data);
    w.position(at).varint(type);
    write_client_data(w, tag);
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
Bytes Wire::entity_link(std::int32_t body, std::int32_t holder) const {
    if (body <= 0 || holder < 0 || body == holder) throw std::invalid_argument("invalid entity link");
    Writer w;
    w.varint(id_->set_entity_link).i32(body).i32(holder);
    return w.take();
}

Bytes Wire::passengers(std::int32_t vehicle, std::span<const std::int32_t> riders) const {
    Writer w;
    w.varint(id_->set_passengers).varint(vehicle).varint(static_cast<std::int32_t>(riders.size()));
    for (const auto id : riders) w.varint(id);
    return w.bytes();
}
Bytes Wire::teleport_entity(std::int32_t entity, Vec3 pos, Vec3 motion, float yaw, float pitch,
                            std::uint32_t relative, bool grounded) const {
    return packet(id_->teleport_entity, Writer().varint(entity).f64(pos.x).f64(pos.y).f64(pos.z)
        .f64(motion.x).f64(motion.y).f64(motion.z).f32(yaw).f32(pitch).i32(static_cast<std::int32_t>(relative)).boolean(grounded));
}
Bytes Wire::move_vehicle(Vec3 pos, float yaw, float pitch) const {
    return packet(id_->move_vehicle, Writer().f64(pos.x).f64(pos.y).f64(pos.z).f32(yaw).f32(pitch));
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
