// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/commands.hpp>
#include "wire_ids.hpp"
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
template <class T>
std::expected<std::optional<Intent>, CodecError> done(T value) {
    return std::optional<Intent>{Intent{std::move(value)}};
}
#define TRY(var, expr)                                  \
    auto var = (expr);                                  \
    if (!var) return std::unexpected(var.error());
} // namespace

std::expected<std::optional<Intent>, CodecError> Wire::parse_play(std::int32_t id, protocol::Reader& r,
                                                                    std::size_t* work) const {
    const auto& i = *id_;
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
        TRY(status, r.varint());
        TRY(pos, r.position());
        TRY(face, r.i8());
        TRY(seq, r.varint());
        return done(intent::Dig{*status, *pos, *face, *seq});
    }
    if (id == i.sb_use_item_on) {
        TRY(hand, r.varint());
        TRY(pos, r.position());
        TRY(face, r.varint());
        TRY(cx, r.f32());
        TRY(cy, r.f32());
        TRY(cz, r.f32());
        TRY(inside, r.boolean());
        TRY(border, r.boolean());
        TRY(seq, r.varint());
        return done(intent::UseOn{*hand, *pos, *face, *cx, *cy, *cz, *inside, *seq});
    }
    if (id == i.sb_use_item) {
        TRY(hand, r.varint());
        TRY(seq, r.varint());
        TRY(yaw, r.f32());
        TRY(pitch, r.f32());
        return done(intent::Use{*hand, *seq, *yaw, *pitch});
    }
    if (id == i.sb_set_carried_item) {
        TRY(slot, r.i16());
        return done(intent::HeldSlot{*slot});
    }
    if (id == i.sb_set_creative_slot) {
        TRY(slot, r.i16());
        TRY(count, r.varint());
        intent::CreativeSlot c{*slot, *count, 0, 0, {}, {}};
        if (*count > 0) {
            TRY(it, r.varint());
            c.item = *it;
            // 1.21.5 and later prefix each component value with its length.
            auto patch = components_->read(r, components_ctx_, protocol_ >= 770, work);
            if (!patch) {
                c.refused = patch.error();
                return done(std::move(c)); // the rest of the packet is not read
            }
            c.damage = patch->damage.value_or(0);
            c.components = std::move(patch->rest);
        }
        return done(std::move(c));
    }
    if (id == i.sb_container_click) {
        // Window, state id, slot, button and click type, then the slots the
        // client predicted to change and its predicted carried stack. The
        // server applies the click itself; the prediction only tells it which
        // slots the client may now show wrongly. Protocol 772 sends hashed
        // stacks, whose components the server cannot compare; 769 sends whole
        // stacks with their components.
        TRY(window, r.varint());
        TRY(state, r.varint());
        TRY(slot_index, r.i16());
        TRY(button, r.i8());
        TRY(mode, r.varint());
        intent::ContainerClick click;
        click.window = *window;
        click.state = *state;
        click.slot = *slot_index;
        click.button = *button;
        click.mode = *mode;
        // A predicted stack: nullopt when unreadable; a nullopt inside when
        // its components are hashed.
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
                for (std::int32_t k = 0; k < *removed; ++k)
                    if (!r.varint()) return std::nullopt;
                // Component values are hashed: only a stack without any is known.
                if (*added != 0 || *removed != 0) return std::optional<WireStack>{};
                return std::optional<WireStack>{WireStack{*item, *count, 0}};
            }
            const auto count = r.varint();
            if (!count) return std::nullopt;
            if (*count <= 0) return std::optional<WireStack>{WireStack{}};
            const auto item = r.varint();
            if (!item) return std::nullopt;
            auto patch = components_->read(r, components_ctx_, false, work);
            if (!patch) return std::nullopt; // refused components leave the rest unreadable
            return std::optional<WireStack>{WireStack{*item, *count, patch->damage.value_or(0), std::move(patch->rest)}};
        };
        const auto n = r.varint();
        if (!n || *n < 0 || *n > 128) {
            click.unknown = true;
        } else {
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
        }
        return done(std::move(click));
    }
    if (id == i.sb_client_command) {
        TRY(action, r.varint());
        return done(intent::ClientCommand{*action});
    }
    if (id == i.sb_interact) {
        TRY(entity, r.varint());
        TRY(action, r.varint());
        if (*action == 1) {
            TRY(sneaking, r.boolean());
            if (r.remaining()) return std::unexpected(CodecError::malformed);
            return done(intent::Attack{*entity, *sneaking});
        }
        if (*action != 0 && *action != 2) return std::unexpected(CodecError::malformed);
        std::optional<intent::Interact::Point> point;
        if (*action == 2) {
            TRY(x, r.f32());
            TRY(y, r.f32());
            TRY(z, r.f32());
            if (!std::isfinite(*x) || !std::isfinite(*y) || !std::isfinite(*z)) return std::unexpected(CodecError::malformed);
            point = intent::Interact::Point{*x, *y, *z};
        }
        TRY(hand, r.varint());
        TRY(sneaking, r.boolean());
        if ((*hand != 0 && *hand != 1) || r.remaining()) return std::unexpected(CodecError::malformed);
        return done(intent::Interact{*entity, *hand, *sneaking, point});
    }
    if (id == i.sb_teleport_to_entity) {
        TRY(target, r.uuid());
        return done(intent::TeleportToEntity{*target});
    }
    if (id == i.sb_swing) {
        TRY(hand, r.varint());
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
        if (*chat < 0 || *chat > 2 || *hand < 0 || *hand > 1 || *particles < 0 || *particles > 2 || r.remaining())
            return std::unexpected(CodecError::malformed);
        return done(intent::ClientInformation{*parts, static_cast<std::uint8_t>(*hand), *listings, *distance,
                                              static_cast<std::uint8_t>(*chat)});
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
    if (id == i.sb_rename_item) {
        TRY(name, r.string(32767));
        return done(intent::RenameItem{std::move(*name)});
    }
    if (id == i.sb_set_beacon) {
        intent::SetBeacon b;
        for (auto* power : {&b.primary, &b.secondary}) {
            TRY(present, r.boolean());
            if (*present) {
                TRY(effect, r.varint());
                *power = *effect;
            }
        }
        return done(std::move(b));
    }
    if (id == i.sb_recipe_book_seen_recipe) {
        TRY(display, r.varint());
        return done(intent::RecipeSeen{*display});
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
        TRY(book, r.varint());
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
        if (id == i.sb_chat_command_signed) {
            // Validate the entire payload before dispatching a local command.
            // Signatures and the message chain remain unverified.
            TRY(timestamp, r.i64());
            TRY(salt, r.i64());
            constexpr std::size_t signature_bytes = 256;
            TRY(count, r.length(r.remaining(), 1 + signature_bytes));
            for (std::size_t k = 0; k < *count; ++k) {
                TRY(name, r.string());
                TRY(signature, r.raw(signature_bytes));
            }
            TRY(messages, r.varint());
            if (*messages < 0) return std::unexpected(CodecError::malformed);
            TRY(acknowledged, r.raw(3));
            if (protocol_ == 772) {
                TRY(checksum, r.u8());
            }
            if (r.remaining()) return std::unexpected(CodecError::malformed);
        }
        return done(intent::Command{std::move(*text)});
    }
    if (id == i.sb_chat) {
        TRY(text, r.string(256));
        TRY(timestamp, r.i64());
        TRY(salt, r.i64());
        TRY(signed_message, r.boolean());
        if (*signed_message) {
            TRY(signature, r.raw(256));
        }
        TRY(offset, r.varint());
        if (*offset < 0) return std::unexpected(CodecError::malformed);
        TRY(acknowledged, r.raw(3));
        // No prior signatures on the offline path. Keep an invalid
        // acknowledgement distinct from a structurally malformed packet.
        bool empty = *offset == 0 && std::ranges::all_of(*acknowledged, [](std::byte b) { return b == std::byte{}; });
        if (protocol_ == 772) {
            TRY(checksum, r.u8());
            empty = empty && (*checksum == 0 || *checksum == 1);
        }
        if (r.remaining()) return std::unexpected(CodecError::malformed);
        return done(intent::Chat{std::move(*text), *signed_message, empty});
    }
    if (id == i.sb_player_input) {
        // The shift key sneaks from protocol 770 on; 769 takes it from the
        // player command (client/spectators: its server ignores this one's).
        TRY(flags, r.u8());
        if (protocol_ < 770) return std::optional<Intent>{};
        return done(intent::Sneak{(*flags & 0x20) != 0});
    }
    if (id == i.sb_player_abilities) {
        TRY(flags, r.u8());
        return done(intent::Flying{(*flags & 0x02) != 0});
    }
    if (id == i.sb_player_command) {
        // Entity id, action and jump boost: sprinting, and on protocol 769
        // the shift key, which its sneaking actions list first.
        TRY(entity, r.varint());
        TRY(action, r.varint());
        TRY(boost, r.varint());
        (void)boost;
        if (protocol_ < 770 && (*action == 0 || *action == 1)) return done(intent::Sneak{*action == 0});
        const std::int32_t start = protocol_ >= 770 ? 1 : 3;
        if (*action == start - 1) return done(intent::Wake{});
        if (*action == start) return done(intent::Sprint{true});
        if (*action == start + 1) return done(intent::Sprint{false});
        return std::optional<Intent>{};
    }
    if (id == i.sb_player_loaded) return done(intent::Loaded{});
    return std::optional<Intent>{};
}
#undef TRY

} // namespace circuit::server
