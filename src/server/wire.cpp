// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/commands.hpp>
#include "../view/wire_ids.hpp"
#include "common_payload.hpp"
#include "refusal.hpp"
#include "text_admission.hpp"
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <format>
#include <stdexcept>

namespace circuit::server {
using protocol::Bound;
using protocol::CodecError;
using protocol::State;
using protocol::Writer;
namespace nbt = protocol::nbt;

Wire::Wire(std::int32_t protocol) : Wire(protocol, server::component_context(protocol)) {}

Wire::Wire(std::int32_t protocol, protocol::ComponentContext components) : protocol_(protocol), ids_([&]() -> const protocol::PacketIds& {
    const auto* ids = protocol::PacketIds::for_protocol(protocol);
    if (!ids) throw std::invalid_argument(std::format("server: no packet table for protocol {}", protocol));
    return *ids;
}()), components_(protocol::ComponentCodec::for_protocol(protocol)), components_ctx_(std::move(components)) {
    if (!components_) throw std::invalid_argument(std::format("server: no component schema for protocol {}", protocol));
    admission_ctx_ = admission_context(*components_, components_ctx_);
    const auto cb = [&](State s, std::string_view n) { return ids_.id(s, Bound::clientbound, n); };
    const auto sb = [&](State s, std::string_view n) { return ids_.id(s, Bound::serverbound, n); };
    auto ids = std::make_shared<Ids>();
    ids->status_response = cb(State::status, "status_response");
    ids->pong_response = cb(State::status, "pong_response");
    ids->login_disconnect = cb(State::login, "login_disconnect");
    ids->hello = cb(State::login, "hello");
    ids->login_compression = cb(State::login, "login_compression");
    ids->login_finished = cb(State::login, "login_finished");
    ids->cfg_custom_payload = cb(State::configuration, "custom_payload");
    ids->cfg_disconnect = cb(State::configuration, "disconnect");
    ids->cfg_finish = cb(State::configuration, "finish_configuration");
    ids->cfg_keep_alive = cb(State::configuration, "keep_alive");
    ids->cfg_registry_data = cb(State::configuration, "registry_data");
    ids->cfg_features = cb(State::configuration, "update_enabled_features");
    ids->cfg_known_packs = cb(State::configuration, "select_known_packs");
    ids->cfg_update_tags = cb(State::configuration, "update_tags");
    ids->login = cb(State::play, "login");
    ids->game_event = cb(State::play, "game_event");
    ids->set_health = cb(State::play, "set_health");
    ids->player_abilities = cb(State::play, "player_abilities");
    ids->set_held_slot = cb(State::play, "set_held_slot");
    ids->spawn_position = cb(State::play, "set_default_spawn_position");
    ids->set_time = cb(State::play, "set_time");
    ids->server_data = cb(State::play, "server_data");
    ids->initialize_border = cb(State::play, "initialize_border");
    ids->border_size = cb(State::play, "set_border_size");
    ids->border_lerp = cb(State::play, "set_border_lerp_size");
    ids->border_center = cb(State::play, "set_border_center");
    ids->border_warning_distance = cb(State::play, "set_border_warning_distance");
    ids->border_warning_delay = cb(State::play, "set_border_warning_delay");
    ids->ticking_state = cb(State::play, "ticking_state");
    ids->ticking_step = cb(State::play, "ticking_step");
    ids->chunk_center = cb(State::play, "set_chunk_cache_center");
    ids->chunk_batch_start = cb(State::play, "chunk_batch_start");
    ids->chunk_batch_finished = cb(State::play, "chunk_batch_finished");
    ids->level_chunk = cb(State::play, "level_chunk_with_light");
    ids->light_update = cb(State::play, "light_update");
    ids->chunk_biomes = cb(State::play, "chunks_biomes");
    ids->forget_chunk = cb(State::play, "forget_level_chunk");
    ids->block_update = cb(State::play, "block_update");
    ids->block_event = cb(State::play, "block_event");
    ids->map_item_data = cb(State::play, "map_item_data");
    ids->level_event = cb(State::play, "level_event");
    ids->block_changed_ack = cb(State::play, "block_changed_ack");
    ids->player_position = cb(State::play, "player_position");
    ids->move_vehicle = cb(State::play, "move_vehicle");
    ids->set_entity_link = cb(State::play, "set_entity_link");
    ids->set_passengers = cb(State::play, "set_passengers");
    ids->player_rotation = cb(State::play, "player_rotation");
    ids->player_look_at = cb(State::play, "player_look_at");
    ids->keep_alive = cb(State::play, "keep_alive");
    ids->system_chat = cb(State::play, "system_chat");
    ids->title = cb(State::play, "set_title_text");
    ids->subtitle = cb(State::play, "set_subtitle_text");
    ids->actionbar = cb(State::play, "set_action_bar_text");
    ids->title_times = cb(State::play, "set_titles_animation");
    ids->clear_titles = cb(State::play, "clear_titles");
    ids->boss_event = cb(State::play, "boss_event");
    ids->player_chat = cb(State::play, "player_chat");
    ids->player_info_update = cb(State::play, "player_info_update");
    ids->player_info_remove = cb(State::play, "player_info_remove");
    if (protocol == 772) {
        ids->waypoint = cb(State::play, "waypoint");
        ids->show_dialog = cb(State::play, "show_dialog");
        ids->clear_dialog = cb(State::play, "clear_dialog");
    }
    ids->add_entity = cb(State::play, "add_entity");
    ids->set_entity_data = cb(State::play, "set_entity_data");
    ids->remove_entities = cb(State::play, "remove_entities");
    ids->entity_position_sync = cb(State::play, "entity_position_sync");
    ids->teleport_entity = cb(State::play, "teleport_entity");
    ids->rotate_head = cb(State::play, "rotate_head");
    ids->container_set_content = cb(State::play, "container_set_content");
    ids->take_item_entity = cb(State::play, "take_item_entity");
    ids->horse_screen = cb(State::play, "horse_screen_open");
    ids->open_screen = cb(State::play, "open_screen");
    ids->container_close = cb(State::play, "container_close");
    ids->container_set_slot = cb(State::play, "container_set_slot");
    ids->container_set_data = cb(State::play, "container_set_data");
    ids->set_cursor_item = cb(State::play, "set_cursor_item");
    ids->set_player_inventory = cb(State::play, "set_player_inventory");
    ids->respawn = cb(State::play, "respawn");
    ids->combat_kill = cb(State::play, "player_combat_kill");
    ids->damage_event = cb(State::play, "damage_event");
    ids->sb_bundle_item_selected = sb(State::play, "bundle_item_selected");
    ids->sb_container_click = sb(State::play, "container_click");
    ids->sb_container_close = sb(State::play, "container_close");
    ids->sb_container_button_click = sb(State::play, "container_button_click");
    ids->sb_container_slot_state_changed = sb(State::play, "container_slot_state_changed");
    ids->sb_rename_item = sb(State::play, "rename_item");
    ids->sb_select_trade = sb(State::play, "select_trade");
    ids->merchant_offers = cb(State::play, "merchant_offers");
    ids->sb_recipe_book_seen_recipe = sb(State::play, "recipe_book_seen_recipe");
    ids->sb_recipe_book_change_settings = sb(State::play, "recipe_book_change_settings");
    ids->sb_place_recipe = sb(State::play, "place_recipe");
    ids->sb_edit_book = sb(State::play, "edit_book");
    ids->sb_sign_update = sb(State::play, "sign_update");
    ids->sb_command_block = sb(State::play, "set_command_block");
    ids->sb_command_minecart = sb(State::play, "set_command_minecart");
    ids->sb_structure_block = sb(State::play, "set_structure_block");
    ids->sb_jigsaw_block = sb(State::play, "set_jigsaw_block");
    ids->sb_jigsaw_generate = sb(State::play, "jigsaw_generate");
    ids->open_sign_editor = cb(State::play, "open_sign_editor");
    ids->update_recipes = cb(State::play, "update_recipes");
    ids->update_advancements = cb(State::play, "update_advancements");
    ids->select_advancements_tab = cb(State::play, "select_advancements_tab");
    ids->sb_seen_advancements = sb(State::play, "seen_advancements");
    ids->recipe_book_add = cb(State::play, "recipe_book_add");
    ids->recipe_book_remove = cb(State::play, "recipe_book_remove");
    ids->recipe_book_settings = cb(State::play, "recipe_book_settings");
    ids->place_ghost_recipe = cb(State::play, "place_ghost_recipe");
    ids->open_book = cb(State::play, "open_book");
    ids->update_mob_effect = cb(State::play, "update_mob_effect");
    ids->remove_mob_effect = cb(State::play, "remove_mob_effect");
    ids->update_attributes = cb(State::play, "update_attributes");
    ids->sound = cb(State::play, "sound");
    ids->block_entity_data = cb(State::play, "block_entity_data");
    ids->sb_set_beacon = sb(State::play, "set_beacon");
    ids->entity_event = cb(State::play, "entity_event");
    ids->set_entity_motion = cb(State::play, "set_entity_motion");
    ids->sb_client_information = sb(State::play, "client_information");
    ids->sb_cookie = sb(State::play, "cookie_response");
    ids->sb_payload = sb(State::play, "custom_payload");
    if (protocol == 772) ids->sb_dialog_action = sb(State::play, "custom_click_action");
    ids->set_camera = cb(State::play, "set_camera");
    ids->cooldown = cb(State::play, "cooldown");
    ids->set_equipment = cb(State::play, "set_equipment");
    ids->animate = cb(State::play, "animate");
    ids->hurt_animation = cb(State::play, "hurt_animation");
    ids->block_destruction = cb(State::play, "block_destruction");
    ids->level_particles = cb(State::play, "level_particles");
    ids->sb_swing = sb(State::play, "swing");
    ids->sb_interact = sb(State::play, "interact");
    ids->sb_teleport_to_entity = sb(State::play, "teleport_to_entity");
    ids->disconnect = cb(State::play, "disconnect");
    ids->commands = cb(State::play, "commands");
    ids->command_suggestions = cb(State::play, "command_suggestions");
    ids->sb_command_suggestion = sb(State::play, "command_suggestion");
    ids->explode = cb(State::play, "explode");
    ids->set_experience = cb(State::play, "set_experience");
    ids->add_experience_orb = ids_.find(State::play, Bound::clientbound, "add_experience_orb").value_or(-1);
    ids->sb_accept_teleportation = sb(State::play, "accept_teleportation");
    ids->sb_move_pos = sb(State::play, "move_player_pos");
    ids->sb_move_pos_rot = sb(State::play, "move_player_pos_rot");
    ids->sb_move_rot = sb(State::play, "move_player_rot");
    ids->sb_move_status = sb(State::play, "move_player_status_only");
    ids->sb_player_action = sb(State::play, "player_action");
    ids->sb_use_item_on = sb(State::play, "use_item_on");
    ids->sb_use_item = sb(State::play, "use_item");
    ids->sb_set_carried_item = sb(State::play, "set_carried_item");
    ids->sb_chunk_batch_received = sb(State::play, "chunk_batch_received");
    ids->sb_change_game_mode = protocol == 772 ? sb(State::play, "change_game_mode") : -1;
    ids->sb_pick_block = sb(State::play, "pick_item_from_block");
    ids->sb_pick_entity = sb(State::play, "pick_item_from_entity");
    ids->sb_set_creative_slot = sb(State::play, "set_creative_mode_slot");
    ids->sb_chat_command = sb(State::play, "chat_command");
    ids->sb_chat_session = sb(State::play, "chat_session_update");
    ids->sb_chat_ack = sb(State::play, "chat_ack");
    ids->sb_chat_command_signed = sb(State::play, "chat_command_signed");
    ids->sb_chat = sb(State::play, "chat");
    ids->sb_player_input = sb(State::play, "player_input");
    ids->sb_move_vehicle = sb(State::play, "move_vehicle");
    ids->sb_paddle_boat = sb(State::play, "paddle_boat");
    ids->sb_player_abilities = sb(State::play, "player_abilities");
    ids->sb_player_loaded = sb(State::play, "player_loaded");
    ids->sb_client_command = sb(State::play, "client_command");
    ids->sb_player_command = sb(State::play, "player_command");
    id_ = std::move(ids);
}

Bytes Wire::packet(std::int32_t id, const Writer& fields) const {
    Writer w;
    w.varint(id);
    w.raw(fields.bytes());
    return w.take();
}

std::string json_escape(std::string_view text) {
    std::string out;
    for (const char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) out += std::format("\\u{:04x}", static_cast<unsigned>(c));
            else out += c;
        }
    }
    return out;
}

Bytes Wire::status_response(std::string_view json) const { return packet(id_->status_response, Writer().string(json)); }
Bytes Wire::pong_response(std::int64_t payload) const { return packet(id_->pong_response, Writer().i64(payload)); }
Bytes Wire::login_disconnect(std::string_view reason) const {
    // The login state carries reasons as JSON text.
    return packet(id_->login_disconnect, Writer().string(refusal::json(reason)));
}
Bytes Wire::login_refused(std::string_view json) const { return packet(id_->login_disconnect, Writer().string(json)); }
Bytes Wire::encryption_request(std::span<const std::byte> public_key, std::span<const std::byte> verify_token,
                               bool should_authenticate) const {
    return packet(id_->hello, Writer().string("", 20).prefixed_bytes(public_key).prefixed_bytes(verify_token).boolean(should_authenticate));
}
Bytes Wire::set_compression(std::int32_t threshold) const { return packet(id_->login_compression, Writer().varint(threshold)); }
Bytes Wire::login_success(Uuid uuid, std::string_view name, const std::vector<ProfileProperty>& properties) const {
    Writer w;
    w.uuid(uuid).string(name, 16).varint(static_cast<std::int32_t>(properties.size()));
    for (const auto& p : properties) {
        w.string(p.name, 64).string(p.value).boolean(p.signature.has_value());
        if (p.signature) w.string(*p.signature, 1024);
    }
    return packet(id_->login_finished, w);
}

Bytes Wire::cookie_request(State state, std::string_view key) const {
    if ((state != State::login && state != State::configuration && state != State::play) ||
        !protocol::valid_identifier(key)) throw std::invalid_argument("cookie request");
    return packet(ids_.id(state, Bound::clientbound, "cookie_request"), Writer().string(key));
}

Bytes Wire::store_cookie(State state, std::string_view key, std::span<const std::byte> value) const {
    if ((state != State::configuration && state != State::play) || !protocol::valid_identifier(key) ||
        value.size() > common::cookie_limit) throw std::invalid_argument("cookie storage");
    return packet(ids_.id(state, Bound::clientbound, "store_cookie"), Writer().string(key).prefixed_bytes(value));
}

Bytes Wire::plugin_message(State state, std::string_view channel, std::span<const std::byte> data) const {
    if ((state != State::configuration && state != State::play) || !protocol::valid_identifier(channel) ||
        data.size() > common::clientbound_limit) throw std::invalid_argument("plugin message");
    const auto id = state == State::configuration ? id_->cfg_custom_payload :
                                                  ids_.id(state, Bound::clientbound, "custom_payload");
    return packet(id, Writer().string(channel).raw(data));
}

Bytes Wire::config_plugin_message(std::string_view channel, std::span<const std::byte> data) const {
    return plugin_message(State::configuration, channel, data);
}
Bytes Wire::transfers_disabled() const {
    return packet(id_->login_disconnect, Writer().string(R"({"translate":"multiplayer.disconnect.transfers_disabled"})"));
}

Bytes Wire::server_links(State state, std::span<const Link> links) const {
    if (state != State::configuration && state != State::play) throw std::invalid_argument("server link state");
    Writer w;
    if (links.size() > 0x7fffffff) throw std::invalid_argument("too many server links");
    w.varint(static_cast<std::int32_t>(links.size()));
    for (const auto& link : links) {
        w.boolean(!link.label);
        if (link.label) nbt::write_network(w, *link.label);
        else {
            if (link.type > LinkType::announcements) throw std::invalid_argument("server link type");
            w.varint(static_cast<std::int32_t>(link.type));
        }
        w.string(link.url);
    }
    return packet(ids_.id(state, Bound::clientbound, "server_links"), w);
}

Bytes Wire::transfer(State state, std::string_view host, std::uint16_t port) const {
    if ((state != State::configuration && state != State::play) || !port) throw std::invalid_argument("transfer destination");
    return packet(ids_.id(state, Bound::clientbound, "transfer"), Writer().string(host).varint(port));
}

Bytes Wire::config_disconnect(std::string_view reason) const {
    Writer w;
    nbt::write_network(w, refusal::component(reason));
    return packet(id_->cfg_disconnect, w);
}
Bytes Wire::config_keep_alive(std::int64_t id) const { return packet(id_->cfg_keep_alive, Writer().i64(id)); }
Bytes Wire::feature_flags(const std::vector<std::string_view>& flags) const {
    Writer w;
    w.varint(static_cast<std::int32_t>(flags.size()));
    for (const auto f : flags) w.string(f);
    return packet(id_->cfg_features, w);
}
Bytes Wire::known_packs(std::string_view version) const {
    return known_packs(version, {});
}
Bytes Wire::known_packs(std::string_view version, std::string_view experiment) const {
    Writer w;
    const auto selected = data::split_experiments(experiment);
    w.varint(static_cast<std::int32_t>(selected.size()) + 1).string("minecraft").string("core").string(version);
    for (const auto name : selected) w.string("minecraft").string(name).string(version);
    return packet(id_->cfg_known_packs, w);
}
Bytes Wire::registry_data(std::string_view registry, const std::vector<std::string_view>& entries) const {
    Writer w;
    w.string(registry).varint(static_cast<std::int32_t>(entries.size()));
    for (const auto e : entries) w.string(e).boolean(false); // data comes from the shared known pack
    return packet(id_->cfg_registry_data, w);
}
Bytes Wire::registry_data(std::string_view registry,
                          const std::vector<std::pair<std::string_view, nbt::Tag>>& entries) const {
    Writer w;
    w.string(registry).varint(static_cast<std::int32_t>(entries.size()));
    for (const auto& [name, data] : entries) {
        w.string(name).boolean(true);
        nbt::write_network(w, data);
    }
    return packet(id_->cfg_registry_data, w);
}
Bytes Wire::registry_data(std::string_view registry,
                          const std::vector<std::pair<std::string_view, std::optional<nbt::Tag>>>& entries) const {
    Writer w;
    w.string(registry).varint(static_cast<std::int32_t>(entries.size()));
    for (const auto& [name, data] : entries) {
        w.string(name).boolean(data.has_value());
        if (data) nbt::write_network(w, *data);
    }
    return packet(id_->cfg_registry_data, w);
}
Bytes Wire::finish_configuration() const { return packet(id_->cfg_finish, Writer()); }

Bytes Wire::update_tags(const std::vector<NumberedTags>& tags, bool play) const {
    Writer w;
    w.varint(static_cast<std::int32_t>(tags.size()));
    for (const auto& r : tags) {
        w.string(r.registry).varint(static_cast<std::int32_t>(r.tags.size()));
        for (const auto& [name, ids] : r.tags) {
            w.string(name).varint(static_cast<std::int32_t>(ids.size()));
            for (const auto id : ids) w.varint(id);
        }
    }
    return packet(play ? ids_.id(State::play, Bound::clientbound, "update_tags") : id_->cfg_update_tags, w);
}

} // namespace circuit::server
