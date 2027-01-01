// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"

namespace circuit::server {
struct Wire::Ids {
    std::int32_t status_response, pong_response;
    std::int32_t sb_chat_session, sb_chat_ack;
    std::int32_t sb_cookie, sb_payload, sb_dialog_action{-1};
    std::int32_t login_disconnect, hello, login_compression, login_finished;
    std::int32_t cfg_custom_payload, cfg_disconnect, cfg_finish, cfg_keep_alive, cfg_registry_data, cfg_features,
        cfg_known_packs, cfg_update_tags;
    std::int32_t server_data, initialize_border, border_size, border_lerp, border_center, border_warning_distance, border_warning_delay, ticking_state, ticking_step;
    std::int32_t title, subtitle, actionbar, title_times, clear_titles;
    std::int32_t boss_event;
    std::int32_t update_advancements, select_advancements_tab, sb_seen_advancements;
    std::int32_t command_suggestions, sb_command_suggestion;
    std::int32_t login, set_health, game_event, player_abilities, set_held_slot, spawn_position, set_time, chunk_center,
        chunk_batch_start, chunk_batch_finished, level_chunk, light_update, chunk_biomes, forget_chunk, block_update, block_event, level_event, block_changed_ack,
        player_position, move_vehicle, set_entity_link, set_passengers, player_rotation, player_look_at, keep_alive, system_chat, player_chat, player_info_update, player_info_remove, add_entity,
        set_entity_data, remove_entities, entity_position_sync, teleport_entity, rotate_head, container_set_content, disconnect, take_item_entity,
        horse_screen, open_screen, container_close, container_set_slot, container_set_data, set_cursor_item, set_player_inventory, respawn, combat_kill, damage_event, sb_container_click,
        sb_bundle_item_selected, sb_container_close, sb_container_button_click, sb_container_slot_state_changed, sb_rename_item, sb_select_trade, merchant_offers, update_recipes,
        commands, explode, set_experience, map_item_data, recipe_book_add, recipe_book_remove, recipe_book_settings, place_ghost_recipe, open_book,
        update_mob_effect, remove_mob_effect, update_attributes, sound, block_entity_data, sb_set_beacon, entity_event, set_entity_motion,
        sb_client_information, set_camera, sb_interact, sb_teleport_to_entity, cooldown, set_equipment, animate, sb_swing,
        hurt_animation, level_particles, block_destruction;
    // The orb spawn packet of protocols before 1.21.5's (-1: none; orbs are
    // entities with their value as data).
    std::int32_t add_experience_orb{-1};
    std::int32_t waypoint{-1};
    std::int32_t show_dialog{-1}, clear_dialog{-1};
    // Serverbound play.
    std::int32_t sb_accept_teleportation, sb_move_pos, sb_move_pos_rot, sb_move_rot, sb_move_status,
        sb_player_action, sb_use_item_on, sb_use_item, sb_set_carried_item, sb_pick_block, sb_pick_entity, sb_chunk_batch_received, sb_change_game_mode, sb_set_creative_slot, sb_chat_command,
        sb_chat_command_signed, sb_chat, sb_player_input, sb_move_vehicle, sb_paddle_boat, sb_player_abilities, sb_player_loaded, sb_client_command, sb_player_command,
        sb_recipe_book_seen_recipe, sb_recipe_book_change_settings, sb_place_recipe, sb_edit_book, sb_sign_update, sb_command_block, sb_command_minecart, open_sign_editor;
    std::int32_t sb_structure_block, sb_jigsaw_block, sb_jigsaw_generate;
};

// A text that commands made. One that no packet can hold becomes a notice.
void write_shown(protocol::Writer&, const protocol::nbt::Tag&);

} // namespace circuit::server
