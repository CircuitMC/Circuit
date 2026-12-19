// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/commands.hpp>
#include "wire_ids.hpp"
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

void Wire::slot(Writer& w, const WireStack& s) const {
    w.varint(s.count);
    if (s.count <= 0) return;
    w.varint(s.item);
    components_->write(w, s.damage > 0 ? std::optional(s.damage) : std::nullopt, s.components);
}

void Wire::container_content(Writer& w, std::int32_t window, std::int32_t state_id, const std::vector<WireStack>& slots, const WireStack& carried) const {
    w.varint(id_->container_set_content);
    w.varint(window).varint(state_id).varint(static_cast<std::int32_t>(slots.size()));
    for (const auto& s : slots) slot(w, s);
    slot(w, carried);
}
Bytes Wire::container_content(std::int32_t window, std::int32_t state_id, const std::vector<WireStack>& slots, const WireStack& carried) const {
    Writer w;
    container_content(w, window, state_id, slots, carried);
    return w.take();
}
void Wire::container_slot(Writer& w, std::int32_t window, std::int32_t state_id, std::int16_t index, const WireStack& stack) const {
    w.varint(id_->container_set_slot);
    w.varint(window).varint(state_id).i16(index);
    slot(w, stack);
}
Bytes Wire::container_slot(std::int32_t window, std::int32_t state_id, std::int16_t index, const WireStack& stack) const {
    Writer w;
    container_slot(w, window, state_id, index, stack);
    return w.take();
}
Bytes Wire::container_data(std::int32_t window, std::int16_t property, std::int16_t value) const {
    Writer w;
    w.varint(window).i16(property).i16(value);
    return packet(id_->container_set_data, w);
}
namespace {
void slot_display(Writer& w, const SlotDisplay& d, const std::function<std::int32_t(std::uint16_t)>& item,
                  const std::function<void(Writer&, const WireStack&)>& stack) {
    w.varint(static_cast<std::int32_t>(d.kind));
    switch (d.kind) {
    case SlotDisplay::Kind::empty:
    case SlotDisplay::Kind::any_fuel: return;
    case SlotDisplay::Kind::item: w.varint(item(d.item)); return;
    case SlotDisplay::Kind::item_stack: stack(w, {item(d.stack.item), d.stack.count, d.stack.damage, d.stack.components}); return;
    case SlotDisplay::Kind::tag: w.string(d.tag); return;
    case SlotDisplay::Kind::smithing_trim:
        slot_display(w, d.parts[0], item, stack);
        slot_display(w, d.parts[1], item, stack);
        // A trim pattern by its registry entry (holder: index + 1), or before
        // 1.21.5 its template's display.
        if (d.pattern >= 0) w.varint(d.pattern + 1);
        else slot_display(w, d.parts[2], item, stack);
        return;
    case SlotDisplay::Kind::with_remainder:
        slot_display(w, d.parts[0], item, stack);
        slot_display(w, d.parts[1], item, stack);
        return;
    case SlotDisplay::Kind::composite:
        w.varint(static_cast<std::int32_t>(d.parts.size()));
        for (const auto& p : d.parts) slot_display(w, p, item, stack);
        return;
    }
}
} // namespace

Bytes Wire::recipe_book_settings(const std::array<bool, 8>& settings) const {
    Writer w;
    for (const bool b : settings) w.boolean(b);
    return packet(id_->recipe_book_settings, w);
}

namespace {
// A recipe as clients show it (RecipeDisplay): its kind, then its slots.
void recipe_display(Writer& w, const RecipeDisplay& d, const std::function<std::int32_t(std::uint16_t)>& item,
                    const std::function<void(Writer&, const WireStack&)>& stack) {
    const auto display = [&](const SlotDisplay& s) { slot_display(w, s, item, stack); };
    w.varint(static_cast<std::int32_t>(d.kind));
    switch (d.kind) {
    case RecipeDisplay::Kind::shaped:
        w.varint(d.width).varint(d.height);
        [[fallthrough]];
    case RecipeDisplay::Kind::shapeless:
        w.varint(static_cast<std::int32_t>(d.slots.size()));
        for (const auto& s : d.slots) display(s);
        display(d.result);
        display(d.station);
        break;
    case RecipeDisplay::Kind::furnace:
        display(d.slots.at(0));
        display({.kind = SlotDisplay::Kind::any_fuel});
        display(d.result);
        display(d.station);
        w.varint(d.duration).f32(d.experience);
        break;
    case RecipeDisplay::Kind::stonecutter:
        display(d.slots.at(0));
        display(d.result);
        display(d.station);
        break;
    case RecipeDisplay::Kind::smithing:
        for (std::size_t k = 0; k < 3; ++k) display(d.slots.at(k));
        display(d.result);
        display(d.station);
        break;
    }
}
} // namespace

Bytes Wire::recipe_book_add(std::span<const BookEntry> entries, bool replace, const std::function<std::int32_t(std::uint16_t)>& item) const {
    Writer w;
    const auto stack = [this](Writer& out, const WireStack& s) { slot(out, s); };
    w.varint(static_cast<std::int32_t>(entries.size()));
    for (const auto& e : entries) {
        w.varint(e.display);
        recipe_display(w, e.recipe->display, item, stack);
        w.varint(e.recipe->group).varint(e.recipe->category);
        w.boolean(true).varint(static_cast<std::int32_t>(e.recipe->requirements.size()));
        for (const auto& r : e.recipe->requirements) {
            if (!r.tag.empty()) {
                w.varint(0).string(r.tag);
            } else {
                w.varint(static_cast<std::int32_t>(r.items.size()) + 1);
                for (const auto i : r.items) w.varint(item(i));
            }
        }
        w.u8(e.flags);
    }
    w.boolean(replace);
    return packet(id_->recipe_book_add, w);
}

Bytes Wire::open_book(std::int32_t hand) const {
    Writer w;
    w.varint(hand);
    return packet(id_->open_book, w);
}

Bytes Wire::update_mob_effect(std::int32_t entity, std::int32_t effect, std::int32_t amplifier, std::int32_t duration,
                              std::uint8_t flags) const {
    return packet(id_->update_mob_effect, Writer().varint(entity).varint(effect).varint(amplifier).varint(duration).u8(flags));
}
Bytes Wire::remove_mob_effect(std::int32_t entity, std::int32_t effect) const {
    return packet(id_->remove_mob_effect, Writer().varint(entity).varint(effect));
}

Bytes Wire::update_attributes(std::int32_t entity, std::span<const gameplay::attributes::Instance> attributes) const {
    namespace attr = gameplay::attributes;
    // Attribute ids (PrismarineJS minecraft-data attributes.json, MIT; the
    // registry's order, as both official servers send them:
    // client/attributes): 772 has the camera distance after the burning
    // time, so the later ones are one higher.
    const auto id = [&](attr::Attribute a) -> std::int32_t {
        const bool later = protocol_ >= 772;
        switch (a) {
        case attr::Attribute::armor: return 0;
        case attr::Attribute::armor_toughness: return 1;
        case attr::Attribute::attack_damage: return 2;
        case attr::Attribute::attack_speed: return 4;
        case attr::Attribute::block_interaction_range: return 6;
        case attr::Attribute::burning_time: return 7;
        case attr::Attribute::explosion_knockback_resistance: return later ? 9 : 8;
        case attr::Attribute::entity_interaction_range: return later ? 10 : 9;
        case attr::Attribute::knockback_resistance: return later ? 16 : 15;
        case attr::Attribute::luck: return later ? 17 : 16;
        case attr::Attribute::max_absorption: return later ? 18 : 17;
        case attr::Attribute::max_health: return later ? 19 : 18;
        case attr::Attribute::mining_efficiency: return later ? 20 : 19;
        case attr::Attribute::movement_efficiency: return later ? 21 : 20;
        case attr::Attribute::movement_speed: return later ? 22 : 21;
        case attr::Attribute::oxygen_bonus: return later ? 23 : 22;
        case attr::Attribute::safe_fall_distance: return later ? 24 : 23;
        case attr::Attribute::sneaking_speed: return later ? 26 : 25;
        case attr::Attribute::submerged_mining_speed: return later ? 29 : 28;
        case attr::Attribute::sweeping_damage_ratio: return later ? 30 : 29;
        case attr::Attribute::water_movement_efficiency: return later ? 32 : 31;
        }
        return 0;
    };
    Writer w;
    w.varint(entity);
    const auto sent = std::ranges::count_if(attributes, [](const attr::Instance& i) { return attr::synced(i.attribute); });
    w.varint(static_cast<std::int32_t>(sent));
    for (const auto& i : attributes) {
        if (!attr::synced(i.attribute)) continue;
        w.varint(id(i.attribute)).f64(attr::base(i.attribute)).varint(static_cast<std::int32_t>(i.modifiers.size()));
        for (const auto& m : i.modifiers) w.string(std::format("minecraft:{}", m.id)).f64(m.amount).u8(static_cast<std::uint8_t>(m.operation));
    }
    return packet(id_->update_attributes, w);
}
void Wire::write_particles(Writer& w, std::span<const gameplay::effects::Particle> particles) const {
    // Particle type ids (PrismarineJS minecraft-data particles.json, MIT):
    // the same on both protocols up to infested, the items' and omens' one
    // higher on 772.
    const auto type_id = [&](std::string_view type) -> std::int32_t {
        const bool later = protocol_ >= 772;
        if (type == "small_gust") return 24;
        if (type == "infested") return 32;
        if (type == "item_slime") return later ? 49 : 48;
        if (type == "item_cobweb") return later ? 50 : 49;
        if (type == "raid_omen") return later ? 110 : 109;
        if (type == "trial_omen") return later ? 111 : 110;
        return 20; // entity_effect
    };
    if (particles.size() > INT32_MAX) throw std::length_error("too many effect particles");
    w.u8(10).varint(18).varint(static_cast<std::int32_t>(particles.size()));
    for (const auto& p : particles) {
        w.varint(type_id(p.type));
        if (p.type == "entity_effect") w.i32(static_cast<std::int32_t>(p.color));
    }
}
Bytes Wire::player_data(std::int32_t id, const PlayerData& d) const {
    const auto& [flags, pose, health, particles, ambient, absorption, skin_parts, main_hand, living, air, frozen, sleeping_at, arrows] = d;
    Writer w;
    w.varint(id);
    if (flags) w.u8(0).varint(0).u8(*flags); // index 0 (shared flags), type Byte
    if (air) w.u8(1).varint(1).varint(*air); // index 1 (air supply), type VarInt
    if (pose) w.u8(6).varint(21).varint(*pose); // index 6 (pose), type Pose
    if (frozen) w.u8(7).varint(1).varint(*frozen); // index 7 (frozen ticks), type VarInt
    if (living) w.u8(8).varint(0).u8(*living); // index 8 (living flags), type Byte
    if (health) w.u8(9).varint(3).f32(*health); // index 9 (health), type Float
    if (particles) write_particles(w, *particles);
    if (ambient) w.u8(11).varint(8).boolean(*ambient); // index 11 (ambient effects), type Boolean
    if (arrows) {
        if (*arrows < 0) throw std::invalid_argument("negative arrow count");
        w.u8(12).varint(1).varint(*arrows);
    }
    if (sleeping_at) {
        w.u8(14).varint(11).boolean(sleeping_at->has_value());
        if (*sleeping_at) w.position(**sleeping_at);
    }
    if (absorption) w.u8(15).varint(3).f32(*absorption); // index 15 (a player's absorption), type Float
    if (skin_parts) w.u8(17).varint(0).u8(*skin_parts); // index 17 (the skin parts shown), type Byte
    if (main_hand) w.u8(18).varint(0).u8(*main_hand); // index 18 (the main hand), type Byte
    w.u8(0xFF);
    return packet(id_->set_entity_data, w);
}

Bytes Wire::place_ghost_recipe(std::int32_t window, const BookRecipe& recipe, const std::function<std::int32_t(std::uint16_t)>& item) const {
    Writer w;
    const auto stack = [this](Writer& out, const WireStack& s) { slot(out, s); };
    w.varint(window);
    recipe_display(w, recipe.display, item, stack);
    return packet(id_->place_ghost_recipe, w);
}

Bytes Wire::recipe_book_remove(std::span<const std::int32_t> ids) const {
    Writer w;
    w.varint(static_cast<std::int32_t>(ids.size()));
    for (const auto id : ids) w.varint(id);
    return packet(id_->recipe_book_remove, w);
}

Bytes Wire::update_recipes(const std::vector<PropertySet>& property_sets, const std::vector<StonecutterEntry>& stonecutter) const {
    Writer w;
    w.varint(static_cast<std::int32_t>(property_sets.size()));
    for (const auto& set : property_sets) {
        w.string(set.id);
        w.varint(static_cast<std::int32_t>(set.items.size()));
        for (const auto item : set.items) w.varint(item);
    }
    w.varint(static_cast<std::int32_t>(stonecutter.size()));
    for (const auto& e : stonecutter) {
        // The input as a list of item ids (an id set of n + 1), then the
        // result shown as a stack (slot display 3, item_stack).
        w.varint(static_cast<std::int32_t>(e.input.size()) + 1);
        for (const auto item : e.input) w.varint(item);
        w.varint(3);
        slot(w, e.result);
    }
    return packet(id_->update_recipes, w);
}
void Wire::cursor_item(Writer& w, const WireStack& stack) const {
    w.varint(id_->set_cursor_item);
    slot(w, stack);
}
Bytes Wire::cursor_item(const WireStack& stack) const {
    Writer w;
    cursor_item(w, stack);
    return w.take();
}
Bytes Wire::player_inventory(std::int32_t index, const WireStack& stack) const {
    Writer w;
    w.varint(index);
    slot(w, stack);
    return packet(id_->set_player_inventory, w);
}
Bytes Wire::open_screen(std::int32_t window, std::int32_t menu_type, const protocol::nbt::Tag& title) const {
    Writer w;
    w.varint(window).varint(menu_type);
    protocol::nbt::write_network(w, title);
    return packet(id_->open_screen, w);
}
Bytes Wire::close_screen(std::int32_t window) const { return packet(id_->container_close, Writer().varint(window)); }
Bytes Wire::play_disconnect(std::string_view reason) const {
    Writer w;
    if (reason.starts_with("translate:")) {
        // A key the client translates (see Peer::kick).
        auto t = nbt::Tag::compound();
        t.set("translate", nbt::Tag::string(std::string(reason.substr(10))));
        nbt::write_network(w, t);
    } else {
        nbt::write_network(w, nbt::text(std::string(reason)));
    }
    return packet(id_->disconnect, w);
}
Bytes Wire::empty_commands() const {
    // One root node (type 0, no children) as the whole command graph.
    return packet(id_->commands, Writer().varint(1).u8(0).varint(0).varint(0));
}

} // namespace circuit::server
