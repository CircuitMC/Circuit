// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/commands.hpp>
#include "wire_ids.hpp"
#include "../server/common_payload.hpp"
#include <circuit/protocol/content.hpp>
#include <circuit/gameplay/items.hpp>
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
// A creative update and a legacy click prediction describe the same stack.
// Preserve an explicit zero or an over-limit value until the next wear.
std::optional<WireStack> projected_stack(std::int32_t version, std::int32_t item,
                                         std::int32_t count, protocol::WirePatch patch) {
    if (!patch.damage) return WireStack{item, count, 0, std::move(patch.rest)};
    const auto* tables = protocol::ContentTables::for_protocol(version);
    const auto name = tables ? tables->item_name(item) : std::nullopt;
    const auto mapped = name ? gameplay::items::by_name(*name) : std::nullopt;
    if (!mapped) return {};
    contracts::ItemStack stack{*mapped, 1, 0, std::move(patch.rest)};
    if (!gameplay::items::assign_damage(stack, version, patch.damage)) return {};
    return WireStack{item, count, stack.damage, std::move(stack.components)};
}

template <class T>
std::expected<std::optional<Intent>, CodecError> done(T value) {
    return std::optional<Intent>{Intent{std::move(value)}};
}
// An enumerated field outside its range fails to decode in both versions.
protocol::Decoded<std::int32_t> choice(protocol::Reader& r, std::int32_t size) {
    const auto value = r.varint();
    if (value && (*value < 0 || *value >= size)) return std::unexpected(CodecError::malformed);
    return value;
}
constexpr std::int32_t hands = 2, faces = 6;
#define TRY(var, expr)                                  \
    auto var = (expr);                                  \
    if (!var) return std::unexpected(var.error());
} // namespace

std::expected<std::optional<Intent>, CodecError> Wire::parse_play(std::int32_t id, protocol::Reader& r,
                                                                    std::size_t* work) const {
    const auto& i = *id_;
    if (id == i.sb_payload) {
        if (const auto result = common::payload(r); !result) return std::unexpected(result.error());
        return std::nullopt;
    }
    if (id >= 0 && id == i.sb_dialog_action) {
        // No plugin consumes the action in a standalone world.
        if (const auto result = common::click(r); !result) return std::unexpected(result.error());
        return std::nullopt;
    }
    if (id == i.sb_cookie) {
        if (const auto result = common::cookie(r); !result) return std::unexpected(result.error());
        // Unsolicited replies are never player commands.
        return std::unexpected(CodecError::malformed);
    }
    if (id == i.sb_move_vehicle) {
        TRY(x, r.f64());
        TRY(y, r.f64());
        TRY(z, r.f64());
        TRY(yaw, r.f32());
        TRY(pitch, r.f32());
        TRY(ground, r.boolean());
        return done(intent::MoveVehicle{{*x, *y, *z}, *yaw, *pitch, *ground});
    }
    if (id == i.sb_paddle_boat) {
        TRY(left, r.boolean());
        TRY(right, r.boolean());
        return done(intent::PaddleBoat{*left, *right});
    }
    if (id == i.sb_accept_teleportation) {
        TRY(t, r.varint());
        return done(intent::ConfirmTeleport{*t});
    }
    if (id == i.sb_move_pos || id == i.sb_move_pos_rot || id == i.sb_move_rot || id == i.sb_move_status) {
        intent::Move m;
        if (id == i.sb_move_pos || id == i.sb_move_pos_rot) {
            TRY(x, r.f64());
            TRY(y, r.f64());
            TRY(z, r.f64());
            m.position = Vec3{*x, *y, *z};
        }
        if (id == i.sb_move_pos_rot || id == i.sb_move_rot) {
            TRY(yaw, r.f32());
            TRY(pitch, r.f32());
            m.rotation = std::pair{*yaw, *pitch};
        }
        TRY(flags, r.u8());
        m.on_ground = (*flags & 1) != 0;
        return done(m);
    }
    if (id == i.sb_player_action) {
        TRY(status, choice(r, 7));
        TRY(pos, r.position());
        TRY(face, r.i8());
        TRY(seq, r.varint());
        return done(intent::Dig{*status, *pos, *face, *seq});
    }
    if (id == i.sb_use_item_on) {
        TRY(hand, choice(r, hands));
        TRY(pos, r.position());
        TRY(face, choice(r, faces));
        TRY(cx, r.f32());
        TRY(cy, r.f32());
        TRY(cz, r.f32());
        TRY(inside, r.boolean());
        TRY(border, r.boolean());
        TRY(seq, r.varint());
        return done(intent::UseOn{*hand, *pos, *face, *cx, *cy, *cz, *inside, *seq});
    }
    if (id == i.sb_use_item) {
        TRY(hand, choice(r, hands));
        TRY(seq, r.varint());
        TRY(yaw, r.f32());
        TRY(pitch, r.f32());
        return done(intent::Use{*hand, *seq, *yaw, *pitch});
    }
    if (id == i.sb_set_carried_item) {
        TRY(slot, r.i16());
        return done(intent::HeldSlot{*slot});
    }
    if (id == i.sb_chunk_batch_received) {
        TRY(chunks, r.f32());
        return done(intent::ChunkRate{*chunks});
    }
    if (id == i.sb_change_game_mode) {
        TRY(mode, r.varint());
        // An unknown mode is survival.
        return done(intent::ModeRequest{static_cast<std::uint8_t>(*mode < 0 || *mode > 3 ? 0 : *mode)});
    }
    if (id == i.sb_pick_block) {
        TRY(pos, r.position());
        TRY(data, r.boolean());
        return done(intent::Pick{*pos, 0, *data});
    }
    if (id == i.sb_pick_entity) {
        TRY(target, r.varint());
        TRY(data, r.boolean());
        return done(intent::Pick{{}, *target, *data});
    }
    if (id == i.sb_set_creative_slot) {
        TRY(slot, r.i16());
        TRY(count, r.varint());
        intent::CreativeSlot c{*slot, *count, 0, 0, {}, {}};
        if (*count > 0) {
            const auto it = r.varint();
            // 1.21.5 and later refuse a broken stack, earlier ones the packet.
            if (!it && protocol_ >= 770) {
                c.refused = "item without a type";
                return done(std::move(c));
            }
            if (!it) return std::unexpected(it.error());
            c.item = *it;
            // 1.21.5 and later prefix each component value with its length.
            auto patch = components_->read(r, admission_ctx_, protocol_ >= 770, work);
            if (!patch) {
                c.refused = patch.error();
                return done(std::move(c)); // the rest of the packet is not read
            }
            auto stack = projected_stack(protocol_, *it, *count, std::move(*patch));
            if (!stack) {
                c.refused = "unrepresentable item damage";
                return done(std::move(c));
            }
            c.damage = stack->damage;
            c.components = std::move(stack->components);
        }
        return done(std::move(c));
    }
    if (id == i.sb_bundle_item_selected) {
        TRY(slot, r.varint());
        TRY(index, r.varint());
        if (protocol_ >= 770 && *index < -1) return std::unexpected(CodecError::malformed);
        if (*slot < 0 || *slot >= 90 || *index < -1 || *index >= 256) return std::optional<Intent>{}; // no such slot
        return done(intent::BundleSelection{*slot, *index});
    }
    if (id == i.sb_container_click) {
        // Window, state id, slot, button and click type, then the slots the
        // client predicted to change and its predicted carried stack. The
        // server applies the click itself; the prediction only tells it which
        // slots the client may now show wrongly. Protocol 772 hashes added
        // values, but still sends the removed types in full.
        TRY(window, r.varint());
        TRY(state, r.varint());
        TRY(slot_index, r.i16());
        TRY(button, r.i8());
        TRY(mode, r.varint());
        if (*mode < 0 || *mode > 6) {
            if (protocol_ < 770) return std::unexpected(CodecError::malformed);
            *mode = 0; // 772 takes an unknown click for an ordinary one
        }
        intent::ContainerClick click;
        click.window = *window;
        click.state = *state;
        click.slot = *slot_index;
        click.button = *button;
        click.mode = *mode;
        // An unreadable boundary loses the rest of the prediction. An
        // unknown stack (inner nullopt) costs just that slot or the cursor.
        using Predicted = std::optional<std::optional<WireStack>>;
        const auto predicted = [&]() -> Predicted {
            if (protocol_ >= 770) {
                const auto present = r.boolean();
                if (!present) return std::nullopt;
                if (!*present) return std::optional<WireStack>{WireStack{}};
                const auto item = r.varint();
                const auto count = r.varint();
                const auto added = r.varint();
                if (!item || !count || !added || *added < 0 || *added > 256) return std::nullopt;
                for (std::int32_t k = 0; k < *added; ++k)
                    if (!r.varint() || !r.i32()) return std::nullopt;
                const auto removed = r.varint();
                if (!removed || *removed < 0 || *removed > 256) return std::nullopt;
                // No added-value hash encoding is recorded yet (PROTOCOL_DATA.md).
                // Never substitute the simulation's whole-patch fingerprint.
                bool known = *added == 0 && *count > 0 && static_cast<std::size_t>(*removed) <= components_->type_count();
                std::vector<std::uint16_t> types;
                if (known) types.reserve(*removed);
                for (std::int32_t k = 0; k < *removed; ++k) {
                    const auto type = r.varint();
                    if (!type) return std::nullopt;
                    if (*type < 0 || static_cast<std::size_t>(*type) >= components_->type_count()) known = false;
                    if (known) types.push_back(static_cast<std::uint16_t>(*type));
                }
                if (!known) return std::optional<WireStack>{};
                std::ranges::sort(types);
                if (std::ranges::adjacent_find(types) != types.end()) return std::optional<WireStack>{};
                return WireStack{*item, *count, 0, contracts::ComponentPatch::make(protocol_, {}, std::move(types), {})};
            }
            const auto count = r.varint();
            if (!count) return std::nullopt;
            if (*count <= 0) return std::optional<WireStack>{WireStack{}};
            const auto item = r.varint();
            if (!item) return std::nullopt;
            auto patch = components_->read(r, components_ctx_, false, work);
            if (!patch) return std::nullopt; // refused components leave the rest unreadable
            return projected_stack(protocol_, *item, *count, std::move(*patch));
        };
        const auto n = r.varint();
        if (!n || *n < 0 || *n > 128) return std::unexpected(CodecError::malformed);
        for (std::int32_t k = 0; k < *n && !click.unknown; ++k) {
            const auto at = r.i16();
            const auto stack = at ? predicted() : Predicted{};
            if (!stack) click.unknown = true;
            else click.changed.emplace_back(*at, *stack);
        }
        if (!click.unknown) {
            if (const auto carried = predicted()) click.carried = *carried;
            else click.unknown = true;
        }
        return done(std::move(click));
    }
    if (id == i.sb_client_command) {
        TRY(action, choice(r, 2));
        return done(intent::ClientCommand{*action});
    }
    if (id == i.sb_interact) {
        TRY(entity, r.varint());
        TRY(action, r.varint());
        if (*action == 1) {
            TRY(sneaking, r.boolean());
                return done(intent::Attack{*entity, *sneaking});
        }
        if (*action != 0 && *action != 2) return std::unexpected(CodecError::malformed);
        std::optional<intent::Interact::Point> point;
        if (*action == 2) {
            TRY(x, r.f32());
            TRY(y, r.f32());
            TRY(z, r.f32());
            point = intent::Interact::Point{*x, *y, *z};
        }
        TRY(hand, choice(r, hands));
        TRY(sneaking, r.boolean());
        // Such a point names no part of the entity, and nothing happens.
        if (point && (!std::isfinite(point->x) || !std::isfinite(point->y) || !std::isfinite(point->z))) return std::optional<Intent>{};
        return done(intent::Interact{*entity, *hand, *sneaking, point});
    }
    if (id == i.sb_teleport_to_entity) {
        TRY(target, r.uuid());
        return done(intent::TeleportToEntity{*target});
    }
    if (id == i.sb_swing) {
        TRY(hand, choice(r, hands));
        return done(intent::Swing{*hand});
    }
    if (id == i.sb_client_information) {
        // Validate the entire settings update before changing any player state.
        TRY(locale, r.string(16));
        TRY(distance, r.i8());
        TRY(chat, r.varint());
        TRY(colors, r.boolean());
        TRY(parts, r.u8());
        TRY(hand, r.varint());
        TRY(filtering, r.boolean());
        TRY(listings, r.boolean());
        TRY(particles, r.varint());
        if (*chat < 0 || *chat > 2 || *hand < 0 || *hand > 1 || *particles < 0 || *particles > 2)
            return std::unexpected(CodecError::malformed);
        return done(intent::ClientInformation{*parts, static_cast<std::uint8_t>(*hand), *listings, *distance,
                                              static_cast<std::uint8_t>(*chat), std::move(*locale)});
    }
    if (id == i.sb_container_close) {
        TRY(window, r.varint());
        return done(intent::ContainerClose{*window});
    }
    if (id == i.sb_container_button_click) {
        TRY(window, r.varint());
        TRY(button, r.varint());
        return done(intent::ContainerButton{*window, *button});
    }
    if (id == i.sb_select_trade) {
        TRY(index, r.varint());
        return done(intent::SelectTrade{*index});
    }
    if (id == i.sb_rename_item) {
        TRY(name, r.string(32767));
        return done(intent::RenameItem{std::move(*name)});
    }
    if (id == i.sb_set_beacon) {
        intent::SetBeacon b;
        for (auto* power : {&b.primary, &b.secondary}) {
            TRY(present, r.boolean());
            if (*present) {
                TRY(effect, choice(r, static_cast<std::int32_t>(gameplay::effects::names().size())));
                *power = *effect;
            }
        }
        return done(std::move(b));
    }
    if (id == i.sb_seen_advancements) {
        TRY(action, r.varint());
        if (*action == 1) return done(intent::AdvancementTab{});
        if (*action != 0) return std::unexpected(CodecError::malformed);
        TRY(tab, r.identifier());
        return done(intent::AdvancementTab{std::move(*tab)});
    }
    if (id == i.sb_recipe_book_seen_recipe) {
        TRY(display, r.varint());
        return done(intent::RecipeSeen{*display});
    }
    if (id == i.sb_command_minecart) {
        TRY(cart, r.varint());
        TRY(command, r.string(32767));
        TRY(track, r.boolean());
        return done(intent::CommandBlock{{}, 0, std::move(*command), static_cast<std::uint8_t>(*track), *cart});
    }
    if (id == i.sb_command_block) {
        TRY(pos, r.position());
        TRY(command, r.string(32767));
        TRY(mode, r.varint());
        TRY(flags, r.u8());
        if (*mode < 0 || *mode > 2) return std::unexpected(CodecError::malformed);
        return done(intent::CommandBlock{*pos, *mode, std::move(*command), static_cast<std::uint8_t>(*flags & 7)});
    }
    if (id == i.sb_structure_block) {
        namespace editor = contracts::editor;
        TRY(pos, r.position());
        TRY(action, r.varint());
        TRY(mode, r.varint());
        if (*action < 0 || *action > 3 || *mode < 0 || *mode > 3) return std::unexpected(CodecError::malformed);
        TRY(name, r.string(32767));
        std::array<std::int32_t, 6> box{};
        for (std::size_t n = 0; n < 6; ++n) {
            TRY(value, r.i8());
            box[n] = std::clamp<std::int32_t>(*value, n < 3 ? -editor::max_offset : 0, n < 3 ? editor::max_offset : editor::max_side);
        }
        TRY(mirror, r.varint());
        TRY(rotation, r.varint());
        if (*mirror < 0 || *mirror > 2 || *rotation < 0 || *rotation > 3) return std::unexpected(CodecError::malformed);
        TRY(metadata, r.string(128));
        TRY(integrity, r.f32());
        TRY(seed, r.varlong());
        TRY(flags, r.u8());
        intent::EditorBlock edit{*pos, static_cast<editor::Action>(*action), {}, {}, false};
        editor::Structure s;
        s.name = name->empty() ? "" : editor::resource_name(*name).value_or("");
        if (s.name.empty()) edit.refused_name = std::move(*name);
        s.metadata = std::move(*metadata);
        s.offset = {box[0], box[1], box[2]};
        s.size = {box[3], box[4], box[5]};
        s.mode = static_cast<editor::Mode>(*mode);
        s.mirror = static_cast<editor::Mirror>(*mirror);
        s.rotation = static_cast<editor::Rotation>(*rotation);
        s.integrity = std::isnan(*integrity) ? *integrity : std::clamp(*integrity, 0.0f, 1.0f);
        s.seed = *seed;
        s.ignore_entities = *flags & 1;
        s.show_air = *flags & 2;
        s.show_box = *flags & 4;
        s.strict = *flags & 8;
        edit.cell = editor::Record(std::move(s));
        return done(std::move(edit));
    }
    if (id == i.sb_jigsaw_block) {
        namespace editor = contracts::editor;
        TRY(pos, r.position());
        editor::Jigsaw j;
        for (auto* field : {&j.name, &j.target, &j.pool}) {
            TRY(text, r.string(32767));
            auto full = editor::resource_name(*text);
            if (!full) return std::unexpected(CodecError::malformed);
            *field = std::move(*full);
        }
        TRY(state, r.string(32767));
        TRY(joint, r.string(32767));
        TRY(selection, r.varint());
        TRY(placement, r.varint());
        j.final_state = std::move(*state);
        j.rollable = *joint == "rollable";
        j.selection = *selection;
        j.placement = *placement;
        return done(intent::EditorBlock{*pos, editor::Action::update, editor::Record(std::move(j)), {}, *joint != "rollable" && *joint != "aligned"});
    }
    if (id == i.sb_jigsaw_generate) {
        TRY(pos, r.position());
        TRY(levels, r.varint());
        TRY(keep, r.boolean());
        return done(intent::JigsawGenerate{*pos, *levels, *keep});
    }
    if (id == i.sb_sign_update) {
        TRY(pos, r.position());
        TRY(front, r.boolean());
        intent::SignUpdate edit{*pos, *front};
        for (auto& line : edit.lines) {
            TRY(text, r.string(384));
            line = std::move(*text);
        }
        return done(std::move(edit));
    }
    // A book's edit: at most 100 pages of 1024 UTF-16 code units and a title
    // of 32; more fails to decode, and the connection closes (client/books).
    if (id == i.sb_edit_book) {
        TRY(hand, r.varint());
        TRY(count, r.varint());
        if (*count < 0 || *count > static_cast<std::int32_t>(contracts::max_book_pages)) return std::unexpected(CodecError::too_large);
        intent::EditBook e{*hand, {}, std::nullopt};
        for (std::int32_t k = 0; k < *count; ++k) {
            TRY(page, r.string(contracts::max_page_units));
            e.pages.push_back(std::move(*page));
        }
        TRY(titled, r.boolean());
        if (*titled) {
            TRY(title, r.string(contracts::max_title_units));
            e.title = std::move(*title);
        }
        return done(std::move(e));
    }
    if (id == i.sb_place_recipe) {
        TRY(window, r.varint());
        TRY(display, r.varint());
        TRY(all, r.boolean());
        return done(intent::PlaceRecipe{*window, *display, *all});
    }
    if (id == i.sb_recipe_book_change_settings) {
        TRY(book, choice(r, 4));
        TRY(open, r.boolean());
        TRY(filtering, r.boolean());
        return done(intent::RecipeBookSettings{*book, *open, *filtering});
    }
    if (id == i.sb_container_slot_state_changed) {
        TRY(slot_index, r.varint());
        TRY(window, r.varint());
        TRY(state, r.boolean());
        return done(intent::SlotState{*window, *slot_index, *state});
    }
    if (id == i.sb_chat_command || id == i.sb_chat_command_signed) {
        TRY(text, r.string(32767));
        intent::Command command{std::move(*text)};
        if (id == i.sb_chat_command_signed) {
            TRY(envelope, signed_chat::read_envelope(r, true, protocol_ == 772));
            command.envelope = std::make_shared<signed_chat::Envelope>(std::move(*envelope));
        }
        return done(std::move(command));
    }
    if (id == i.sb_chat) {
        TRY(text, r.string(256));
        TRY(envelope, signed_chat::read_envelope(r, false, protocol_ == 772));
        const auto& ack = envelope->ack;
        const bool empty = !ack.offset && !ack.mask && (ack.checksum == 0 || ack.checksum == 1);
        return done(intent::Chat{std::move(*text), bool(envelope->signature), empty,
            std::make_shared<signed_chat::Envelope>(std::move(*envelope))});
    }
    if (id == i.sb_player_input) {
        // The shift key sneaks from protocol 770 on; 769 takes it from the
        // player command (client/spectators: its server ignores this one's).
        TRY(flags, r.u8());
        return done(intent::Sneak{protocol_ >= 770 && (*flags & 0x20) != 0,
                                  static_cast<std::uint8_t>(*flags & 15), static_cast<std::uint8_t>(*flags & 127)});
    }
    if (id == i.sb_player_abilities) {
        TRY(flags, r.u8());
        return done(intent::Flying{(*flags & 0x02) != 0});
    }
    if (id == i.sb_player_command) {
        // Entity id, action and jump boost: sprinting, and on protocol 769
        // the shift key, which its sneaking actions list first.
        TRY(entity, r.varint());
        TRY(action, choice(r, protocol_ >= 770 ? 7 : 9));
        TRY(boost, r.varint());
        if (protocol_ < 770 && (*action == 0 || *action == 1)) return done(intent::Sneak{*action == 0});
        const std::int32_t start = protocol_ >= 770 ? 1 : 3;
        if (*action == start - 1) return done(intent::Wake{});
        if (*action == start) return done(intent::Sprint{true});
        if (*action == start + 1) return done(intent::Sprint{false});
        if (*action == start + 2) {
            if (*boost < 0 || *boost > 100) return std::optional<Intent>{}; // no such jump
            return done(intent::MountJump{static_cast<std::uint8_t>(*boost), false});
        }
        if (*action == start + 3) return done(intent::MountJump{0, true});
        if (*action == start + 4) return done(intent::VehicleInventory{});
        if (*action == start + 5) return done(intent::Glide{});
        return std::optional<Intent>{};
    }
    if (id == i.sb_player_loaded) return done(intent::Loaded{});
    // A packet without a use here is not read.
    (void)r.raw(r.remaining());
    return std::optional<Intent>{};
}
#undef TRY

} // namespace circuit::server
