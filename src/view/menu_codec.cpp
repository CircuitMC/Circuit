// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/animal_name.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/merchant.hpp>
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
    // Ordinary stacks have no raw damage entry and need no registry lookup.
    const auto extra = std::ranges::any_of(s.components.added(), [](const auto& part) { return part.type == 3; });
    const bool foreign = !s.components.empty() && s.components.protocol() != protocol_;
    if (!extra && !foreign) {
        components_->write(w, s.damage > 0 ? std::optional(s.damage) : std::nullopt, s.components);
        return;
    }
    const auto* tables = protocol::ContentTables::for_protocol(protocol_);
    const auto name = tables ? tables->item_name(s.item) : std::nullopt;
    const auto mapped = name ? gameplay::items::by_name(*name) : std::nullopt;
    if (foreign || !mapped || !std::in_range<std::uint16_t>(s.damage) ||
        !gameplay::items::valid_damage({*mapped, 1, static_cast<std::uint16_t>(s.damage), s.components})) {
        const std::invalid_argument error(foreign ? "item components of another release" : "inconsistent raw item damage");
        if (!tolerance_ || !tolerance_(error, name.value_or("an unknown item"))) throw error;
        components_->write(w, std::nullopt, {});
        return;
    }
    // The patch already contains the one original damage value.
    components_->write(w, std::nullopt, s.components);
}

Bytes Wire::merchant_offers(std::int32_t window, const contracts::VillageProfile& profile, int standing,
                             const std::function<WireStack(const contracts::ItemStack&)>& convert, unsigned hero, bool regular) const {
    if (window < 1 || !profile.valid()) throw std::invalid_argument("invalid trade window");
    Writer w;
    w.varint(id_->merchant_offers).varint(window).varint(static_cast<std::int32_t>(profile.offers.size()));
    // A cost is an item id, amount and component predicate. It has no
    // removed component list and uses a different order from a slot.
    const auto cost = [&](const contracts::ItemStack& item) {
        const auto value = convert(item);
        if (value.item <= 0 || value.count <= 0 || !value.components.removed().empty() ||
            (!value.components.empty() && value.components.protocol() != protocol_))
            throw std::invalid_argument("unrepresentable trade cost");
        const auto parts = value.components.added();
        const bool damage = value.damage > 0 &&
            std::ranges::none_of(parts, [](const auto& part) { return part.type == 3; });
        w.varint(value.item).varint(value.count).varint(static_cast<std::int32_t>(parts.size()) + int(damage));
        if (damage) w.varint(3).varint(value.damage);
        for (const auto& part : parts) w.varint(part.type).raw(part.value);
    };
    for (const auto& quote : profile.offers) {
        cost(quote.buy);
        const auto result = convert(quote.sell);
        if (result.item <= 0 || result.count <= 0) throw std::invalid_argument("unrepresentable trade result");
        slot(w, result);
        w.boolean(!quote.second.empty());
        if (!quote.second.empty()) cost(quote.second);
        w.boolean(quote.uses >= quote.max_uses).i32(quote.uses).i32(quote.max_uses).i32(quote.xp)
         .i32(gameplay::merchant::adjustment(quote, standing, hero)).f32(quote.price_multiplier).i32(quote.demand);
    }
    w.varint(regular ? profile.data.level : 1).varint(regular ? profile.data.xp : 0).boolean(regular).boolean(regular);
    return w.take();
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
        case attr::Attribute::attack_knockback: return 3;
        case attr::Attribute::attack_speed: return 4;
        case attr::Attribute::block_break_speed: return 5;
        case attr::Attribute::block_interaction_range: return 6;
        case attr::Attribute::burning_time: return 7;
        case attr::Attribute::camera_distance: return 8; // 772 only
        case attr::Attribute::explosion_knockback_resistance: return later ? 9 : 8;
        case attr::Attribute::entity_interaction_range: return later ? 10 : 9;
        case attr::Attribute::fall_damage_multiplier: return later ? 11 : 10;
        case attr::Attribute::gravity: return later ? 14 : 13;
        case attr::Attribute::jump_strength: return later ? 15 : 14;
        case attr::Attribute::knockback_resistance: return later ? 16 : 15;
        case attr::Attribute::luck: return later ? 17 : 16;
        case attr::Attribute::max_absorption: return later ? 18 : 17;
        case attr::Attribute::max_health: return later ? 19 : 18;
        case attr::Attribute::mining_efficiency: return later ? 20 : 19;
        case attr::Attribute::movement_efficiency: return later ? 21 : 20;
        case attr::Attribute::movement_speed: return later ? 22 : 21;
        case attr::Attribute::oxygen_bonus: return later ? 23 : 22;
        case attr::Attribute::safe_fall_distance: return later ? 24 : 23;
        case attr::Attribute::scale: return later ? 25 : 24;
        case attr::Attribute::sneaking_speed: return later ? 26 : 25;
        case attr::Attribute::step_height: return later ? 28 : 27;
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
        w.varint(id(i.attribute)).f64(attr::base(i)).varint(static_cast<std::int32_t>(i.modifiers.size()));
        for (const auto& m : i.modifiers) w.string(m.id.contains(':') ? m.id : "minecraft:" + m.id).f64(m.amount).u8(static_cast<std::uint8_t>(m.operation));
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
void Wire::write_name(Writer& w, const contracts::ComponentPatch* name, std::optional<bool> visible) const {
    if (name) {
        if (!name->empty() && name->protocol() != protocol()) throw std::invalid_argument("invalid entity display name");
        // A text that no client could decode is not shown.
        const bool shown = !name->empty() && gameplay::AnimalName::valid_text(*name);
        w.u8(2).varint(6).boolean(shown);
        if (shown) w.raw(name->added().front().value);
    }
    if (visible) w.u8(3).varint(8).boolean(*visible);
}

namespace {
void wildlife_metadata(Writer& w, const Wire::EquippedData& data, const Wire::EquippedData* previous, int protocol) {
    using namespace contracts::wildlife;
    const auto type = data.species;
    const auto& current = data.wildlife;
    const auto initial = contracts::wildlife::initial(type);
    const auto& last = previous ? previous->wildlife : initial;
    if (!valid(type, current) || (previous && !valid(type, last)))
        throw std::invalid_argument("invalid wildlife update");
    const bool early = protocol == 769;
    const auto number = [&](std::uint8_t key, int value, int before) {
        if (value != before) w.u8(key).varint(1).varint(value);
    };
    const auto byte = [&](std::uint8_t key, std::uint8_t value, std::uint8_t before) {
        if (value != before) w.u8(key).varint(0).u8(value);
    };
    const auto flag = [&](std::uint8_t key, bool value, bool before) {
        if (value != before) w.u8(key).varint(8).boolean(value);
    };
    const auto point = [&](std::uint8_t key, contracts::BlockPos p, contracts::BlockPos old) {
        if (p != old) w.u8(key).varint(10).position(protocol::folded({p.x, p.y, p.z}));
    };
    const auto owner = [&](std::uint8_t key, contracts::PlayerKey who, contracts::PlayerKey old) {
        if (who == old) return;
        const bool present = who != contracts::PlayerKey{};
        w.u8(key).varint(13).boolean(present);
        if (present) w.uuid({who.hi, who.lo});
    };
    const auto pet = [&](const auto& a, const auto& b) {
        const auto f = [](const auto& p) { return (p.owner != contracts::PlayerKey{} ? 4 : 0) | int(p.sitting); };
        byte(17, f(a), f(b));
        owner(18, a.owner, b.owner);
    };
    if (const auto* a = std::get_if<Bat>(&current)) {
        byte(16, a->hanging, previous ? std::get<Bat>(last).hanging : true);
        return;
    }
    if (type != contracts::GroundSpecies::tadpole)
        flag(16, data.young, previous && previous->young);
    if (const auto* a = std::get_if<Parrot>(&current)) {
        const auto& b = std::get<Parrot>(last);
        pet(*a, b);
        number(19, a->variant, b.variant);
    }
    if (const auto* a = std::get_if<Wolf>(&current)) {
        const auto& b = std::get<Wolf>(last);
        pet(*a, b);
        number(20, a->collar, b.collar);
        number(21, a->anger, b.anger);
        if (a->variant != b.variant) w.u8(22).varint(early ? 23 : 24).varint(a->variant + int(early));
        if (!early && a->voice != b.voice) w.u8(23).varint(25).varint(a->voice);
    }
    if (const auto* a = std::get_if<Ocelot>(&current)) flag(17, a->trusting, std::get<Ocelot>(last).trusting);
    if (const auto* a = std::get_if<Turtle>(&current)) {
        const auto& b = std::get<Turtle>(last);
        if (early) point(17, a->home, b.home);
        flag(early ? 18 : 17, a->egg, b.egg);
        flag(early ? 19 : 18, a->digging != 0, b.digging != 0);
        if (early) point(20, a->travel, b.travel);
    }
    if (const auto* a = std::get_if<GlowSquid>(&current))
        number(17, a->dark_ticks, std::get<GlowSquid>(last).dark_ticks);
    if (const auto* a = std::get_if<Dolphin>(&current)) {
        const auto& b = std::get<Dolphin>(last);
        if (early) point(17, a->treasure, b.treasure);
        flag(early ? 18 : 17, a->fed, b.fed);
        number(early ? 19 : 18, a->moisture, b.moisture);
    }
    if (const auto* a = std::get_if<Axolotl>(&current)) {
        const auto& b = std::get<Axolotl>(last);
        number(17, a->variant, b.variant);
        flag(18, a->playing > 0, b.playing > 0);
        flag(19, a->from_bucket, b.from_bucket);
    }
    if (const auto* a = std::get_if<Frog>(&current); a && a->variant != std::get<Frog>(last).variant) {
        constexpr int legacy[]{2, 0, 1};
        w.u8(17).varint(early ? 24 : 26).varint(early ? legacy[a->variant] : a->variant);
    }
    if (std::holds_alternative<Frog>(current) && data.tongue_target != (previous ? previous->tongue_target : 0)) {
        if (data.tongue_target < 0 || data.tongue_target == INT32_MAX)
            throw std::invalid_argument("invalid frog target");
        w.u8(18).varint(20).varint(data.tongue_target ? data.tongue_target + 1 : 0);
    }
    if (const auto* a = std::get_if<Tadpole>(&current))
        flag(16, a->from_bucket, previous && std::get<Tadpole>(last).from_bucket);
    if (const auto* a = std::get_if<Bee>(&current)) {
        const auto& b = std::get<Bee>(last);
        const auto bits = [](const Bee& e) { return (e.rolling ? 2 : 0) | (e.stung ? 4 : 0) | (e.nectar ? 8 : 0); };
        byte(17, bits(*a), bits(b));
        number(18, a->anger, b.anger);
    }
    if (const auto* a = std::get_if<Armadillo>(&current); a && a->state != std::get<Armadillo>(last).state)
        w.u8(17).varint(early ? 28 : 32).varint(a->state);
    if (const auto* a = std::get_if<Sniffer>(&current)) {
        const auto& b = std::get<Sniffer>(last);
        if (a->state != b.state) w.u8(17).varint(early ? 27 : 31).varint(a->state);
        number(18,a->drop_at,b.drop_at);
    }
    if (const auto* a = std::get_if<Goat>(&current)) {
        const auto& b = std::get<Goat>(last);
        if ((a->mode == Goat::airborne) != (b.mode == Goat::airborne))
            w.u8(6).varint(21).varint(a->mode == Goat::airborne ? 6 : 0);
        flag(17, a->screaming, b.screaming);
        flag(18, a->left, b.left);
        flag(19, a->right, b.right);
    }
    if (const auto* a = std::get_if<Panda>(&current)) {
        const auto& b = std::get<Panda>(last);
        number(17,a->unhappy,b.unhappy);
        number(18,a->sneeze,b.sneeze);
        number(19,a->eating,b.eating);
        byte(20, a->main, b.main);
        byte(21, a->hidden, b.hidden);
        const auto bits = [](const Panda& p) {
            return (p.sneeze ? 2 : 0) | (p.roll ? 4 : 0) | (p.sitting ? 8 : 0) | (p.lazy ? 16 : 0);
        };
        byte(22,bits(*a),bits(b));
    }
    if (const auto* a = std::get_if<Fox>(&current)) {
        const auto& b = std::get<Fox>(last);
        number(17, a->snow, b.snow);
        const auto bits = [](const Fox& f) {
            return int(f.sitting) | (f.crouching ? 4 : 0) | (f.interested ? 8 : 0) | (f.pounce ? 16 : 0) |
                   (f.sleeping ? 32 : 0) | (f.digging ? 64 : 0) | (f.defend ? 128 : 0);
        };
        byte(18, bits(*a), bits(b));
        owner(19, a->trusted, b.trusted);
        owner(20, a->second, b.second);
    }
    if (const auto* a = std::get_if<Rabbit>(&current)) number(17, a->variant, std::get<Rabbit>(last).variant);
    if (const auto* a = std::get_if<PolarBear>(&current)) flag(17,a->standing,std::get<PolarBear>(last).standing);
    if (const auto* a = std::get_if<Mooshroom>(&current); a && a->brown != std::get<Mooshroom>(last).brown)
        w.u8(17).varint(4).string(a->brown ? "brown" : "red");
}

void equipped_metadata(Writer& w, const Wire::EquippedData& data, const Wire::EquippedData* previous,
                       int protocol) {
    using enum contracts::GroundSpecies;
    const Wire::EquippedData defaults;
    const auto& old = previous ? *previous : defaults;
    const auto changed = [&](std::uint8_t index, bool value, bool before) {
        if (value != before) w.u8(index).varint(8).boolean(value);
    };
    if (!contracts::equipped_species(data.species) || (previous && previous->species != data.species) ||
        (data.species != strider && (data.boost || data.shivering || data.saddled)) ||
        (data.species != happy_ghast && (data.quad_leash || data.standing_player)) ||
        (data.chested && !contracts::pack_species(data.species)) ||
        (data.species != wither && (data.invulnerable_ticks || data.heads != defaults.heads)) ||
        (data.species != guardian && data.species != elder_guardian && (data.beam_target || data.swimming)) ||
        (data.species != snow_golem && !data.pumpkin) ||
        (data.species != shulker && (data.face || data.peek || data.color != 16)) ||
        (data.species != phantom && data.phantom_size) ||
        (data.species != creaking && (data.heart || data.frozen || data.awake || data.crumbling)) ||
        (data.frozen && !data.awake) || (data.crumbling && !data.heart) ||
        data.face > 5 || data.peek > 100 || data.color > 16 || data.phantom_size < 0 || data.phantom_size > 64 ||
        data.invulnerable_ticks < 0 || data.beam_target < 0 ||
        data.heads[0] < 0 || data.heads[1] < 0 || data.heads[2] < 0 ||
        (contracts::llama_species(data.species) ? data.strength < 1 || data.strength > 5 : data.strength != 0))
        throw std::invalid_argument("invalid equipped actor update");
    if (contracts::wild_species(data.species)) return wildlife_metadata(w, data, previous, protocol);
    switch (data.species) {
    case armor_stand:
        if (data.flags & ~29U) throw std::invalid_argument("invalid armor stand flags");
        if (data.flags != old.flags) w.u8(15).varint(0).u8(data.flags);
        for (unsigned i = 0; i < data.pose.size(); ++i) {
            if (data.pose[i] == old.pose[i]) continue;
            w.u8(static_cast<std::uint8_t>(16 + i)).varint(9);
            for (float angle : data.pose[i]) {
                if (!(std::abs(angle) < 360.f)) throw std::invalid_argument("invalid armor stand angle");
                w.f32(angle);
            }
        }
        break;
    case horse: case camel: case donkey: case mule: case skeleton_horse: case zombie_horse:
    case llama: case trader_llama:
        if ((data.flags & ~(protocol == 769 ? 126U : 122U)) || (data.variant & 255) > 6 ||
            (data.variant >> 8) > 4 || (data.species != horse && data.variant > (contracts::llama_species(data.species) ? 3 : 0)) ||
            (data.species != camel && (data.dashing || data.last_pose)))
            throw std::invalid_argument("invalid mount metadata");
        changed(16, data.young, old.young);
        if (data.flags != old.flags) w.u8(17).varint(0).u8(data.flags);
        if (data.species == horse) {
            if (data.variant != old.variant) w.u8(18).varint(1).varint(data.variant);
        } else if (contracts::pack_species(data.species)) {
            changed(18, data.chested, old.chested);
            if (data.strength != old.strength) w.u8(19).varint(1).varint(data.strength);
            if (data.variant != old.variant) w.u8(20).varint(1).varint(data.variant);
        } else if (data.species == camel) {
            changed(18, data.dashing, old.dashing);
            if (data.last_pose != old.last_pose) w.u8(19).varint(2).varlong(data.last_pose);
        }
        break;
    case allay:
        changed(16, data.dancing, old.dancing);
        changed(17, data.can_duplicate, old.can_duplicate);
        break;
    case hoglin:
        changed(16, data.young, old.young);
        changed(17, data.immune, old.immune);
        break;
    case piglin: case piglin_brute:
        changed(16, data.immune, old.immune);
        if (data.species == piglin) {
            changed(17, data.young, old.young);
            changed(18, data.charging, old.charging);
            changed(19, data.dancing, old.dancing);
        }
        break;
    case pillager: case vindicator: case evoker: case ravager: case illusioner:
        changed(16, data.celebrating, old.celebrating);
        if (data.species == pillager) changed(17, data.charging, old.charging);
        if (data.casting != old.casting) {
            if (data.species == evoker ? data.casting > 3 :
                data.species != illusioner || (data.casting && data.casting != 4 && data.casting != 5))
                throw std::invalid_argument("invalid spell");
            w.u8(17).varint(0).u8(data.casting);
        }
        break;
    case vex:
        if (data.charging != old.charging) w.u8(16).varint(0).u8(data.charging ? 1 : 0);
        break;
    case wither:
        for (unsigned i = 0; i < 3; ++i)
            if (data.heads[i] != old.heads[i]) w.u8(16+i).varint(1).varint(data.heads[i]);
        if (data.invulnerable_ticks != old.invulnerable_ticks) w.u8(19).varint(1).varint(data.invulnerable_ticks);
        break;
    case snow_golem:
        if (data.pumpkin != old.pumpkin) w.u8(16).varint(0).u8(data.pumpkin ? 16 : 0);
        break;
    case shulker:
        if (data.face != old.face) w.u8(16).varint(12).varint(data.face);
        if (data.peek != old.peek) w.u8(17).varint(0).u8(data.peek);
        if (data.color != old.color) w.u8(18).varint(0).u8(data.color);
        break;
    case guardian: case elder_guardian:
        changed(16, data.swimming, old.swimming);
        if (data.beam_target != old.beam_target) w.u8(17).varint(1).varint(data.beam_target);
        break;
    case giant:
        break;
    case creaking:
        changed(16, !data.frozen, !old.frozen);
        changed(17, data.awake, old.awake);
        changed(18, data.crumbling, old.crumbling);
        if (data.heart != old.heart) {
            w.u8(19).varint(11).boolean(data.heart.has_value());
            if (data.heart) w.position(protocol::folded({data.heart->x, data.heart->y, data.heart->z}));
        }
        break;
    case phantom:
        if (data.phantom_size != old.phantom_size) w.u8(16).varint(1).varint(data.phantom_size);
        break;
    case happy_ghast:
        if (protocol != 772) throw std::invalid_argument("unsupported happy ghast");
        changed(16, data.young, old.young);
        changed(17, data.quad_leash, old.quad_leash);
        changed(18, data.standing_player, old.standing_player);
        break;
    case strider:
        if ((data.boost && (data.boost < 140 || data.boost > 980)) || (protocol != 769 && data.saddled))
            throw std::invalid_argument("invalid strider metadata");
        changed(16, data.young, old.young);
        if (data.boost != old.boost) w.u8(17).varint(1).varint(data.boost);
        changed(18, data.shivering, old.shivering);
        if (protocol == 769) changed(19, data.saddled, old.saddled);
        break;
    case zoglin:
        changed(16, data.young, old.young);
        break;
    default: throw std::invalid_argument("unsupported equipped actor");
    }
}
} // namespace
Bytes Wire::player_data(std::int32_t id, const PlayerData& d, const contracts::ComponentPatch* name,
                        std::optional<bool> visible, const EquippedData* actor, const EquippedData* previous) const {
    const auto& [flags, pose, health, particles, ambient, absorption, skin_parts, main_hand,
                 living, air, frozen, sleeping_at, arrows, no_gravity, mob_flags, zombie_baby, converting,
                 skeleton_converting, bogged_sheared, silent, from_bucket, fish_variant,
                 swell_direction, powered, ignited, climbing, player_created, slime_size,
                 carried_block, aggressive, stared, warden_anger, blaze_charge, ghast_charge,
                 witch_drinking, kitten, pet_flags, cat_variant, collar, pet_owner,
                 citizen, infected, refusal, child, curing, left_shoulder, right_shoulder] = d;
    if (mob_flags && absorption) throw std::invalid_argument("conflicting entity metadata at index 15");
    const bool undead = zombie_baby || converting || skeleton_converting || bogged_sheared;
    const bool fish = from_bucket || fish_variant;
    const bool creeper = swell_direction || powered || ignited;
    const bool enderman = carried_block || aggressive || stared;
    const bool pet = kitten || pet_flags || cat_variant || collar || pet_owner;
    const bool merchant = citizen || child || refusal;
    const bool patient = infected || curing;
    if ((!actor && previous) || (actor && (merchant || patient || pet || witch_drinking || fish || creeper ||
        climbing || player_created || slime_size || enderman || warden_anger || blaze_charge || ghast_charge ||
        absorption || skin_parts || main_hand || undead ||
        (mob_flags && actor->species == contracts::GroundSpecies::armor_stand))))
        throw std::invalid_argument("mixed equipment metadata");
    if ((merchant || patient) && (pet || witch_drinking || fish || creeper || climbing || player_created ||
        slime_size || enderman || warden_anger || blaze_charge || ghast_charge || absorption || skin_parts ||
        main_hand || skeleton_converting || bogged_sheared || (merchant && (undead || patient)) ||
        (citizen && !citizen->valid()) || (infected && !infected->valid()) || (refusal && *refusal > 40)))
        throw std::invalid_argument("mixed or invalid villager metadata");
    if ((pet || witch_drinking) && ((pet && witch_drinking) || undead || fish || creeper ||
        climbing || player_created || slime_size || enderman || warden_anger || blaze_charge ||
        ghast_charge || absorption || skin_parts || main_hand ||
        (pet_flags && (*pet_flags & ~5u)) || (cat_variant && *cat_variant > 10) || (collar && *collar > 15)))
        throw std::invalid_argument("invalid witch or cat metadata");
    if ((blaze_charge || ghast_charge) && ((blaze_charge && ghast_charge) || undead || fish ||
            creeper || climbing || player_created || slime_size || enderman || warden_anger ||
            absorption || skin_parts || main_hand))
        throw std::invalid_argument("mixed charge metadata");
    if (warden_anger && (*warden_anger > 150 || undead || fish || creeper || climbing || player_created ||
                         slime_size || enderman || absorption || skin_parts || main_hand))
        throw std::invalid_argument("invalid or mixed warden metadata");
    if ((carried_block && *carried_block < 0) ||
        (enderman && (undead || fish || creeper || climbing || player_created || slime_size)))
        throw std::invalid_argument("invalid or mixed enderman metadata");
    if (swell_direction && (*swell_direction < -1 || *swell_direction > 1))
        throw std::invalid_argument("invalid creeper direction");
    if (slime_size && (!*slime_size || *slime_size > 127 || undead || fish || creeper || climbing || player_created))
        throw std::invalid_argument("invalid or mixed slime metadata");
    if (player_created && (creeper || undead || fish || climbing))
        throw std::invalid_argument("mixed iron golem and other mob metadata");
    if (climbing && (creeper || undead || fish)) throw std::invalid_argument("mixed spider and other mob metadata");
    if (creeper && (undead || fish)) throw std::invalid_argument("mixed creeper and other mob metadata");
    if ((undead || fish || creeper || climbing || player_created || slime_size || enderman) && (absorption || skin_parts || main_hand))
        throw std::invalid_argument("mixed player and mob metadata");
    if (undead && fish) throw std::invalid_argument("mixed fish and undead metadata");
    if ((skeleton_converting && bogged_sheared) || ((skeleton_converting || bogged_sheared) && (zombie_baby || converting)))
        throw std::invalid_argument("conflicting undead metadata at index 16");
    Writer w;
    w.varint(id);
    if (flags) w.u8(0).varint(0).u8(*flags); // index 0 (shared flags), type Byte
    if (air) w.u8(1).varint(1).varint(*air); // index 1 (air supply), type VarInt
    write_name(w, name, visible);
    if (silent) w.u8(4).varint(8).boolean(*silent);
    if (no_gravity) w.u8(5).varint(8).boolean(*no_gravity);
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
    if (mob_flags) w.u8(15).varint(0).u8(*mob_flags);
    if (actor) equipped_metadata(w, *actor, previous, protocol());
    if (zombie_baby) w.u8(16).varint(8).boolean(*zombie_baby);
    if (skeleton_converting) w.u8(16).varint(8).boolean(*skeleton_converting);
    if (bogged_sheared) w.u8(16).varint(8).boolean(*bogged_sheared);
    if (from_bucket) w.u8(16).varint(8).boolean(*from_bucket);
    if (climbing) w.u8(16).varint(0).u8(*climbing ? 1 : 0);
    if (slime_size) w.u8(16).varint(1).varint(*slime_size);
    if (player_created) w.u8(16).varint(0).u8(*player_created ? 1 : 0);
    if (swell_direction) w.u8(16).varint(1).varint(*swell_direction);
    if (blaze_charge) w.u8(16).varint(0).u8(*blaze_charge ? 1 : 0);
    if (ghast_charge) w.u8(16).varint(8).boolean(*ghast_charge);
    if (kitten) w.u8(16).varint(8).boolean(*kitten);
    if (witch_drinking) w.u8(17).varint(8).boolean(*witch_drinking);
    if (pet_flags) w.u8(17).varint(0).u8(*pet_flags);
    if (pet_owner) {
        w.u8(18).varint(13).boolean(pet_owner->has_value());
        if (*pet_owner) w.uuid(**pet_owner);
    }
    if (cat_variant) w.u8(19).varint(22).varint(*cat_variant);
    if (collar) w.u8(22).varint(1).varint(*collar);
    if (warden_anger) w.u8(16).varint(1).varint(*warden_anger);
    if (carried_block) w.u8(16).varint(15).varint(*carried_block);
    if (aggressive) w.u8(17).varint(8).boolean(*aggressive);
    if (stared) w.u8(18).varint(8).boolean(*stared);
    if (fish_variant) w.u8(17).varint(1).varint(*fish_variant);
    if (powered) w.u8(17).varint(8).boolean(*powered);
    if (ignited) w.u8(18).varint(8).boolean(*ignited);
    if (converting) w.u8(18).varint(8).boolean(*converting);
    if (child) w.u8(16).varint(8).boolean(*child);
    if (refusal) w.u8(17).varint(1).varint(*refusal);
    if (curing) w.u8(19).varint(8).boolean(*curing);
    if (citizen || infected) {
        const auto& data = citizen ? *citizen : *infected;
        constexpr std::array<std::uint8_t, std::size(contracts::villager_types)> types{2, 0, 1, 3, 4, 5, 6};
        w.u8(citizen ? 18 : 20).varint(19).varint(types[std::to_underlying(data.type)])
         .varint(std::to_underlying(data.job)).varint(data.level);
    }
    if (absorption) w.u8(15).varint(3).f32(*absorption); // index 15 (a player's absorption), type Float
    if (skin_parts) w.u8(17).varint(0).u8(*skin_parts); // index 17 (the skin parts shown), type Byte
    if (main_hand) w.u8(18).varint(0).u8(*main_hand); // index 18 (the main hand), type Byte
    const auto shoulder = [&](std::uint8_t index, const PlayerData::Shoulder& field) {
        if (!field) return;
        if (actor || mob_flags || undead || fish || creeper || citizen || infected || pet_flags)
            throw std::invalid_argument("shoulder on non-player");
        w.u8(index).varint(16);
        if (*field) w.raw(**field);
        else protocol::nbt::write_network(w, protocol::nbt::Tag::compound());
    };
    shoulder(19, left_shoulder);
    shoulder(20, right_shoulder);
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
Bytes Wire::horse_screen(std::int32_t window, std::int32_t entity, unsigned columns) const {
    // The wire width excludes both equipment slots and the player's inventory.
    if (columns > 5) throw std::invalid_argument("invalid pack width");
    return packet(id_->horse_screen, Writer().varint(window).varint(static_cast<int>(columns)).i32(entity));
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
        // The prefix keeps an operator's own words from naming a key.
        if (reason.starts_with("text:")) reason.remove_prefix(5);
        nbt::write_network(w, nbt::text(std::string(reason)));
    }
    return packet(id_->disconnect, w);
}
Bytes Wire::empty_commands() const {
    // One root node (type 0, no children) as the whole command graph.
    return packet(id_->commands, Writer().varint(1).u8(0).varint(0).varint(0));
}

} // namespace circuit::server
