// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/animal_bounds.hpp>
#include "checkpoint_format.hpp"
#include "command_storage.hpp"
#include "columns.hpp"
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <set>
#include <unordered_map>
#include <utility>
#include <format>
#include <openssl/evp.h>

namespace circuit::storage {
using gameplay::WorldDump;
using protocol::Reader;
using protocol::Writer;

namespace {
constexpr std::string_view magic{"CIRCKPT\0", 8};
// 79: pig profiles, requires 58 and v15;
// 74: void damage on naturally born livestock, requires activity;
// 73: item contact with Nether portals, requires 62 and v15;
// 65: return from the End, requires 62 and v15;
// 64: item gravity, requires v15;
// 63: per-cow activity and courtship, requires 58;
// 62: pending portal action and cooldown per item, plus a reserved generation flag;
// 61: forced growth and optional love cause per stationary animal, requires 58;
// 60: signed 16-bit hopper cooldowns, player snapshots only;
// 59: one command-origin flag per item, player snapshots only;
// 58: stationary animal records, outside any 57 and 56 markers, base 55 only;
// 57: sequence-only levels retained, followed by 53, 54, 55 or 56 and its base;
// 56: an explicit base (53 to 55) with two additional floats per dropped item;
// 55: v14 worlds add a persistent avatar to each player inventory;
// 54: explicit identity snapshots store the namespace after the world
// entity counter and each persistent UUID after its current logical id;
// 53: beacons have rules of their own: their block entities keep their
// levels, powers and beam, and player inventories an open beacon's payment
// slot;
// 52: player inventories keep the recipe placed into an open crafting
// table's grid;
// 51: player inventories keep the crafting recipes the player knows;
// 50: players' presences name the hotbar slot in their main hand, and maps
// the players who held them with their steps;
// 49: the world keeps its maps, and player inventories an open cartography
// table's slots;
// 48: chiseled bookshelves have rules of their own;
// 47: shulker boxes have rules of their own;
// 46: ender chests have rules of their own, and players their ender
// inventories;
// 45: composters have rules of their own;
// 44: barrels have rules of their own;
// 43: block entities carry a chest's viewers, player inventories the
// container a player views;
// 42: lecterns have rules of their own (their block entities keep the book
// and, in the furnace times, its page);
// 41: player inventories carry an open enchanting table's slots and offers
// and the player's enchantment seed;
// 40: player inventories carry an open anvil's slots, name and cost;
// 39: block entities carry the recipes a furnace cooked;
// 38: entities carry their own random;
// 37: player inventories carry the player's experience;
// 36: entities carry an experience orb's experience and orbs;
// 35: brewing stands have rules of their own (their block entities keep
// their fuel, brew time and ingredient in the furnace times);
// 34: player inventories carry an open loom's slots and pattern;
// 33: player inventories carry an open grindstone's slots;
// 32: crafters have rules of their own; block entities carry a crafter's
// disabled slots and crafting ticks;
// 31: player inventories carry an open smithing table's slots;
// 30: player inventories carry an open stonecutter's slots and recipe;
// 29: player inventories carry an open crafting table's result and grid;
// 28: furnaces, smokers and blast furnaces carry their times;
// 27: levels carry the state random ticks pick positions from;
// 26: the world carries its difficulty;
// 25: entities carry how far they have fallen;
// 24: levels carry their loot tables' random sequences, the world the settings
// new sequences start with;
// 22: levels carry their redstone torches' recent turn-offs;
// 21: entities carry how far pistons pushed them in their last pushed tick;
// 20: boats carry their kind, last state and last vertical move, minecarts
// whether they were in water;
// 19: arrows carry whether they are in the ground, their life and fire;
// 18: items carry their health;
// 17: primed TNT carries its fuse;
// 16: falling blocks carry their block state and fall time;
// 15: entities saved with a column that loaded again record when they come back;
// 14: entities count their ticks, and an item's age may be -32768 (never);
// 13: entities have a kind, positions and velocities are doubles (before:
// 1/4096 block units), and levels carry their random sequence's state;
// 12: the world's weather;
// 11: the world's day time;
// 10: the world's game rules set by commands;
// 9: columns carry the tick their pending ticks wait from (saved) and the
// tick they run again after a reload (versions before 9: saved columns wait
// from the checkpoint's tick);
// 8: tickets carry their type, level and expiry, columns their load and
// simulation levels, and levels their players and last active tick (versions
// before 8 read tickets as forced squares, ticking columns as level 31 and
// border columns as level 33);
// 7: the state is per level (each with its columns, block entities, entities,
// scheduled ticks, block events and counters), and tickets name their level;
// 6: stacks carry their data components; 5: the header names the block
// registry; 4: stacks carry damage, and player inventories follow the
// tickets; 3: hopper block entities carry the tick they last ticked; 2:
// tickets carry a load radius. Versions 1 to 6 are still read, as the
// overworld's state: versions before 5 predate the block registry and hold
// only states that circuit-blocks-1 keeps; versions before 6 have stacks
// without components.
constexpr std::string_view version_4_registry = "circuit-blocks-1";
constexpr std::int32_t max_chunk = 1 << 26;       // block coordinates within ±2^30
constexpr std::int32_t max_section_y = 1 << 26;

std::array<unsigned char, 32> sha256(std::span<const std::byte> bytes) {
    std::array<unsigned char, 32> out{};
    unsigned int length = 0;
    EVP_Digest(bytes.data(), bytes.size(), out.data(), &length, EVP_sha256(), nullptr);
    return out;
}

void pos(Writer& w, contracts::BlockPos p) { w.i32(p.x).i32(p.y).i32(p.z); }

// Packs indices with a fixed width, no entry spanning two longs.
void packed(Writer& w, const std::array<std::uint32_t, 4096>& values, unsigned bits) {
    const unsigned per_long = 64 / bits;
    for (std::size_t base = 0; base < values.size(); base += per_long) {
        std::uint64_t word = 0;
        for (unsigned k = 0; k < per_long && base + k < values.size(); ++k)
            word |= static_cast<std::uint64_t>(values[base + k]) << (k * bits);
        w.i64(static_cast<std::int64_t>(word));
    }
}

// Palette and packed indices of one section, without its y. Empty when the
// section holds only air (value 0), which the format leaves out.
template <class Raw>
std::vector<std::byte> encode_section(Raw raw) {
    std::vector<std::uint32_t> palette;
    std::unordered_map<std::uint32_t, std::uint32_t> index;
    std::array<std::uint32_t, 4096> values{};
    bool any = false;
    for (std::size_t i = 0; i < 4096; ++i) {
        const std::uint32_t v = raw(i);
        any = any || v != 0;
        std::uint32_t at = 0;
        // Palettes are usually tiny: search them before hashing.
        if (palette.size() <= 8) {
            at = static_cast<std::uint32_t>(std::ranges::find(palette, v) - palette.begin());
            if (at == palette.size()) {
                palette.push_back(v);
                if (palette.size() > 8)
                    for (std::uint32_t k = 0; k < palette.size(); ++k) index.emplace(palette[k], k);
            }
        } else {
            const auto [it, fresh] = index.try_emplace(v, static_cast<std::uint32_t>(palette.size()));
            if (fresh) palette.push_back(v);
            at = it->second;
        }
        values[i] = at;
    }
    if (!any) return {};
    Writer w;
    w.varint(static_cast<std::int32_t>(palette.size()));
    for (const auto v : palette) w.varint(static_cast<std::int32_t>(v));
    const auto bits = std::max(1u, static_cast<unsigned>(std::bit_width(palette.size() - 1)));
    if (palette.size() > 1) packed(w, values, bits);
    return w.take();
}

void stack(Writer& w, const contracts::ItemStack& s) {
    w.u16(s.item).u8(s.count).u16(s.damage);
    std::vector<std::byte> patch;
    contracts::write_patch(patch, s.components);
    w.raw(patch);
}

template <class Blocks>
void encode_chunks(Writer& w, const gameplay::LevelDump& l, const detail::CheckpointFormat& format, Blocks blocks) {
    w.varint(static_cast<std::int32_t>(l.chunks.size()));
    for (std::size_t i = 0; i < l.chunks.size(); ++i) {
        const auto& ch = l.chunks[i];
        w.i32(ch.pos.x).i32(ch.pos.z).varint(static_cast<std::int32_t>(ch.generation)).u8(static_cast<std::uint8_t>(ch.level));
        w.u8(ch.load).u8(ch.simulation).varlong(static_cast<std::int64_t>(ch.saved_at)).varlong(static_cast<std::int64_t>(ch.resumes));
        if (format.inhabited_time) {
            if (ch.inhabited_time < 0) throw std::invalid_argument("negative inhabited time");
            w.varlong(ch.inhabited_time);
        } else if (ch.inhabited_time) throw std::invalid_argument("unmarked inhabited time");
        if (format.column_biomes) {
            if (!ch.biomes.accepts(l.dimension)) throw std::invalid_argument("wrong biome dimension");
            const auto names = ch.biomes.palette();
            w.varint(static_cast<std::int32_t>(names.size()));
            for (const auto& key : names) w.string(key, 64);
            w.raw(std::as_bytes(ch.biomes.cells()));
        } else if (ch.biomes) throw std::invalid_argument("unmarked saved biome column");
        const auto sections = blocks(i);
        w.varint(static_cast<std::int32_t>(sections.size()));
        for (const auto& [sy, bytes] : sections) w.i32(sy).raw(bytes);
    }
}

void encode_block_entities(Writer& w, const gameplay::LevelDump& l, detail::CheckpointFormat format) {
    w.varint(static_cast<std::int32_t>(l.block_entities.size()));
    for (const auto& [p, be] : l.block_entities) {
        pos(w, p);
        if (be.spawner && !format.spawners) throw std::invalid_argument("unmarked configured spawner");
        w.u8(static_cast<std::uint8_t>(be.kind)).varlong(static_cast<std::int64_t>(be.order)).varint(static_cast<std::int32_t>(be.slots.size()));
        for (const auto& st : be.slots) stack(w, st);
        if (format.pending_hoppers && be.kind == gameplay::BlockType::hopper) w.i16(be.cooldown);
        else w.u8(static_cast<std::uint8_t>(be.cooldown));
        w.u8(be.signal).i32(static_cast<std::int32_t>(be.moving)).u8(be.progress).u8(be.motion);
        w.varlong(static_cast<std::int64_t>(be.ticked));
        std::vector<std::byte> patch;
        contracts::write_patch(patch, be.components);
        w.raw(patch).prefixed_bytes(be.saved.bytes());
        w.i32(be.lit_time).i32(be.lit_total).i32(be.cook_time).i32(be.cook_total);
        w.u16(be.disabled).i32(be.crafting_ticks);
        w.varint(static_cast<std::int32_t>(be.recipes_used.size()));
        for (const auto& [id, count] : be.recipes_used) w.string(id, 256).varint(count);
        w.varint(static_cast<std::int32_t>(be.viewers.size()));
        for (const auto& v : be.viewers) w.i64(static_cast<std::int64_t>(v.hi)).i64(static_cast<std::int64_t>(v.lo));
        w.u8(be.levels).u8(be.primary).u8(be.secondary).u8(be.beam ? 1 : 0);
        if (format.spawners && be.kind == gameplay::BlockType::other) {
            if (be.spawner) {
                const auto& cage = *be.spawner;
                w.u8(static_cast<std::uint8_t>(cage.species)).i16(cage.delay).i16(cage.min_delay).i16(cage.max_delay)
                    .i16(cage.count).i16(cage.nearby).i16(cage.activation_range).i16(cage.spawn_range);
            } else w.u8(0);
        }
    }
}

detail::CheckpointFormat read_format(Reader& r) {
    auto base = r.i32().value_or(0);
    const bool fluid_targets = base == detail::fluid_targets_format;
    if (fluid_targets) base = r.i32().value_or(0);
    const bool creature_air = base == detail::creature_air_format;
    if (creature_air) base = r.i32().value_or(0);
    const bool endermite_traits = base == detail::endermite_traits_format;
    if (endermite_traits) base = r.i32().value_or(0);
    const bool animal_names = base == detail::animal_names_format;
    if (animal_names) base = r.i32().value_or(0);
    const bool animal_traits = base == detail::animal_traits_format;
    if (animal_traits) base = r.i32().value_or(0);
    const bool animal_profile = base == detail::animal_profile_format;
    if (animal_profile) base = r.i32().value_or(0);
    const bool animal_attacker = base == detail::animal_attacker_format;
    if (animal_attacker) base = r.i32().value_or(0);
    const bool restored_hurt = base == detail::restored_hurt_format;
    if (restored_hurt) base = r.i32().value_or(0);
    const bool creature_fire = base == detail::creature_fire_format;
    if (creature_fire) base = r.i32().value_or(0);
    const bool player_credit = base == detail::player_credit_format;
    if (player_credit) base = r.i32().value_or(0);
    const bool inhabited_time = base == detail::inhabited_time_format;
    if (inhabited_time) base = r.i32().value_or(0);
    const bool splash_effects = base == detail::splash_effect_format;
    if (splash_effects) base = r.i32().value_or(0);
    const bool splashes = base == detail::splash_format;
    if (splashes) base = r.i32().value_or(0);
    const bool farm_variants = base == detail::farm_variant_format;
    if (farm_variants) base = r.i32().value_or(0);
    const bool endermite_activity = base == detail::endermite_activity_format;
    if (endermite_activity) base = r.i32().value_or(0);
    const bool command_storage = base == detail::command_storage_format;
    if (command_storage) base = r.i32().value_or(0);
    const bool endermites = base == detail::endermite_format;
    if (endermites) base = r.i32().value_or(0);
    const bool saved_pearls = base == detail::saved_pearls_format;
    if (saved_pearls) base = r.i32().value_or(0);
    const bool pearls = base == detail::pearl_format;
    if (pearls) base = r.i32().value_or(0);
    const bool bottles = base == detail::bottle_format;
    if (bottles) base = r.i32().value_or(0);
    const bool animal_levels = base == detail::animal_levels_format;
    if (animal_levels) base = r.i32().value_or(0);
    const bool chicken_data = base == detail::chicken_data_format;
    if (chicken_data) base = r.i32().value_or(0);
    const bool eggs = base == detail::egg_format;
    if (eggs) base = r.i32().value_or(0);
    const bool snow_contact = base == detail::snow_contact_format;
    if (snow_contact) base = r.i32().value_or(0);
    const bool snowballs = base == detail::snowball_format;
    if (snowballs) base = r.i32().value_or(0);
    const bool wool_colors = base == detail::wool_color_format;
    if (wool_colors) base = r.i32().value_or(0);
    const bool animal_fractions = base == detail::animal_fraction_format;
    if (animal_fractions) base = r.i32().value_or(0);
    const bool item_owners = base == detail::item_owner_format;
    if (item_owners) base = r.i32().value_or(0);
    const bool animal_effects = base == detail::animal_effect_format;
    if (animal_effects) base = r.i32().value_or(0);
    const bool fixed_wounds = base == detail::fixed_wound_format;
    if (fixed_wounds) base = r.i32().value_or(0);
    const bool arrow_ammo = base == detail::arrow_ammo_format;
    if (arrow_ammo) base = r.i32().value_or(0);
    const bool arrow_fire = base == detail::arrow_fire_format;
    if (arrow_fire) base = r.i32().value_or(0);
    const bool arrow_injuries = base == detail::arrow_injury_format;
    if (arrow_injuries) base = r.i32().value_or(0);
    const bool player_arrows = base == detail::player_arrow_format;
    if (player_arrows) base = r.i32().value_or(0);
    const bool default_mode = base == detail::default_mode_format;
    if (default_mode) base = r.i32().value_or(0);
    const bool adventure = base == detail::adventure_format;
    if (adventure) base = r.i32().value_or(0);
    const bool spawners = base == detail::spawner_format;
    if (spawners) base = r.i32().value_or(0);
    const bool wild = base == detail::wild_format;
    if (wild) base = r.i32().value_or(0);
    const bool landing = base == detail::landing_format;
    if (landing) base = r.i32().value_or(0);
    const bool player_sleep = base == detail::player_sleep_format;
    if (player_sleep) base = r.i32().value_or(0);
    const bool grazing = base == detail::grazing_format;
    if (grazing) base = r.i32().value_or(0);
    const bool sheared = base == detail::sheared_format;
    if (sheared) base = r.i32().value_or(0);
    const bool player_spawn = base == detail::player_spawn_format;
    if (player_spawn) base = r.i32().value_or(0);
    const bool food_follow = base == detail::food_follow_format;
    if (food_follow) base = r.i32().value_or(0);
    const bool pigs = base == detail::pig_format;
    if (pigs) base = r.i32().value_or(0);
    const bool walking_flock = base == detail::walking_flock_format;
    if (walking_flock) base = r.i32().value_or(0);
    const bool avatar_travel = base == detail::avatar_travel_format;
    if (avatar_travel) base = r.i32().value_or(0);
    const bool walking_injuries = base == detail::walking_injuries_format;
    if (walking_injuries) base = r.i32().value_or(0);
    const bool column_biomes = base == detail::column_biomes_format;
    if (column_biomes) base = r.i32().value_or(0);
    const bool animal_injuries = base == detail::animal_injuries_format;
    if (animal_injuries) base = r.i32().value_or(0);
    const bool nether_items = base == detail::nether_items_format;
    if (nether_items) base = r.i32().value_or(0);
    const bool chicken_activity = base == detail::chicken_activity_format;
    if (chicken_activity) base = r.i32().value_or(0);
    const bool sheep_activity = base == detail::sheep_activity_format;
    if (sheep_activity) base = r.i32().value_or(0);
    const bool boss_order = base == detail::boss_order_format;
    if (boss_order) base = r.i32().value_or(0);
    const bool mobile_cows = base == detail::mobile_cows_format;
    if (mobile_cows) base = r.i32().value_or(0);
    const bool bossbars = base == detail::bossbars_format;
    if (bossbars) base = r.i32().value_or(0);
    const bool scoreboard = base == detail::scoreboard_format;
    if (scoreboard) base = r.i32().value_or(0);
    const bool tick_targets = base == detail::tick_targets_format;
    if (tick_targets) base = r.i32().value_or(0);
    const bool item_return = base == detail::item_return_format;
    if (item_return) base = r.i32().value_or(0);
    const bool item_no_gravity = base == detail::item_no_gravity_format;
    if (item_no_gravity) base = r.i32().value_or(0);
    const bool cow_activity = base == detail::cow_activity_format;
    if (cow_activity) base = r.i32().value_or(0);
    const bool item_portals = base == detail::item_portals_format;
    if (item_portals) base = r.i32().value_or(0);
    const bool feeding = base == detail::feeding_format;
    if (feeding) base = r.i32().value_or(0);
    const bool pending_hoppers = base == detail::pending_hoppers_format;
    if (pending_hoppers) base = r.i32().value_or(0);
    const bool summoned_items = base == detail::summoned_items_format;
    if (summoned_items) base = r.i32().value_or(0);
    const bool animals = base == detail::animal_format;
    if (animals) base = r.i32().value_or(0);
    const bool sparse = base == detail::sparse_sequence_format;
    if (sparse) base = r.i32().value_or(0);
    const bool rotations = base == detail::rotation_format;
    if (rotations) base = r.i32().value_or(0);
    return {base, rotations, sparse, animals, summoned_items, pending_hoppers, feeding,
            item_portals, cow_activity, item_no_gravity, item_return, tick_targets, scoreboard, bossbars,
            mobile_cows, boss_order, sheep_activity, chicken_activity, nether_items, animal_injuries, column_biomes, walking_injuries, avatar_travel, walking_flock, pigs, food_follow, player_spawn, sheared, grazing, player_sleep, landing, wild, spawners, adventure, default_mode, player_arrows, arrow_injuries, arrow_fire, arrow_ammo, fixed_wounds, animal_effects, item_owners, animal_fractions, wool_colors, snowballs, snow_contact, eggs, chicken_data, animal_levels, bottles, pearls, saved_pearls, endermites, command_storage, endermite_activity, farm_variants, splashes, splash_effects, inhabited_time, player_credit, creature_fire, restored_hurt, animal_attacker, animal_profile, animal_traits, animal_names, endermite_traits, creature_air, fluid_targets};
}

bool stores_injury(const auto& format, gameplay::EntityKind kind, const gameplay::AnimalPayload& payload) {
    if (payload.fixed_profile()) return format.fixed_wounds;
    const auto& a = payload.activity;
    if (a.walking()) return a.flock_walking() || format.walking_injuries;
    return a.origin == gameplay::animal::BreedOrigin::born &&
           (kind == gameplay::EntityKind::pig || format.animal_injuries);
}

bool stores_activity(const auto& format, gameplay::EntityKind kind) {
    return (kind == gameplay::EntityKind::pig && format.pigs) ||
           (kind == gameplay::EntityKind::cow && format.cow_activity) ||
           (kind == gameplay::EntityKind::sheep && format.sheep_activity) ||
           (kind == gameplay::EntityKind::chicken && format.chicken_activity);
}

void write_format(Writer& w, detail::CheckpointFormat format) {
    if (format.fluid_targets) w.i32(detail::fluid_targets_format);
    if (format.creature_air) w.i32(detail::creature_air_format);
    if (format.endermite_traits) w.i32(detail::endermite_traits_format);
    if (format.animal_names) w.i32(detail::animal_names_format);
    if (format.animal_traits) w.i32(detail::animal_traits_format);
    if (format.animal_profile) w.i32(detail::animal_profile_format);
    if (format.animal_attacker) w.i32(detail::animal_attacker_format);
    if (format.restored_hurt) w.i32(detail::restored_hurt_format);
    if (format.creature_fire) w.i32(detail::creature_fire_format);
    if (format.player_credit) w.i32(detail::player_credit_format);
    if (format.inhabited_time) w.i32(detail::inhabited_time_format);
    if (format.splash_effects) w.i32(detail::splash_effect_format);
    if (format.splashes) w.i32(detail::splash_format);
    if (format.farm_variants) w.i32(detail::farm_variant_format);
    if (format.endermite_activity) w.i32(detail::endermite_activity_format);
    if (format.command_storage) w.i32(detail::command_storage_format);
    if (format.endermites) w.i32(detail::endermite_format);
    if (format.saved_pearls) w.i32(detail::saved_pearls_format);
    if (format.pearls) w.i32(detail::pearl_format);
    if (format.bottles) w.i32(detail::bottle_format);
    if (format.animal_levels) w.i32(detail::animal_levels_format);
    if (format.chicken_data) w.i32(detail::chicken_data_format);
    if (format.eggs) w.i32(detail::egg_format);
    if (format.snow_contact) w.i32(detail::snow_contact_format);
    if (format.snowballs) w.i32(detail::snowball_format);
    if (format.wool_colors) w.i32(detail::wool_color_format);
    if (format.animal_fractions) w.i32(detail::animal_fraction_format);
    if (format.item_owners) w.i32(detail::item_owner_format);
    if (format.animal_effects) w.i32(detail::animal_effect_format);
    if (format.fixed_wounds) w.i32(detail::fixed_wound_format);
    if (format.arrow_ammo) w.i32(detail::arrow_ammo_format);
    if (format.arrow_fire) w.i32(detail::arrow_fire_format);
    if (format.arrow_injuries) w.i32(detail::arrow_injury_format);
    if (format.player_arrows) w.i32(detail::player_arrow_format);
    if (format.default_mode) w.i32(detail::default_mode_format);
    if (format.adventure) w.i32(detail::adventure_format);
    if (format.spawners) w.i32(detail::spawner_format);
    if (format.wild) w.i32(detail::wild_format);
    if (format.landing) w.i32(detail::landing_format);
    if (format.player_sleep) w.i32(detail::player_sleep_format);
    if (format.grazing) w.i32(detail::grazing_format);
    if (format.sheared) w.i32(detail::sheared_format);
    if (format.player_spawn) w.i32(detail::player_spawn_format);
    if (format.food_follow) w.i32(detail::food_follow_format);
    if (format.pigs) w.i32(detail::pig_format);
    if (format.walking_flock) w.i32(detail::walking_flock_format);
    if (format.avatar_travel) w.i32(detail::avatar_travel_format);
    if (format.walking_injuries) w.i32(detail::walking_injuries_format);
    if (format.column_biomes) w.i32(detail::column_biomes_format);
    if (format.animal_injuries) w.i32(detail::animal_injuries_format);
    if (format.nether_items) w.i32(detail::nether_items_format);
    if (format.chicken_activity) w.i32(detail::chicken_activity_format);
    if (format.sheep_activity) w.i32(detail::sheep_activity_format);
    if (format.boss_order) w.i32(detail::boss_order_format);
    if (format.mobile_cows) w.i32(detail::mobile_cows_format);
    if (format.bossbars) w.i32(detail::bossbars_format);
    if (format.scoreboard) w.i32(detail::scoreboard_format);
    if (format.tick_targets) w.i32(detail::tick_targets_format);
    if (format.item_return) w.i32(detail::item_return_format);
    if (format.item_no_gravity) w.i32(detail::item_no_gravity_format);
    if (format.cow_activity) w.i32(detail::cow_activity_format);
    if (format.item_portals) w.i32(detail::item_portals_format);
    if (format.feeding) w.i32(detail::feeding_format);
    if (format.pending_hoppers) w.i32(detail::pending_hoppers_format);
    if (format.summoned_items) w.i32(detail::summoned_items_format);
    if (format.animals) w.i32(detail::animal_format);
    if (format.sparse_sequences) w.i32(detail::sparse_sequence_format);
    if (format.rotations) w.i32(detail::rotation_format);
    w.i32(format.base);
}

bool extension_rules(const Checkpoint& c, std::int32_t base) {
    if (!contracts::BundleRegistry::select_for_replay(c.bundle_id, c.rules_id)) return false;
    if (base == detail::player_format) return contracts::has_player_rules(c.rules_id);
    if (base == detail::identity_format) return c.rules_id == contracts::identity_rules;
    return base == detail::legacy_format && !contracts::persistent_rules(c.rules_id);
}

bool has_sparse_sequences(const gameplay::LevelDump& level) {
    return !level.sequences.empty() && level.chunks.empty() && level.presences.empty() && !level.last_active;
}

// A single pass collects all entity extensions for a column or generation.
// Never infer a command origin from counters on an unmarked item.
void observe(detail::CheckpointFormat& format, const gameplay::Entity& e, contracts::DimensionId level) {
    format.creature_air |= e.air != gameplay::damage::max_air;
    format.animal_names |= e.animal_display().present();
    if (e.kind == gameplay::EntityKind::item) {
        format.item_owners |= e.item_owner().has_value();
        format.rotations |= e.item().rotation.bits() != 0;
        format.summoned_items |= e.item().command_summon;
        format.item_portals |= e.item().portal.active();
        format.item_no_gravity |= e.item().no_gravity;
        format.item_return |= e.item().portal.returning;
        format.nether_items |= e.item().portal.needs_nether(level);
    } else if (e.kind == gameplay::EntityKind::snowball) {
        format.snowballs |= e.snowball().thrown.has_value();
    } else if (e.kind == gameplay::EntityKind::endermite) {
        format.endermites = true;
        format.endermite_traits |= e.endermite().traits.present();
        format.endermite_activity |= e.endermite().active();
        format.player_credit |= e.endermite().player_credit != 0;
        format.animal_profile |= e.animal_effect_profile().present();
        format.animal_attacker |= e.animal_attacker().present();
        format.creature_fire |= e.endermite().extended_fire() != 0;
        format.splash_effects |= !e.animal_effects().empty();
    } else if (e.kind == gameplay::EntityKind::ender_pearl) {
        format.pearls = true;
    } else if (e.kind == gameplay::EntityKind::splash) {
        format.splashes = true;
    } else if (e.kind == gameplay::EntityKind::experience_bottle) {
        format.bottles = true;
    } else if (e.kind == gameplay::EntityKind::egg) {
        format.animal_levels |= level != contracts::DimensionId::overworld;
        format.eggs = true;
    } else if (e.kind == gameplay::EntityKind::arrow) {
        format.player_arrows |= e.arrow().shot.has_value();
        format.arrow_ammo |= e.arrow().shot && !e.arrow().shot->projectile.empty();
    } else if (gameplay::animal_species(e.kind)) {
        format.animals = true;
        format.animal_levels |= e.has_breeding_activity() && level != contracts::DimensionId::overworld;
        const auto& activity = e.animal().activity;
        if (e.kind == gameplay::EntityKind::pig) {
            format.pigs = true;
        } else if (activity.flock_walking()) {
            format.walking_flock = true;
        } else if (activity.walking()) {
            format.mobile_cows = true;
            format.walking_injuries |= e.animal().injury.active() || e.position.y < gameplay::walking_floor(level);
        } else {
            format.animal_injuries |= !e.animal().fixed_profile() && e.animal().injury.active();
        }
        format.feeding |= e.animal().has_feeding_data();
        format.food_follow |= e.animal().food_follow.present();
        format.wool_colors |= e.animal().wool_color != 0;
        format.chicken_data |= e.animal().chicken_data(e.kind);
        format.farm_variants |= e.animal().farm_variant(e.kind);
        format.player_credit |= e.animal().player_credit != 0;
        format.animal_attacker |= e.animal_attacker().present();
        format.creature_fire |= e.animal().extended_fire() != 0;
        format.restored_hurt |= e.animal().restored_hurt != 0;
        format.animal_traits |= e.animal_traits().present();
        format.animal_profile |= e.animal_effect_profile().present();
        format.snow_contact |= e.animal().snow_contact.has_value();
        format.sheared |= e.animal().sheared;
        format.grazing |= e.animal().timers.grazing != 0;
        format.landing |= e.animal().injury.landed;
        format.arrow_injuries |= e.animal().injury.arrow_damage != 0;
        format.arrow_fire |= e.animal().timers.arrow_fire && !e.animal().extended_fire();
        format.animal_fractions |= e.animal_fractions().present();
        if (e.animal().injury.active())
            format.animal_effects |= !e.animal_effects().empty() || e.animal().injury.recovered;
        else format.splash_effects |= !e.animal_effects().empty();
        format.fixed_wounds |= e.animal().fixed_wound();
        format.wild |= activity.wild();
        format.spawners |= activity.from_spawner();
        if (e.has_breeding_activity()) {
            format.sheep_activity |= e.kind == gameplay::EntityKind::sheep;
            format.chicken_activity |= e.kind == gameplay::EntityKind::chicken;
            format.cow_activity |= e.kind == gameplay::EntityKind::cow;
        }
    }
}

// A coarse key reserves the entire old slot. Precise jobs may share a
// position only with different precise targets. The live cell is not
// consulted here because the original block may already have been removed.
Status observe_targets(detail::CheckpointFormat& format, const gameplay::LevelDump& level, const Checkpoint* checkpoint) {
    const auto precise = [](const auto& entry) { return entry.tick.registry_target != 0; };
    if (!std::ranges::any_of(level.ticks, precise)) return {};
    if (format.base != detail::player_format || !contracts::valid_dimension(static_cast<std::uint8_t>(level.dimension)))
        return std::unexpected("invalid registry tick format or dimension");
    const contracts::VersionBundle* bundle{};
    if (checkpoint) {
        const auto selected = contracts::BundleRegistry::select_for_replay(checkpoint->bundle_id, checkpoint->rules_id);
        if (!selected || checkpoint->rules_id != contracts::portal_rules || !checkpoint->state.entity_namespace)
            return std::unexpected("registry ticks require v15 with persistent identities");
        bundle = *selected;
    }
    const auto allowed = [&](const auto& job) {
        if (bundle) return gameplay::valid_tick_target(*bundle, job.list, job.tick);
        // Detached columns know the base but not the selected release.
        // Assembly checks the precise release before accepting a snapshot.
        for (const auto& candidate : contracts::BundleRegistry::candidates()) {
            const auto rules = contracts::BundleRegistry::select_for_replay(candidate.id, contracts::portal_rules);
            if (rules && gameplay::valid_tick_target(**rules, job.list, job.tick)) return true;
        }
        return false;
    };
    std::vector<std::tuple<contracts::TickList, contracts::BlockPos, gameplay::BlockType, std::uint32_t>> keys;
    std::set<std::uint32_t> checked;
    std::set<contracts::ChunkPos> required;
    for (const auto& job : level.ticks) {
        const auto& t = job.tick;
        const bool fluid = job.list == contracts::TickList::fluid;
        if (!fluid && (job.list != contracts::TickList::block || t.block != gameplay::BlockType::other)) {
            if (t.registry_target) return std::unexpected("registry target on a typed tick");
            continue;
        }
        keys.emplace_back(job.list, t.pos, t.block, t.registry_target);
        if (!t.registry_target) continue;
        if (fluid) format.fluid_targets = true;
        else format.tick_targets = true;
        // Check the fluid family on every record. The same numeric
        // key on another list or block type need not mean the same job.
        if ((fluid || checked.insert(t.registry_target).second) && !allowed(job))
            return std::unexpected("invalid registry tick target");
        if (!contracts::within_border(t.pos) || (bundle && !bundle->shape(level.dimension).contains_y(t.pos.y)))
            return std::unexpected("registry tick outside the world");
        required.insert(chunk_of(t.pos));
    }
    std::ranges::sort(keys);
    for (std::size_t i = 1; i < keys.size(); ++i) {
        const auto& [list, pos, type, target] = keys[i - 1];
        const auto& [next_list, next_pos, next_type, next_target] = keys[i];
        if (list == next_list && pos == next_pos && type == next_type && (!target || target == next_target))
            return std::unexpected("duplicate or ambiguous registry tick key");
    }
    for (const auto& chunk : level.chunks) {
        required.erase(chunk.pos);
        if (required.empty()) break;
    }
    if (!required.empty()) return std::unexpected("registry tick without its column");
    return {};
}

Status observe_timers(detail::CheckpointFormat& format, const gameplay::LevelDump& level, const Checkpoint* checkpoint = nullptr) {
    for (const auto& chunk : level.chunks) {
        if (chunk.inhabited_time) {
            format.inhabited_time = true;
            if (chunk.inhabited_time < 0 || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or inactive inhabited time");
        }
        if (!chunk.biomes) continue;
        format.column_biomes = true;
        if (format.base != detail::player_format || !chunk.biomes.accepts(level.dimension) ||
            (checkpoint && checkpoint->rules_id != contracts::portal_rules))
            return std::unexpected("invalid saved biome dimension or rules");
    }
    if (auto ok = observe_targets(format, level, checkpoint); !ok) return ok;
    for (const auto& [pos, be] : level.block_entities) {
        if (!be.valid_cooldown(format.base == detail::player_format)) return std::unexpected("invalid block entity cooldown");
        format.pending_hoppers |= be.cooldown < 0;
        if (be.spawner) {
            if (!be.valid_spawner() || format.base != detail::player_format ||
                level.dimension != contracts::DimensionId::overworld ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported passive spawner");
            format.spawners = true;
        }
    }
    return {};
}

Status check_markers(detail::CheckpointFormat actual, detail::CheckpointFormat expected) {
    if (actual.fluid_targets != expected.fluid_targets) return std::unexpected("inconsistent fluid tick marker");
    if (actual.creature_air != expected.creature_air) return std::unexpected("inconsistent creature air marker");
    if (actual.endermite_traits != expected.endermite_traits) return std::unexpected("inconsistent endermite traits marker");
    if (actual.animal_names != expected.animal_names) return std::unexpected("inconsistent animal names marker");
    if (actual.animal_traits != expected.animal_traits) return std::unexpected("inconsistent animal traits marker");
    if (actual.animal_profile != expected.animal_profile) return std::unexpected("inconsistent animal profile marker");
    if (actual.animal_attacker != expected.animal_attacker) return std::unexpected("inconsistent animal attacker marker");
    if (actual.restored_hurt != expected.restored_hurt) return std::unexpected("inconsistent restored hurt marker");
    if (actual.creature_fire != expected.creature_fire) return std::unexpected("inconsistent creature fire marker");
    if (actual.player_credit != expected.player_credit) return std::unexpected("inconsistent player credit marker");
    if (actual.inhabited_time != expected.inhabited_time) return std::unexpected("inconsistent inhabited time marker");
    if (actual.splash_effects != expected.splash_effects) return std::unexpected("inconsistent splash effect marker");
    if (actual.splashes != expected.splashes) return std::unexpected("inconsistent splash potion marker");
    if (actual.farm_variants != expected.farm_variants) return std::unexpected("inconsistent farm variant marker");
    if (actual.endermite_activity != expected.endermite_activity) return std::unexpected("inconsistent endermite activity");
    if (actual.command_storage != expected.command_storage) return std::unexpected("inconsistent command storage marker");
    if (actual.endermites != expected.endermites) return std::unexpected("inconsistent endermite marker");
    if (actual.saved_pearls != expected.saved_pearls) return std::unexpected("inconsistent saved pearl marker");
    if (actual.pearls != expected.pearls) return std::unexpected("inconsistent player pearl marker");
    if (actual.bottles != expected.bottles) return std::unexpected("inconsistent player bottle marker");
    if (actual.animal_levels != expected.animal_levels) return std::unexpected("inconsistent animal dimension marker");
    if (actual.chicken_data != expected.chicken_data) return std::unexpected("inconsistent chicken variant marker");
    if (actual.eggs != expected.eggs) return std::unexpected("inconsistent player egg marker");
    if (actual.snow_contact != expected.snow_contact) return std::unexpected("inconsistent snowball contact marker");
    if (actual.snowballs != expected.snowballs) return std::unexpected("inconsistent player snowball marker");
    if (actual.wool_colors != expected.wool_colors) return std::unexpected("inconsistent sheep color marker");
    if (actual.animal_fractions != expected.animal_fractions) return std::unexpected("inconsistent fractional health marker");
    if (actual.item_owners != expected.item_owners) return std::unexpected("inconsistent item recipient marker");
    if (actual.animal_effects != expected.animal_effects) return std::unexpected("inconsistent animal effect marker");
    if (actual.fixed_wounds != expected.fixed_wounds) return std::unexpected("inconsistent fixed animal wound marker");
    if (actual.arrow_ammo != expected.arrow_ammo) return std::unexpected("inconsistent player arrow marker for ammunition");
    if (actual.arrow_fire != expected.arrow_fire) return std::unexpected("inconsistent arrow fire marker");
    if (actual.arrow_injuries != expected.arrow_injuries) return std::unexpected("inconsistent arrow injury marker");
    if (actual.player_arrows != expected.player_arrows) return std::unexpected("inconsistent player arrow marker");
    if (actual.default_mode != expected.default_mode) return std::unexpected("inconsistent default game mode marker");
    if (actual.adventure != expected.adventure) return std::unexpected("inconsistent adventure marker");
    if (actual.spawners != expected.spawners) return std::unexpected("inconsistent spawner marker");
    if (actual.wild != expected.wild) return std::unexpected("inconsistent natural animal marker");
    if (actual.landing != expected.landing) return std::unexpected("inconsistent landing injury marker");
    if (actual.player_sleep != expected.player_sleep) return std::unexpected("inconsistent player sleep marker");
    if (actual.grazing != expected.grazing) return std::unexpected("inconsistent sheep grazing marker");
    if (actual.sheared != expected.sheared) return std::unexpected("inconsistent sheared sheep marker");
    if (actual.player_spawn != expected.player_spawn) return std::unexpected("inconsistent respawn point marker");
    if (actual.food_follow != expected.food_follow) return std::unexpected("inconsistent food pursuit marker");
    if (actual.pigs != expected.pigs) return std::unexpected("inconsistent pig marker");
    if (actual.walking_flock != expected.walking_flock)
        return std::unexpected("inconsistent walking sheep or chicken marker");
    if (actual.avatar_travel != expected.avatar_travel)
        return std::unexpected("inconsistent player travel marker");
    if (actual.walking_injuries != expected.walking_injuries) return std::unexpected("inconsistent walking injury marker");
    if (actual.column_biomes != expected.column_biomes) return std::unexpected("inconsistent saved biome marker");
    if (actual.animal_injuries != expected.animal_injuries) return std::unexpected("inconsistent animal injury marker");
    if (actual.nether_items != expected.nether_items) return std::unexpected("inconsistent Nether item marker");
    if (actual.chicken_activity != expected.chicken_activity) return std::unexpected("inconsistent chicken activity marker");
    if (actual.sheep_activity != expected.sheep_activity) return std::unexpected("inconsistent sheep activity marker");
    if (actual.boss_order != expected.boss_order) return std::unexpected("inconsistent boss bar order marker");
    if (actual.mobile_cows != expected.mobile_cows) return std::unexpected("inconsistent mobile cow marker");
    if (actual.bossbars != expected.bossbars) return std::unexpected("inconsistent boss bar marker");
    if (actual.scoreboard != expected.scoreboard) return std::unexpected("inconsistent scoreboard marker");
    if (actual.tick_targets != expected.tick_targets) return std::unexpected("inconsistent registry tick marker");
    if (actual.item_return != expected.item_return) return std::unexpected("inconsistent item return marker");
    if (actual.item_no_gravity != expected.item_no_gravity) return std::unexpected("inconsistent item gravity marker");
    if (actual.cow_activity != expected.cow_activity) return std::unexpected("inconsistent cow activity marker");
    if (actual.item_portals != expected.item_portals) return std::unexpected("inconsistent item portal marker");
    if (actual.feeding != expected.feeding) return std::unexpected("inconsistent animal feeding marker");
    if (actual.pending_hoppers != expected.pending_hoppers) return std::unexpected("inconsistent pending hopper marker");
    if (actual.rotations != expected.rotations) return std::unexpected("inconsistent item rotation marker");
    if (actual.animals != expected.animals) return std::unexpected("inconsistent stationary animal marker");
    if (actual.summoned_items != expected.summoned_items) return std::unexpected("inconsistent item summon marker");
    return {};
}

// Standalone columns have no world header. Check their local identity and
// source constraints here, then verify uniqueness and ownership on assembly.
bool valid_portal_item(const gameplay::Entity& e, contracts::DimensionId level) {
    if (!e.id.value || e.uuid == entity::Uuid{}) return false;
    if (!e.has_item_portal_state()) return true;
    return !gameplay::entity_payload_fault(e) && e.item().portal.accepts(level);
}

bool valid_gravity_item(const gameplay::Entity& e) {
    return e.id.value && e.uuid != entity::Uuid{} &&
        (!e.gravity_free_item() || (gameplay::valid_velocity(e.velocity) && !gameplay::entity_payload_fault(e)));
}

bool valid_moving_record(const gameplay::Entity& e) {
    return e.id.value && e.uuid != entity::Uuid{} && contracts::within_border(e.position) &&
           gameplay::valid_velocity(e.velocity) && e.own_random >> 48 == 0 &&
           (e.seeded || e.own_random == 0) && !gameplay::entity_payload_fault(e);
}

// Check before splitting and after assembly. Hosts must exist even when unloaded.
// Display text is an opaque custom_name component in the release that
// created it. Never flatten formatted names or transcode them through
// plain text on a column boundary.
bool canonical_name(const contracts::ComponentPatch& text) {
    if (text.empty()) return true;
    const auto* codec = protocol::ComponentCodec::for_protocol(text.protocol());
    if (!codec || codec->type_id("custom_name") != gameplay::AnimalName::custom_name ||
        text.added().size() != 1 || text.added().front().type != gameplay::AnimalName::custom_name) return false;
    const auto& field = text.added().front();
    return codec->canonical_value(field.type, field.value, {}) == field.value;
}

using SnapshotSections = std::span<const std::vector<ColumnSections>>;
Status check_hosts(const Checkpoint& c, SnapshotSections sections = {}) {
    const auto bundle = contracts::BundleRegistry::select_for_replay(c.bundle_id, c.rules_id);
    if (!bundle || !contracts::has_player_rules(c.rules_id) || !c.state.entity_namespace)
        return std::unexpected("hosted entities require player rules and persistent identities");
    if (!c.state.valid_saved_pearls(**bundle)) return std::unexpected("invalid saved player pearl");
    if (auto ids = entity::restore_occupied_uuids(c.state); !ids) return std::unexpected(ids.error());
    for (std::size_t k = 0; k < c.state.levels.size(); ++k) {
        const auto& level = c.state.levels[k];
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(level.dimension))) return std::unexpected("invalid dimension");
        const auto& shape = (*bundle)->shape(level.dimension);
        std::set<contracts::ChunkPos> required;
        if (!level.valid_spawners(false, !sections.empty())) return std::unexpected("invalid spawner host or order");
        if (sections.empty() && !level.pending_hoppers_have_blocks()) return std::unexpected("missing hopper block");
        std::map<contracts::ChunkPos, std::size_t> indexes;
        for (const auto& [pos, be] : level.block_entities) {
            if (be.cooldown >= 0 && !be.spawner) continue;
            if (!shape.contains_y(pos.y) || !contracts::within_border(pos))
                return std::unexpected(be.spawner ? "invalid spawner position" : "invalid pending hopper position");
            required.insert(chunk_of(pos));
            if (sections.empty()) continue;
            if (indexes.empty())
                for (std::size_t i = 0; i < level.chunks.size(); ++i) indexes.emplace(level.chunks[i].pos, i);
            const auto index = indexes.find(chunk_of(pos));
            if (index == indexes.end())
                return std::unexpected(be.spawner ? "missing spawner column" : "missing hopper column");
            const auto& column = sections[k][index->second];
            const auto sy = static_cast<std::size_t>((pos.y - shape.min_y) >> 4);
            if (sy >= column.size() || !column[sy])
                return std::unexpected(be.spawner ? "missing spawner block" : "missing hopper block");
            const auto state = (*column[sy])[contracts::section_local_index(pos)];
            if (be.spawner ? !gameplay::is_passive_spawner(state) : !state.is(gameplay::BlockType::hopper))
                return std::unexpected(be.spawner ? "missing spawner block" : "missing hopper block");
        }
        for (const auto& e : level.entities) {
            if (!e.supports_animal_name(**bundle) || !canonical_name(e.animal_name()))
                return std::unexpected("invalid animal name or release");
            if (!e.supports_animal_traits(**bundle)) return std::unexpected("invalid animal traits release");
            if (!e.supports_animal_effect_profile(**bundle)) return std::unexpected("invalid animal effect profile release");
            if (!e.supports_animal_attacker(**bundle)) return std::unexpected("invalid animal attacker release");
            if (e.kind == gameplay::EntityKind::endermite) {
                if (!e.supports_endermite(**bundle) || !e.seeded || !valid_moving_record(e) ||
                    e.position.y < shape.min_y - 131072.0 || e.position.y >= shape.min_y + shape.height + 4096.0 ||
                    e.last_tick > c.state.time || (e.returns && e.returns <= c.state.time))
                    return std::unexpected("invalid endermite history");
                required.insert(chunk_of(contracts::block_of(e.position)));
                continue;
            }
            if (e.kind == gameplay::EntityKind::egg || e.kind == gameplay::EntityKind::experience_bottle ||
                e.kind == gameplay::EntityKind::ender_pearl || e.kind == gameplay::EntityKind::splash) {
                if (!e.seeded || !e.supports_egg(**bundle) || !e.supports_bottle(**bundle) ||
                    !e.supports_pearl(**bundle) || !e.supports_splash(**bundle) || !valid_moving_record(e) ||
                    e.position.y < shape.min_y - 131072.0 || e.position.y >= shape.min_y + shape.height + 4096.0 ||
                    e.last_tick > c.state.time || (e.returns && e.returns <= c.state.time))
                    return std::unexpected("invalid player projectile history");
                continue;
            }
            if (!e.supports_animal_variant(**bundle)) return std::unexpected("invalid farm animal variant");
            const bool thrown = e.kind == gameplay::EntityKind::snowball && e.snowball().thrown;
            if (thrown || (e.kind == gameplay::EntityKind::arrow && e.arrow().shot)) {
                const auto& patch = thrown ? e.snowball().thrown->projectile.components :
                                             e.arrow().shot->projectile.components;
                if ((!patch.empty() && patch.protocol() != (*bundle)->protocol) ||
                    c.rules_id != contracts::portal_rules || !valid_moving_record(e) ||
                    e.position.y < shape.min_y - 131072.0 || e.position.y >= shape.min_y + shape.height + 4096.0 ||
                    e.last_tick > c.state.time || (e.returns && e.returns <= c.state.time))
                    return std::unexpected(thrown ? "invalid player snowball history" : "invalid player arrow history");
                continue;
            }
            const bool hosted = gameplay::animal_species(e.kind) || e.command_summoned_item() || e.has_item_portal_state() || e.item_owner();
            if (!hosted && !e.gravity_free_item()) continue;
            if (e.item_owner() && c.rules_id != contracts::portal_rules)
                return std::unexpected("item recipient requires v15");
            if (e.gravity_free_item() && !gameplay::valid_velocity(e.velocity))
                return std::unexpected("invalid item gravity state");
            if (e.kind == gameplay::EntityKind::sheep && e.animal().wool_color && c.rules_id != contracts::portal_rules)
                return std::unexpected("a colored sheep requires v15");
            if (e.kind == gameplay::EntityKind::sheep && e.animal().sheared && c.rules_id != contracts::portal_rules)
                return std::unexpected("a sheared sheep requires v15");
            if ((e.has_breeding_activity() || e.kind == gameplay::EntityKind::pig) &&
                (c.rules_id != contracts::portal_rules ||
                 !gameplay::breeding_host(e.kind, e.animal().activity.origin, level.dimension)))
                return std::unexpected("breeding animal outside supported history");
            if (e.has_breeding_activity() && e.animal().activity.walking() && shape.min_y != gameplay::walking_floor(level.dimension))
                return std::unexpected("unsupported walking cow floor");
            if (e.has_item_portal_state() && e.item().portal.needs_nether(level.dimension) && c.rules_id != contracts::portal_rules)
                return std::unexpected("Nether item requires a matching rule set");
            if (e.has_item_portal_state() && e.item().portal.returning && c.rules_id != contracts::portal_rules)
                return std::unexpected("item return requires a matching rule set");
            if (e.has_item_portal_state() && !valid_portal_item(e, level.dimension))
                return std::unexpected("invalid item portal state");
            if (!e.supports_item_origin(**bundle))
                return std::unexpected(e.gravity_free_item() ? "unsupported item gravity" : "command item on another release");
            if (const auto fault = gameplay::entity_payload_fault(e)) return std::unexpected(std::string(*fault));
            if (!contracts::within_border(e.position) ||
                (e.kind == gameplay::EntityKind::item
                    ? e.position.y < shape.min_y - 131072.0 || e.position.y >= shape.min_y + shape.height + 4096.0
                    : !gameplay::valid_animal_height(e, shape)))
                return std::unexpected("invalid hosted entity position");
            if (e.last_tick > c.state.time || (e.returns && e.returns <= c.state.time))
                return std::unexpected("invalid hosted entity tick");
            if (hosted) required.insert(chunk_of(contracts::block_of(e.position)));
        }
        for (const auto& chunk : level.chunks) {
            if (required.empty()) break;
            required.erase(chunk.pos);
        }
        if (!required.empty()) return std::unexpected("hosted entity without a generated column");
    }
    return {};
}

void encode_effects(Writer& w, const std::vector<gameplay::effects::Effect>& list) {
    w.varint(static_cast<std::int32_t>(list.size()));
    for (const auto& effect : list) {
        w.u8(effect.id).varint(static_cast<std::int32_t>(effect.levels.size()));
        for (const auto& l : effect.levels)
            w.varint(l.amplifier).varint(l.duration).boolean(l.ambient).boolean(l.particles).boolean(l.icon);
    }
}

void encode_entities(Writer& w, const gameplay::LevelDump& l, detail::CheckpointFormat format) {
    w.varint(static_cast<std::int32_t>(l.entities.size()));
    for (const auto& e : l.entities) {
        w.varlong(static_cast<std::int64_t>(e.id.value));
        if (format.base >= detail::identity_format) w.uuid({e.uuid.high, e.uuid.low});
        else if (e.uuid != entity::Uuid{}) throw std::invalid_argument("UUID without a world namespace");
        w.u8(static_cast<std::uint8_t>(e.kind)).varlong(static_cast<std::int64_t>(e.tick_count));
        w.f64(e.position.x).f64(e.position.y).f64(e.position.z).f64(e.velocity.x).f64(e.velocity.y).f64(e.velocity.z);
        const auto fields = e.fields();
        if (e.air != gameplay::damage::max_air && (!format.creature_air || (!fields.animal && !fields.endermite)))
            throw std::invalid_argument("unmarked creature air");
        stack(w, fields.stack);
        w.varint(fields.age).varlong(static_cast<std::int64_t>(e.last_tick));
        w.boolean(e.on_ground);
        w.u16(fields.pickup_delay);
        w.varlong(static_cast<std::int64_t>(e.returns));
        w.i32(static_cast<std::int32_t>(fields.carried.raw())).varlong(static_cast<std::int64_t>(fields.fall_time));
        w.varint(fields.fuse).varint(fields.health);
        w.boolean(fields.in_ground).varint(fields.life).varint(fields.fire);
        w.u8(fields.variant).u8(fields.status).f64(fields.last_dy).boolean(fields.in_water);
        w.varlong(static_cast<std::int64_t>(e.piston_tick)).f64(e.piston_push.x).f64(e.piston_push.y).f64(e.piston_push.z);
        w.f32(fields.yaw).boolean(fields.flipped);
        w.f64(e.fall_distance);
        w.varint(fields.experience).varint(fields.orbs);
        w.boolean(e.seeded).i64(static_cast<std::int64_t>(e.own_random));
        if (e.kind == gameplay::EntityKind::endermite) {
            if (!format.endermites || !format.valid() || !e.seeded || !valid_moving_record(e))
                throw std::invalid_argument("invalid or unmarked endermite");
            const auto& m = e.endermite();
            w.u16(m.lifetime).f32(m.yaw).f32(m.pitch).f32(m.head_yaw)
                .f32(m.health).u8(m.hurt_time).u8(m.death_time);
            if (format.endermite_activity) {
                const auto& a = m.activity;
                w.uuid({a.target.hi, a.target.lo}).f32(a.last_hit).u16(a.idle_ticks)
                    .u8(a.attack_delay).u8(a.unseen).u8(a.search_delay).u8(a.waypoint)
                    .u8(m.extended_fire() ? 0 : static_cast<std::uint8_t>(a.arrow_fire));
            } else if (m.active()) throw std::invalid_argument("unmarked endermite activity");
        }
        const bool splash = e.kind == gameplay::EntityKind::splash;
        const bool pearl = e.kind == gameplay::EntityKind::ender_pearl;
        if (splash || pearl || e.kind == gameplay::EntityKind::egg || e.kind == gameplay::EntityKind::experience_bottle) {
            const bool egg = e.kind == gameplay::EntityKind::egg;
            const bool marked = egg ? format.eggs && (format.animal_levels || l.dimension == contracts::DimensionId::overworld)
                                    : pearl ? format.pearls : splash ? format.splashes : format.bottles;
            const auto& shot = egg ? fields.player_egg : pearl ? fields.player_pearl :
                               splash ? fields.player_splash : fields.player_bottle;
            if (!marked || !format.valid() || !e.seeded || !valid_moving_record(e) || !shot)
                throw std::invalid_argument("invalid or unmarked throwable");
            const bool carried = !shot->projectile.empty();
            const auto flags = (shot->left_owner ? 1U : 0U) | (carried ? 2U : 0U);
            w.u8(static_cast<std::uint8_t>(flags)).uuid({shot->owner.hi, shot->owner.lo})
                .f32(shot->yaw).f32(shot->pitch);
            if (carried) stack(w, shot->projectile);
            if (pearl) w.u8(fields.pearl_ticket_delay);
        }
        if (const auto& ball = fields.player_snowball) {
            if (!format.snowballs || !format.valid() || !valid_moving_record(e))
                throw std::invalid_argument("invalid or unmarked player snowball");
            const bool custom = !ball->projectile.empty();
            const auto flags = 1U | (ball->left_owner ? 2U : 0U) | (custom ? 4U : 0U);
            w.u8(static_cast<std::uint8_t>(flags)).uuid({ball->owner.hi, ball->owner.lo})
                .f32(ball->yaw).f32(ball->pitch);
            if (custom) stack(w, ball->projectile);
        } else if (format.snowballs && e.kind == gameplay::EntityKind::snowball) {
            w.u8(0);
        }
        if (fields.player_arrow) {
            if (!format.player_arrows || !format.valid() || !valid_moving_record(e))
                throw std::invalid_argument("invalid or unmarked player arrow");
            const auto& shot = *fields.player_arrow;
            const bool ammo = !shot.projectile.empty();
            if (ammo && !format.arrow_ammo) throw std::invalid_argument("unmarked arrow ammunition");
            const auto flags = 1U | (shot.creative_only ? 2U : 0U) | (shot.critical ? 4U : 0U) | (shot.left_owner ? 8U : 0U) | (ammo ? 16U : 0U);
            w.u8(static_cast<std::uint8_t>(flags)).uuid({shot.owner.hi, shot.owner.lo}).u8(shot.shake)
                .f32(shot.yaw).f32(shot.pitch).u8(shot.power).u8(shot.punch);
            if (ammo) stack(w, shot.projectile);
        } else if (format.player_arrows && e.kind == gameplay::EntityKind::arrow) {
            w.u8(0);
        }
        if (format.rotations && e.kind == gameplay::EntityKind::item)
            w.f32(fields.item_rotation.yaw).f32(fields.item_rotation.pitch);
        if (fields.command_summon && (!format.summoned_items || !format.valid() || gameplay::entity_payload_fault(e)))
            throw std::invalid_argument("invalid command item encoding");
        if (format.summoned_items && e.kind == gameplay::EntityKind::item) w.boolean(fields.command_summon);
        if (format.item_portals && e.kind == gameplay::EntityKind::item) {
            if (!format.valid() || !valid_portal_item(e, l.dimension)) throw std::invalid_argument("invalid item portal record");
            w.boolean(fields.item_portal.pending).i32(fields.item_portal.cooldown);
        } else if (fields.item_portal.active()) {
            throw std::invalid_argument("unmarked item portal state");
        }
        if (format.item_no_gravity && e.kind == gameplay::EntityKind::item) {
            if (!format.valid() || !valid_gravity_item(e)) throw std::invalid_argument("invalid item gravity record");
            w.boolean(fields.item_no_gravity);
        } else if (fields.item_no_gravity) {
            throw std::invalid_argument("unmarked item gravity state");
        }
        if (format.item_return && e.kind == gameplay::EntityKind::item)
            w.boolean(fields.item_portal.returning);
        else if (fields.item_portal.returning)
            throw std::invalid_argument("unmarked item return");
        if (format.nether_items && e.kind == gameplay::EntityKind::item) {
            const auto& entry = fields.item_portal.nether_entry;
            w.boolean(entry.has_value());
            if (entry) pos(w, *entry);
        } else if (fields.item_portal.needs_nether(l.dimension)) {
            throw std::invalid_argument("unmarked Nether item");
        }
        if (format.item_owners && e.kind == gameplay::EntityKind::item) {
            w.boolean(fields.item_owner.has_value());
            if (const auto& owner = fields.item_owner) w.uuid({owner->hi, owner->lo});
        } else if (fields.item_owner) {
            throw std::invalid_argument("unmarked item recipient");
        }
        if (fields.animal) {
            const bool pig = e.kind == gameplay::EntityKind::pig;
            if (fields.animal->activity.from_spawner() && !format.spawners) throw std::invalid_argument("unmarked spawner animal");
            if (fields.animal->activity.wild() && !format.wild)
                throw std::invalid_argument("unmarked natural animal");
            if (fields.animal->timers.arrow_fire && !fields.animal->extended_fire() && !format.arrow_fire)
                throw std::invalid_argument("unmarked arrow fire");
            if (fields.animal->injury.arrow_damage && !format.arrow_injuries)
                throw std::invalid_argument("unmarked arrow injury");
            if (fields.animal->injury.landed && !format.landing)
                throw std::invalid_argument("unmarked landing injury");
            if (fields.animal->timers.grazing && !format.grazing)
                throw std::invalid_argument("unmarked grazing sheep");
            if (fields.animal->wool_color && !format.wool_colors)
                throw std::invalid_argument("unmarked sheep color");
            if (fields.animal->sheared && !format.sheared)
                throw std::invalid_argument("unmarked sheared sheep");
            if (fields.animal->food_follow.present() && !format.food_follow)
                throw std::invalid_argument("unmarked food pursuit");
            if (e.has_breeding_activity() &&
                ((!format.animal_levels && l.dimension != contracts::DimensionId::overworld) ||
                 !gameplay::breeding_host(e.kind, fields.animal->activity.origin, l.dimension)))
                throw std::invalid_argument("invalid animal host");
            if (pig && (!format.pigs || (l.dimension != contracts::DimensionId::overworld && !e.has_breeding_activity())))
                throw std::invalid_argument("invalid pig encoding");
            if (!format.animals || !format.valid() || gameplay::entity_payload_fault(e))
                throw std::invalid_argument("invalid stationary animal encoding");
            const auto& t = fields.animal->timers;
            w.i32(t.age).i32(t.in_love).boolean(t.no_ai).boolean(fields.animal->no_gravity).boolean(t.egg_lay_time.has_value());
            if (t.egg_lay_time) w.i32(*t.egg_lay_time);
            if (format.sheared && e.kind == gameplay::EntityKind::sheep) w.boolean(fields.animal->sheared);
            if (format.wool_colors && e.kind == gameplay::EntityKind::sheep) w.u8(fields.animal->wool_color);
            if (format.grazing && e.kind == gameplay::EntityKind::sheep) w.u8(t.grazing);
            if (format.feeding) {
                const auto& cause = fields.animal->love_cause;
                w.i32(fields.animal->forced_age).boolean(cause.has_value());
                if (cause) w.uuid({cause->hi, cause->lo});
            } else if (fields.animal->has_feeding_data()) {
                throw std::invalid_argument("unmarked animal feeding state");
            }
            if (stores_activity(format, e.kind)) {
                const auto& a = fields.animal->activity;
                w.u8(static_cast<std::uint8_t>(a.origin));
                if (a.origin != gameplay::animal::BreedOrigin::stationary) {
                    w.u8(static_cast<std::uint8_t>(a.next)).boolean(a.target != entity::Uuid{});
                    if (a.target != entity::Uuid{}) w.uuid({a.target.high, a.target.low}).u8(a.elapsed);
                    if (a.walking()) {
                        if (!pig && !(a.flock_walking() ? format.walking_flock : format.mobile_cows))
                            throw std::invalid_argument("unmarked walking animal");
                        w.f32(a.yaw).u8(a.waypoint_code);
                        if (format.food_follow) {
                            const auto& f = fields.animal->food_follow;
                            w.boolean(f.active).u8(f.cooldown).u8(f.waypoint);
                        }
                    }
                }
            } else if (e.has_breeding_activity()) {
                throw std::invalid_argument("unmarked breeding activity");
            }
            const auto& animal = *fields.animal;
            const auto& injury = animal.injury;
            if (stores_injury(format, e.kind, animal)) {
                w.u8(injury.damage).u8(injury.hurt_time).u8(injury.death_time);
                if (format.landing && !animal.fixed_profile() && e.kind != gameplay::EntityKind::chicken)
                    w.boolean(injury.landed);
                if (format.arrow_injuries) w.u8(injury.arrow_damage);
                if (format.arrow_fire) w.u8(animal.extended_fire() ? 0 : static_cast<std::uint8_t>(t.arrow_fire));
            } else if (injury.active() || (animal.activity.walking() && e.position.y < gameplay::walking_floor(l.dimension))) {
                throw std::invalid_argument("unmarked walking or injured animal");
            }
            if (format.animal_effects) {
                w.boolean(injury.recovered);
                encode_effects(w, fields.animal_effects);
            } else if (injury.recovered || !fields.animal_effects.empty()) {
                throw std::invalid_argument("unmarked animal effects");
            }
            const auto f = fields.animal_fractions;
            if (format.animal_fractions) {
                if (!f.valid(e.kind, injury)) throw std::invalid_argument("invalid fractional animal health");
                const unsigned flags = (f.remaining != 0) | ((f.previous != 0) << 1);
                w.u8(static_cast<std::uint8_t>(flags));
                if (flags & 1U) w.f32(f.remaining);
                if (flags & 2U) w.f32(f.previous);
            } else if (f.present()) {
                throw std::invalid_argument("unmarked fractional animal health");
            }
            if (format.snow_contact) {
                if (!animal.valid_snow_contact(e.kind, e.velocity))
                    throw std::invalid_argument("invalid animal snowball impact");
                w.u8(animal.snow_contact ? static_cast<std::uint8_t>(*animal.snow_contact + 1) : 0);
            } else if (animal.snow_contact) {
                throw std::invalid_argument("unmarked animal snowball impact");
            }
            if (format.chicken_data && e.kind == gameplay::EntityKind::chicken) {
                // A mixed flock still writes a zero 102 entry for every
                // bird whose nondefault value belongs to 110 instead.
                const auto flags = animal.chicken_data(e.kind) ?
                    static_cast<std::uint8_t>(animal.variant) | (animal.hatched ? 4U : 0U) : 0U;
                w.u8(static_cast<std::uint8_t>(flags));
                if (animal.hatched && !animal.activity.walking()) w.f32(animal.activity.yaw);
            } else if (animal.chicken_data(e.kind)) {
                throw std::invalid_argument("unmarked chicken variant");
            }
            if (format.farm_variants && animal.variant_slot(e.kind)) {
                w.u8(static_cast<std::uint8_t>(animal.variant));
            } else if (animal.farm_variant(e.kind)) {
                throw std::invalid_argument("unmarked farm animal variant");
            }
        }
        if (format.splash_effects && (fields.endermite || (fields.animal && !fields.animal->injury.active())))
            encode_effects(w, fields.splash_effects);
        else if (!fields.splash_effects.empty())
            throw std::invalid_argument("unmarked splash effects");
        if (fields.animal || fields.endermite) {
            const auto credit = fields.animal ? fields.animal->player_credit : fields.endermite->player_credit;
            if (format.player_credit) w.u8(credit);
            else if (credit) throw std::invalid_argument("unmarked player credit");
            const auto fire = fields.animal ? fields.animal->extended_fire() : fields.endermite->extended_fire();
            if (format.creature_fire) w.u16(fire);
            else if (fire) throw std::invalid_argument("unmarked creature fire");
            if (fields.animal) {
                if (format.restored_hurt) w.u8(fields.animal->restored_hurt);
                else if (fields.animal->restored_hurt) throw std::invalid_argument("unmarked restored hurt clock");
            }
            const auto& source = fields.animal_attacker;
            if (format.animal_attacker) {
                const auto flags = (source.player ? 1 : 0) | (source.mob ? 2 : 0) |
                                   (source.loading ? 4 : 0) | (source.mob_stamp ? 8 : 0);
                w.u8(static_cast<std::uint8_t>(flags));
                if (source.player || source.mob) w.uuid({source.owner.hi, source.owner.lo});
                if (source.player) w.i32(source.player_stamp);
                if (source.mob_stamp) w.i32(source.mob_stamp);
                if (source.loading) w.i32(source.previous_stamp);
            } else if (source.present()) throw std::invalid_argument("unmarked animal attacker");
            const auto& profile = fields.animal_profile;
            if (format.animal_profile) {
                const auto flags = profile.detached | (profile.speed_base ? 16 : 0) |
                                   (profile.expired_poison ? 32 : 0) | (profile.high_hit ? 64 : 0);
                w.u8(static_cast<std::uint8_t>(flags));
                if (const auto& poison = profile.expired_poison) {
                    const auto display = (poison->ambient ? 1 : 0) | (poison->particles ? 2 : 0) | (poison->icon ? 4 : 0);
                    w.u8(static_cast<std::uint8_t>(poison->amplifier)).u8(static_cast<std::uint8_t>(display));
                }
                if (profile.high_hit) w.f32(profile.high_hit);
            } else if (profile.present()) throw std::invalid_argument("unmarked animal effect profile");
            if (fields.animal) {
                const auto& traits = fields.animal_traits;
                if (format.animal_traits) {
                    const auto flags = (traits.mobile ? 1 : 0) | (traits.persistent ? 0 : 2) |
                                       (traits.left_handed ? 4 : 0) | (traits.follow_bonus ? 8 : 0) |
                                       (traits.angles() ? 16 : 0) | (traits.held_motion ? 32 : 0) |
                                       (traits.floating ? 64 : 0);
                    w.u8(static_cast<std::uint8_t>(flags));
                    if (traits.follow_bonus) w.f64(*traits.follow_bonus);
                    if (traits.angles()) w.f32(traits.yaw).f32(traits.pitch);
                } else if (traits.present()) throw std::invalid_argument("unmarked animal traits");
            }
            const auto& display = fields.animal_name;
            if (format.animal_names) {
                const auto& text = display.text;
                if (!canonical_name(text)) throw std::invalid_argument("noncanonical animal name");
                const auto flags = (text.empty() ? 0 : 1) | (display.visible ? 2 : 0) | (display.persistent ? 4 : 0);
                w.u8(static_cast<std::uint8_t>(flags));
                if (!text.empty()) w.varint(text.protocol()).prefixed_bytes(text.added().front().value);
            } else if (display.present()) throw std::invalid_argument("unmarked animal names");
            if (fields.endermite) {
                const auto& t = fields.endermite->traits;
                if (format.endermite_traits) {
                    const auto flags = (t.no_ai ? 1 : 0) | (t.no_gravity ? 2 : 0) | (t.persistent ? 4 : 0) |
                        (t.left_handed ? 8 : 0) | (t.follow_bonus ? 16 : 0) | (t.restored_hurt ? 32 : 0) |
                        (t.extended_lifetime ? 64 : 0);
                    w.u8(static_cast<std::uint8_t>(flags));
                    if (t.follow_bonus) w.f64(*t.follow_bonus);
                    if (t.restored_hurt) w.u8(t.restored_hurt);
                    if (t.extended_lifetime) w.i32(*t.extended_lifetime);
                } else if (t.present()) throw std::invalid_argument("unmarked endermite traits");
            }
            if (format.creature_air) w.i32(e.air);
        }
    }
}

void encode_ticks(Writer& w, const gameplay::LevelDump& l, detail::CheckpointFormat format) {
    w.varint(static_cast<std::int32_t>(l.ticks.size()));
    for (const auto& t : l.ticks) {
        w.u8(static_cast<std::uint8_t>(t.list));
        pos(w, t.tick.pos);
        w.u8(static_cast<std::uint8_t>(t.tick.block)).varlong(static_cast<std::int64_t>(t.tick.due)).i8(t.tick.priority);
        w.varlong(static_cast<std::int64_t>(t.tick.suborder));
        if ((format.tick_targets && t.list == contracts::TickList::block && t.tick.block == gameplay::BlockType::other) ||
            (format.fluid_targets && t.list == contracts::TickList::fluid))
            w.varint(static_cast<std::int32_t>(t.tick.registry_target));
        else if (t.tick.registry_target)
            throw std::invalid_argument("unmarked registry tick target");
    }
}

void encode_block_events(Writer& w, const gameplay::LevelDump& l) {
    w.varint(static_cast<std::int32_t>(l.block_events.size()));
    for (const auto& e : l.block_events) {
        pos(w, e.pos);
        w.u8(static_cast<std::uint8_t>(e.block)).u8(e.event).u8(e.param);
    }
}

void encode_turn_offs(Writer& w, const gameplay::LevelDump& l) {
    w.varint(static_cast<std::int32_t>(l.turn_offs.size()));
    for (const auto& [p, when] : l.turn_offs) {
        pos(w, p);
        w.varlong(static_cast<std::int64_t>(when));
    }
}

// Writes one level: counters, the column table, block entities, entities,
// scheduled ticks and block events. `blocks(i)` gives column i's non-empty
// sections as (section y, encoding) in ascending y.
template <class Blocks>
void encode_level(Writer& w, const gameplay::LevelDump& l, detail::CheckpointFormat format, Blocks blocks) {
    w.u8(static_cast<std::uint8_t>(l.dimension));
    w.varlong(static_cast<std::int64_t>(l.next_suborder)).varlong(static_cast<std::int64_t>(l.next_block_entity_order));
    w.varlong(static_cast<std::int64_t>(l.last_active)).varlong(static_cast<std::int64_t>(l.random));
    w.i32(static_cast<std::int32_t>(l.random_tick));
    w.varint(static_cast<std::int32_t>(l.sequences.size()));
    for (const auto& [id, sequence] : l.sequences)
        w.string(id, 256).i64(static_cast<std::int64_t>(sequence.low())).i64(static_cast<std::int64_t>(sequence.high()));
    w.varint(static_cast<std::int32_t>(l.presences.size()));
    for (const auto& p : l.presences)
        w.i64(static_cast<std::int64_t>(p.player.hi)).i64(static_cast<std::int64_t>(p.player.lo)).f64(p.position.x).f64(p.position.y)
            .f64(p.position.z).boolean(p.spectator).u8(p.held);
    encode_chunks(w, l, format, blocks);
    encode_block_entities(w, l, format);
    encode_entities(w, l, format);
    encode_ticks(w, l, format);
    encode_block_events(w, l);
    encode_turn_offs(w, l);
}

bool has_adventure(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return p.avatar && p.avatar->game_mode == 2; });
}

bool has_avatar_travel(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return p.avatar && p.avatar->has_travel_data(); });
}

bool has_player_spawn(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return p.avatar && p.avatar->respawn; });
}

bool has_player_sleep(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return p.avatar && p.avatar->has_sleep_data(); });
}

void encode_avatar(Writer& w, const gameplay::PlayerAvatar& a, bool travel, bool spawn, bool sleep) {
    if (!gameplay::living::valid(a)) throw std::invalid_argument("invalid player avatar");
    w.u8(static_cast<std::uint8_t>(a.dimension)).f64(a.position.x).f64(a.position.y).f64(a.position.z);
    w.f32(a.yaw).f32(a.pitch).u8(a.game_mode).u8(a.held).boolean(a.on_ground).boolean(a.sprinting).f64(a.fall_distance);
    w.varint(a.food).f32(a.saturation).f32(a.exhaustion).varint(a.food_timer);
    if (travel) {
        const auto& portal = a.portal;
        const std::uint8_t flags = (portal.nether_entry ? 1 : 0) | (portal.end_entry ? 2 : 0) |
            (a.last_death ? 4 : 0) | (a.awaiting_credits ? 8 : 0) | (a.seen_credits ? 16 : 0) |
            (a.respawn ? 32 : 0) | (a.has_sleep_data() ? 64 : 0) | (a.sleeping_at ? 128 : 0);
        w.u8(flags).varint(portal.charge).u8(portal.cooldown);
        if (portal.nether_entry) pos(w, *portal.nether_entry);
        if (a.last_death) {
            w.u8(static_cast<std::uint8_t>(a.last_death->dimension));
            pos(w, a.last_death->position);
        }
        if (const auto& point = a.respawn) {
            if (!spawn) throw std::invalid_argument("unmarked respawn point");
            w.u8(static_cast<std::uint8_t>(point->dimension));
            pos(w, point->position);
            w.f32(point->angle).boolean(point->forced);
        }
        if (a.has_sleep_data()) {
            if (!sleep) throw std::invalid_argument("unmarked sleeping player");
            w.u8(a.sleep_timer);
            if (a.sleeping_at) pos(w, *a.sleeping_at);
        }
    } else if (a.has_travel_data()) throw std::invalid_argument("unmarked player travel");
    const auto& life = a.living;
    w.f32(life.health).f32(life.absorption).varint(life.fire_ticks).varint(life.air).varint(life.frozen_ticks);
    w.varint(life.hurt_cooldown).f32(life.last_hurt).varlong(static_cast<std::int64_t>(life.ticks_alive)).boolean(life.dead);
    encode_effects(w, life.effects);
}

// The image is validated by select_format before any column is written.
// Fixed-width counts and byte lengths have one representation per value.
void encode_scores(Writer& w, const gameplay::Scoreboard::Image& image) {
    static_assert(gameplay::Scoreboard::max_objectives <= UINT8_MAX);
    static_assert(gameplay::Scoreboard::slot_count <= UINT8_MAX);
    static_assert(gameplay::Scoreboard::max_scores <= INT32_MAX / 2);
    static_assert(gameplay::Scoreboard::max_name_bytes <= UINT16_MAX);
    static_assert(gameplay::Scoreboard::max_display_bytes <= UINT16_MAX);
    const auto text = [&](std::string_view value) {
        w.u16(static_cast<std::uint16_t>(value.size())).raw(protocol::as_bytes(value));
    };
    w.u8(static_cast<std::uint8_t>(image.objectives.size()));
    for (const auto& def : image.objectives) {
        text(def.name);
        text(def.display);
        w.boolean(def.hearts);
    }
    w.u8(static_cast<std::uint8_t>(image.slots.size()));
    for (auto [slot, id] : image.slots) w.u8(slot).u8(id);
    w.i32(static_cast<std::int32_t>(image.capacity)).i32(static_cast<std::int32_t>(image.holders.size()));
    for (const auto& row : image.holders) {
        w.i32(static_cast<std::int32_t>(row.position));
        text(row.holder);
        w.u8(static_cast<std::uint8_t>(row.scores.size()));
        for (auto [id, score] : row.scores) w.u8(id).i32(score);
    }
}

void encode_bossbars(Writer& w, const gameplay::BossBars::Image& image) {
    static_assert(gameplay::BossBars::max_bars <= UINT8_MAX);
    static_assert(contracts::max_boss_id_bytes <= UINT16_MAX && contracts::max_boss_text_bytes <= UINT16_MAX);
    static_assert(contracts::max_boss_players <= UINT16_MAX);
    const auto text = [&](std::string_view value) {
        w.u16(static_cast<std::uint16_t>(value.size())).raw(protocol::as_bytes(value));
    };
    w.u8(static_cast<std::uint8_t>(image.entries.size()));
    for (const auto& [id, bar] : image.entries) {
        text(id);
        text(bar.name.text);
        text(bar.name.color);
        w.u8(bar.name.present).u8(bar.name.enabled).i32(bar.value).i32(bar.maximum);
        w.u8(static_cast<std::uint8_t>(bar.color)).u8(static_cast<std::uint8_t>(bar.overlay));
        w.u8(static_cast<std::uint8_t>(bar.visible | bar.darken_screen << 1 | bar.play_music << 2 | bar.create_fog << 3));
        w.u16(static_cast<std::uint16_t>(bar.players.size()));
        for (const auto player : bar.players) w.uuid({player.hi, player.lo});
    }
}

// Writes the body: time, the entity id counter, the levels, tickets, players
// and extras. `blocks(level, i)` gives the sections of column i of a level.
template <class Blocks>
void encode_body(Writer& w, const Checkpoint& c, detail::CheckpointFormat format, Blocks blocks) {
    const auto& bars = c.state.bossbars.image();
    if (format.bossbars != !bars.entries.empty() || format.boss_order != bars.order.has_value() ||
        ((format.bossbars || format.boss_order) && (!format.valid() || c.rules_id != contracts::portal_rules)))
        throw std::invalid_argument("invalid boss bar format");
    if (format.command_storage != !c.state.command_storage.empty() ||
        (format.command_storage && (!format.valid() || c.rules_id != contracts::portal_rules)))
        throw std::invalid_argument("invalid command storage format");
    if (format.scoreboard != !c.state.scores.empty() ||
        (format.scoreboard && (!format.valid() || c.rules_id != contracts::portal_rules)))
        throw std::invalid_argument("invalid scoreboard format");
    if (format.farm_variants && (!format.valid() || c.rules_id != contracts::portal_rules || c.bundle_id != "java-1.21.8"))
        throw std::invalid_argument("farm animal variants require 1.21.8 and v15");
    if ((format.animal_levels || format.chicken_data) && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("chicken variants require v15");
    if ((format.endermites || format.endermite_traits) && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("endermites require v15");
    if (format.saved_pearls != c.state.has_saved_pearls() ||
        (format.saved_pearls && (!format.valid() || c.rules_id != contracts::portal_rules)))
        throw std::invalid_argument("saved pearls require marker 106 and v15");
    if (format.pearls && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("ender pearls require v15");
    if (format.creature_air && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("creature air requires v15");
    if (format.animal_names && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("animal names require v15");
    if (format.animal_traits && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("animal traits require v15");
    if (format.animal_profile && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("animal effect profiles require v15");
    if (format.animal_attacker && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("animal attackers require v15");
    if (format.restored_hurt && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("restored hurt clock requires v15");
    if (format.creature_fire && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("creature fire requires v15");
    if (format.player_credit && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("player credit requires v15");
    if (format.inhabited_time && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("inhabited time requires v15");
    if (format.splash_effects && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("splash effects require v15");
    if (format.splashes && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("splash potions require v15");
    if (format.bottles && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("experience bottles require v15");
    if (format.eggs && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("player eggs require v15");
    if (format.snow_contact && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("snowball impacts require v15");
    if (format.snowballs && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("player snowballs require v15");
    if (format.wool_colors && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("sheep color requires v15");
    if (format.animal_fractions && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("fractional animal health requires v15");
    if (format.item_owners && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("item recipient requires v15");
    if (format.animal_effects && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("animal effects require v15");
    if (format.fixed_wounds && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("fixed animal arrow wounds require v15");
    if (format.arrow_ammo && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("carried ammunition requires v15 player arrows");
    if (format.arrow_fire && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("arrow fire requires v15");
    if (format.arrow_injuries && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("arrow injuries require v15");
    if (format.player_arrows && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("player arrows require v15");
    if (format.default_mode != c.state.default_game_mode.has_value() ||
        (format.default_mode && (!format.valid() || c.rules_id != contracts::portal_rules || *c.state.default_game_mode > 3)))
        throw std::invalid_argument("invalid default game mode");
    if (format.adventure && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("adventure requires v15");
    if (format.spawners && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("configured spawners require v15");
    if ((format.tick_targets || format.fluid_targets) && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("invalid registry tick format");
    if (format.column_biomes && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("invalid saved biome format");
    if (format.grazing && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("invalid grazing format");
    if (format.sheared && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("invalid sheep coat format");
    if (format.avatar_travel && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("player travel requires v15");
    if ((format.animal_injuries || format.walking_injuries || format.walking_flock || format.pigs) &&
        (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("invalid animal injury format");
    if (format.nether_items && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("invalid Nether item format");
    if (format.item_return && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("invalid item return format");
    if (format.item_no_gravity && c.rules_id != contracts::portal_rules)
        throw std::invalid_argument("item gravity requires a matching rule set");
    const bool players = contracts::has_player_rules(c.rules_id);
    if (!gameplay::valid_avatars(c.state, players, format.avatar_travel, format.adventure)) throw std::invalid_argument("invalid checkpoint players");
    if (players && !c.state.entity_namespace) throw std::invalid_argument("player rules require persistent identities");
    const auto& s = c.state;
    w.varlong(static_cast<std::int64_t>(s.time)).varlong(static_cast<std::int64_t>(s.next_entity_id));
    if (s.entity_namespace) {
        if (const auto ids = entity::restore_occupied_uuids(s); !ids) throw std::invalid_argument(ids.error());
        w.uuid({s.entity_namespace->high, s.entity_namespace->low});
    }
    w.varlong(static_cast<std::int64_t>(s.started));
    if (format.item_portals) w.boolean(false); // Reserved for a clean restart, outside independent columns.
    if (format.scoreboard) encode_scores(w, s.scores.image());
    if (format.bossbars) encode_bossbars(w, bars);
    if (bars.order) {
        if (!bars.valid_order()) throw std::invalid_argument("invalid boss bar order");
        const auto& order = *bars.order;
        w.u8(order.bucket_bits).u8(static_cast<std::uint8_t>(order.ranks.size()));
        for (const auto rank : order.ranks) w.u8(rank);
    }
    if (format.command_storage) detail::encode_command_storage(w, s.command_storage.image());
    w.varint(static_cast<std::int32_t>(s.game_rules.size()));
    for (const auto& [name, value] : s.game_rules) w.string(name, 64).i32(value);
    w.varlong(s.day_time);
    const auto& weather = s.weather;
    w.varint(weather.clear_time).varint(weather.rain_time).varint(weather.thunder_time);
    w.u8(static_cast<std::uint8_t>(weather.raining) | static_cast<std::uint8_t>(weather.thundering) << 1);
    w.i32(std::bit_cast<std::int32_t>(weather.rain_level)).i32(std::bit_cast<std::int32_t>(weather.thunder_level));
    w.i32(s.sequence_settings.salt)
        .u8(static_cast<std::uint8_t>(s.sequence_settings.include_world_seed) | static_cast<std::uint8_t>(s.sequence_settings.include_sequence_id) << 1);
    w.u8(s.difficulty);
    if (format.default_mode) w.u8(*s.default_game_mode);
    w.varint(static_cast<std::int32_t>(s.levels.size()));
    for (std::size_t k = 0; k < s.levels.size(); ++k)
        encode_level(w, s.levels[k], format, [&](std::size_t i) { return blocks(k, i); });
    w.varint(static_cast<std::int32_t>(s.tickets.size()));
    for (const auto& t : s.tickets)
        w.i32(static_cast<std::int32_t>(t.id)).i32(t.center.x).i32(t.center.z).u8(t.radius).u8(static_cast<std::uint8_t>(t.dimension))
            .u8(static_cast<std::uint8_t>(t.type)).u8(t.level).varlong(static_cast<std::int64_t>(t.expires));
    w.varint(static_cast<std::int32_t>(s.players.size()));
    for (const auto& p : s.players) {
        w.i64(static_cast<std::int64_t>(p.player.hi)).i64(static_cast<std::int64_t>(p.player.lo));
        stack(w, p.cursor);
        for (const auto& st : p.slots) stack(w, st);
        w.u8(p.drag_stage).u8(p.drag_type).varint(static_cast<std::int32_t>(p.drag_slots.size()));
        for (const auto slot : p.drag_slots) w.i16(slot);
        for (const auto& st : p.table) stack(w, st);
        for (const auto& st : p.cutter) stack(w, st);
        w.i16(p.cutter_recipe);
        for (const auto& st : p.smith) stack(w, st);
        for (const auto& st : p.grind) stack(w, st);
        for (const auto& st : p.loom) stack(w, st);
        w.i16(p.loom_pattern);
        w.varint(p.xp_level).f32(p.xp_progress).varint(p.xp_total).varlong(static_cast<std::int64_t>(p.xp_ready));
        for (const auto& st : p.anvil) stack(w, st);
        w.string(p.anvil_name, 256).varint(p.anvil_cost);
        for (const auto& st : p.enchant) stack(w, st);
        for (std::size_t i = 0; i < 3; ++i) w.varint(p.enchant_costs[i]).varint(p.enchant_clues[i]).varint(p.enchant_clue_levels[i]);
        w.i32(p.xp_seed);
        w.boolean(p.viewing.has_value());
        if (p.viewing) pos(w, *p.viewing);
        for (const auto& st : p.ender) stack(w, st);
        for (const auto& st : p.cartography) stack(w, st);
        w.varint(static_cast<std::int32_t>(p.known_crafting.size()));
        for (const auto r : p.known_crafting) w.varlong(r);
        w.varint(p.table_recipe);
        for (const auto& st : p.beacon) stack(w, st);
        if (players) w.boolean(p.avatar.has_value());
        if (p.avatar) {
            if (!players) throw std::invalid_argument("player avatar under legacy rules");
            encode_avatar(w, *p.avatar, format.avatar_travel, format.player_spawn, format.player_sleep);
        }
        if (format.saved_pearls) {
            w.varint(static_cast<std::int32_t>(p.pearls.size()));
            for (const auto& pearl : p.pearls) {
                const bool carried = !pearl.projectile.empty();
                w.u8(static_cast<std::uint8_t>(pearl.dimension)).uuid({pearl.uuid.high, pearl.uuid.low})
                    .f64(pearl.position.x).f64(pearl.position.y).f64(pearl.position.z)
                    .f64(pearl.velocity.x).f64(pearl.velocity.y).f64(pearl.velocity.z)
                    .i64(static_cast<std::int64_t>(pearl.own_random)).f32(pearl.yaw).f32(pearl.pitch)
                    .u8(static_cast<std::uint8_t>(pearl.left_owner) | static_cast<std::uint8_t>(carried) << 1);
                if (carried) stack(w, pearl.projectile);
            }
        }
    }
    w.varint(s.last_map_id).varint(static_cast<std::int32_t>(s.maps.size()));
    for (const auto& m : s.maps) {
        w.varint(m.id).i32(m.x_center).i32(m.z_center).u8(m.scale).u8(static_cast<std::uint8_t>(m.dimension));
        w.u8(static_cast<std::uint8_t>(m.locked | m.tracking_position << 1 | m.unlimited_tracking << 2));
        w.raw(std::as_bytes(std::span(m.colors)));
        w.varint(static_cast<std::int32_t>(m.holders.size()));
        for (const auto& h : m.holders)
            w.i64(static_cast<std::int64_t>(h.player.hi)).i64(static_cast<std::int64_t>(h.player.lo)).i64(static_cast<std::int64_t>(h.step));
    }
    w.varint(static_cast<std::int32_t>(c.extras.size()));
    for (const auto& [name, bytes] : c.extras) w.string(name, 256).prefixed_bytes(bytes);
}

struct BodyReader {
    Reader r;
    std::string error;
    std::int32_t version{};
    bool rotations{};
    bool animals{};
    bool summoned_items{};
    bool pending_hoppers{};
    bool feeding{};
    bool item_portals{};
    bool cow_activity{};
    bool item_no_gravity{};
    bool item_return{};
    bool tick_targets{};
    bool scoreboard{};
    bool bossbars{};
    bool mobile_cows{};
    bool boss_order{};
    bool sheep_activity{};
    bool chicken_activity{};
    bool nether_items{};
    bool animal_injuries{};
    bool column_biomes{};
    bool walking_injuries{};
    bool avatar_travel{};
    bool walking_flock{};
    bool pigs{};
    bool food_follow{};
    bool player_spawn{};
    bool sheared{};
    bool grazing{};
    bool player_sleep{};
    bool landing{};
    bool wild{};
    bool spawners{};
    bool default_mode{};
    bool player_arrows{};
    bool arrow_injuries{};
    bool arrow_fire{};
    bool arrow_ammo{};
    bool fixed_wounds{};
    bool animal_effects{};
    bool item_owners{};
    bool animal_fractions{};
    bool wool_colors{};
    bool snowballs{};
    bool snow_contact{};
    bool eggs{};
    bool chicken_data{};
    bool animal_levels{};
    bool bottles{};
    bool pearls{};
    bool saved_pearls{};
    bool endermites{};
    bool command_storage{};
    bool endermite_activity{};
    bool farm_variants{};
    bool splashes{};
    bool splash_effects{};
    bool inhabited_time{};
    bool player_credit{};
    bool creature_fire{};
    bool restored_hurt{};
    bool animal_attacker{};
    bool animal_profile{};
    bool animal_traits{};
    bool animal_names{};
    bool endermite_traits{};
    bool creature_air{};
    bool fluid_targets{};

    bool stack(contracts::ItemStack& s) {
        if (!get(r.u16(), s.item) || !get(r.u8(), s.count)) return false;
        if (version >= 4 && !get(r.u16(), s.damage)) return false;
        if (version < 6) return true;
        auto rest = r.rest();
        const auto size = rest.size();
        auto patch = contracts::read_patch(rest);
        if (!patch || !r.raw(size - rest.size())) {
            error = "malformed item components";
            return false;
        }
        s.components = std::move(*patch);
        return true;
    }

    template <class T>
    bool get(protocol::Decoded<T> v, T& out) {
        if (!v) {
            error = "truncated or malformed body";
            return false;
        }
        out = *v;
        return true;
    }
    bool legacy_fire(std::uint16_t& out) {
        std::uint8_t value{};
        if (!get(r.u8(), value) || value > 100) return false;
        out = value;
        return true;
    }
    bool uuid(entity::Uuid& out) {
        protocol::Uuid u;
        if (!get(r.uuid(), u)) return false;
        out = {u.high, u.low};
        return true;
    }
    bool u64(std::uint64_t& out) {
        std::int64_t v{};
        if (!get(r.varlong(), v)) return false;
        out = static_cast<std::uint64_t>(v);
        return true;
    }
    bool vec(contracts::Vec3& v) { return get(r.f64(), v.x) && get(r.f64(), v.y) && get(r.f64(), v.z); }
    // Before version 13: 1/4096 block units, converted exactly.
    bool fixed_vec(contracts::Vec3& v) {
        std::int64_t x{}, y{}, z{};
        if (!get(r.i64(), x) || !get(r.i64(), y) || !get(r.i64(), z)) return false;
        v = {static_cast<double>(x) / 4096.0, static_cast<double>(y) / 4096.0, static_cast<double>(z) / 4096.0};
        return true;
    }
    bool count(std::size_t& out, std::size_t min_bytes) {
        return get(r.length(std::size_t{1} << 28, min_bytes), out);
    }
    bool pos(contracts::BlockPos& p) { return get(r.i32(), p.x) && get(r.i32(), p.y) && get(r.i32(), p.z); }
};

bool decode_chunks(BodyReader& b, gameplay::LevelDump& s) {
    std::size_t chunks = 0;
    if (!b.count(chunks, 11)) return false;
    for (std::size_t i = 0; i < chunks; ++i) {
        WorldDump::Chunk ch;
        std::int32_t generation{};
        std::uint8_t level{};
        std::size_t secs = 0;
        if (!b.get(b.r.i32(), ch.pos.x) || !b.get(b.r.i32(), ch.pos.z) || !b.get(b.r.varint(), generation) || !b.get(b.r.u8(), level))
            return false;
        if (b.version >= 8 && (!b.get(b.r.u8(), ch.load) || !b.get(b.r.u8(), ch.simulation))) return false;
        if (b.version >= 9 && (!b.u64(ch.saved_at) || !b.u64(ch.resumes))) return false;
        if (b.inhabited_time) {
            const auto before = b.r.remaining();
            if (!b.get(b.r.varlong(), ch.inhabited_time)) return false;
            const auto bits = std::bit_width(static_cast<std::uint64_t>(ch.inhabited_time));
            const auto width = std::max<std::size_t>(1, (bits + 6) / 7);
            if (ch.inhabited_time < 0 || before - b.r.remaining() != width) {
                b.error = "invalid inhabited time";
                return false;
            }
        }
        if (b.column_biomes) {
            std::size_t count{};
            if (!b.get(b.r.length(256), count)) return false;
            if (count) {
                std::vector<std::string> palette(count);
                for (auto& key : palette) if (!b.get(b.r.string(64), key)) return false;
                gameplay::BiomeField::Cells indices;
                if (count > 1) {
                    indices.resize(gameplay::ColumnBiomes::cell_count(s.dimension));
                    for (auto& slot : indices) if (!b.get(b.r.u8(), slot)) return false;
                }
                auto saved = gameplay::ColumnBiomes::create(s.dimension, std::move(palette), std::move(indices));
                if (!saved) {
                    b.error = saved.error();
                    return false;
                }
                ch.biomes = std::move(*saved);
            }
        }
        if (!b.count(secs, 6)) return false;
        // Column and section positions stay within the coordinates block
        // positions can express; the engine checks them against the world.
        if (level > (b.version >= 8 ? 3 : 2) || generation < 0 ||
            ch.pos.x < -max_chunk || ch.pos.x > max_chunk || ch.pos.z < -max_chunk || ch.pos.z > max_chunk) {
            b.error = "invalid column";
            return false;
        }
        ch.generation = static_cast<std::uint32_t>(generation);
        if (b.version >= 8) {
            ch.level = static_cast<gameplay::ChunkLevel>(level);
        } else {
            // Before version 8: unloaded, loaded (border) or ticking.
            ch.level = level == 2 ? gameplay::ChunkLevel::entity_ticking : level == 1 ? gameplay::ChunkLevel::border : gameplay::ChunkLevel::unloaded;
            ch.load = ch.simulation = level == 2 ? 31 : level == 1 ? 33 : contracts::unloaded_level;
            if (level == 1) ch.simulation = contracts::unloaded_level;
        }
        s.chunks.push_back(ch);
        for (std::size_t k = 0; k < secs; ++k) {
            std::int32_t sy{};
            std::size_t palette_size = 0;
            if (!b.get(b.r.i32(), sy) || !b.count(palette_size, 1)) return false;
            if (sy < -max_section_y || sy > max_section_y) {
                b.error = "invalid section";
                return false;
            }
            if (palette_size == 0 || palette_size > 4096) {
                b.error = "invalid palette";
                return false;
            }
            std::vector<std::uint32_t> palette(palette_size);
            for (auto& p : palette) {
                std::int32_t raw{};
                if (!b.get(b.r.varint(), raw)) return false;
                p = static_cast<std::uint32_t>(raw);
            }
            std::array<std::uint32_t, 4096> values{};
            if (palette_size > 1) {
                const auto bits = static_cast<unsigned>(std::bit_width(palette_size - 1));
                const unsigned per_long = 64 / bits;
                for (std::size_t base = 0; base < 4096; base += per_long) {
                    std::int64_t word{};
                    if (!b.get(b.r.i64(), word)) return false;
                    for (unsigned j = 0; j < per_long && base + j < 4096; ++j) {
                        values[base + j] = static_cast<std::uint32_t>((static_cast<std::uint64_t>(word) >> (j * bits)) & ((1ULL << bits) - 1));
                        if (values[base + j] >= palette_size) {
                            b.error = "palette index out of range";
                            return false;
                        }
                    }
                }
            }
            for (std::size_t idx = 0; idx < 4096; ++idx) {
                const auto raw = palette[values[idx]];
                if (raw == 0) continue; // air
                s.blocks.push_back({contracts::BlockPos{ch.pos.x * 16 + static_cast<std::int32_t>(idx & 15),
                                                        sy * 16 + static_cast<std::int32_t>(idx >> 8),
                                                        ch.pos.z * 16 + static_cast<std::int32_t>((idx >> 4) & 15)},
                                    raw});
            }
        }
    }
    return true;
}

bool decode_block_entities(BodyReader& b, gameplay::LevelDump& s) {
    std::size_t n = 0;
    if (!b.count(n, 20)) return false;
    for (std::size_t i = 0; i < n; ++i) {
        contracts::BlockPos p;
        gameplay::BlockEntity be;
        std::uint8_t kind{};
        std::size_t slots = 0;
        if (!b.pos(p) || !b.get(b.r.u8(), kind) || !b.u64(be.order) || !b.count(slots, 3)) return false;
        be.kind = static_cast<gameplay::BlockType>(kind);
        be.slots.resize(slots);
        for (auto& st : be.slots)
            if (!b.stack(st)) return false;
        std::int32_t moving{};
        if (b.pending_hoppers && be.kind == gameplay::BlockType::hopper) {
            if (!b.get(b.r.i16(), be.cooldown)) return false;
        } else {
            std::uint8_t timer{};
            if (!b.get(b.r.u8(), timer)) return false;
            be.cooldown = timer;
        }
        if (!b.get(b.r.u8(), be.signal) || !b.get(b.r.i32(), moving) || !b.get(b.r.u8(), be.progress)
            || !b.get(b.r.u8(), be.motion))
            return false;
        if (b.version >= 3) {
            std::int64_t ticked{};
            if (!b.get(b.r.varlong(), ticked) || ticked < 0) return false;
            be.ticked = static_cast<gameplay::Tick>(ticked);
        }
        if (!be.valid_cooldown(b.pending_hoppers)) return false;
        if (b.version >= 6) {
            auto rest = b.r.rest();
            const auto size = rest.size();
            auto patch = contracts::read_patch(rest);
            if (!patch || !b.r.raw(size - rest.size())) return false;
            be.components = std::move(*patch);
            protocol::Bytes saved;
            if (!b.get(b.r.prefixed_bytes(1u << 21), saved)) return false;
            be.saved = contracts::Blob(std::move(saved));
        }
        if (b.version >= 28) {
            if (!b.get(b.r.i32(), be.lit_time) || !b.get(b.r.i32(), be.lit_total) || !b.get(b.r.i32(), be.cook_time)
                || !b.get(b.r.i32(), be.cook_total))
                return false;
            if (be.lit_time < 0 || be.lit_total < 0 || be.cook_time < 0 || be.cook_total < 0) return false;
        }
        if (b.version >= 32) {
            if (!b.get(b.r.u16(), be.disabled) || !b.get(b.r.i32(), be.crafting_ticks)) return false;
            if (be.disabled > 0x1FF || be.crafting_ticks < 0) return false;
        }
        if (b.version >= 39) {
            std::int32_t recipes{};
            if (!b.get(b.r.varint(), recipes) || recipes < 0 || recipes > 4096) return false;
            for (std::int32_t k = 0; k < recipes; ++k) {
                std::string id;
                std::int32_t count{};
                if (!b.get(b.r.string(256), id) || !b.get(b.r.varint(), count) || count < 1) return false;
                if (!be.recipes_used.empty() && be.recipes_used.back().first >= id) return false; // ascending, once each
                be.recipes_used.emplace_back(std::move(id), count);
            }
        }
        if (b.version >= 43) {
            std::int32_t viewers{};
            if (!b.get(b.r.varint(), viewers) || viewers < 0 || viewers > 256) return false;
            for (std::int32_t k = 0; k < viewers; ++k) {
                std::int64_t hi{}, lo{};
                if (!b.get(b.r.i64(), hi) || !b.get(b.r.i64(), lo)) return false;
                be.viewers.push_back({static_cast<std::uint64_t>(hi), static_cast<std::uint64_t>(lo)});
            }
        }
        if (b.version >= 53) {
            std::uint8_t beam{};
            if (!b.get(b.r.u8(), be.levels) || !b.get(b.r.u8(), be.primary) || !b.get(b.r.u8(), be.secondary) || !b.get(b.r.u8(), beam))
                return false;
            if (be.levels > 4 || be.primary > gameplay::effects::count || be.secondary > gameplay::effects::count || beam > 1) return false;
            be.beam = beam == 1;
        }
        be.moving = static_cast<std::uint32_t>(moving);
        if (b.spawners && be.kind == gameplay::BlockType::other) {
            std::uint8_t species{};
            if (!b.get(b.r.u8(), species)) return false;
            if (species) {
                contracts::PassiveSpawner cage{static_cast<contracts::AnimalSpecies>(species)};
                if (!b.get(b.r.i16(), cage.delay) || !b.get(b.r.i16(), cage.min_delay) || !b.get(b.r.i16(), cage.max_delay) ||
                    !b.get(b.r.i16(), cage.count) || !b.get(b.r.i16(), cage.nearby) ||
                    !b.get(b.r.i16(), cage.activation_range) || !b.get(b.r.i16(), cage.spawn_range)) return false;
                be.spawner = cage;
                if (!be.valid_spawner()) return false;
            }
        }
        s.block_entities.push_back({p, std::move(be)});
    }
    // Before version 28 furnaces, smokers and blast furnaces, before 32
    // crafters, before 35 brewing stands, before 42 lecterns, before 43
    // trapped chests (modeled as chests), before 44 barrels, before 45
    // composters, before 46 ender chests, before 47 shulker boxes and before
    // 48 chiseled bookshelves had no rules of their own: their
    // registry states become the modeled ones, and their block entities
    // start empty (they could hold nothing the rules used).
    const auto newly_modeled = [&](gameplay::BlockType type, std::uint32_t since) {
        if (b.version >= static_cast<std::int32_t>(since)) return;
        std::set<contracts::BlockPos> converted;
        for (auto& [p, raw] : s.blocks) {
            if (static_cast<gameplay::BlockType>(raw & 0xFF) != gameplay::BlockType::other) continue;
            const auto state = raw >> 8;
            const auto block = gameplay::registry::block_of(state);
            if (!block || !gameplay::modeled_block(*block)) continue;
            if (const auto now = gameplay::physics::modeled_state_of(state); now && now->is(type)) {
                raw = now->raw();
                converted.insert(p);
            }
        }
        for (auto& [p, be] : s.block_entities)
            if (converted.contains(p) && be.kind == gameplay::BlockType::other)
                be = gameplay::BlockEntity{type, be.order, std::vector<contracts::ItemStack>(gameplay::container_size(type)), 0};
    };
    newly_modeled(gameplay::BlockType::furnace, 28);
    newly_modeled(gameplay::BlockType::crafter, 32);
    newly_modeled(gameplay::BlockType::brewing_stand, 35);
    newly_modeled(gameplay::BlockType::lectern, 42);
    newly_modeled(gameplay::BlockType::chest, 43);
    newly_modeled(gameplay::BlockType::barrel, 44);
    newly_modeled(gameplay::BlockType::composter, 45);
    newly_modeled(gameplay::BlockType::ender_chest, 46);
    newly_modeled(gameplay::BlockType::shulker_box, 47);
    newly_modeled(gameplay::BlockType::chiseled_bookshelf, 48);
    // Before 53 beacons had no rules of their own either. Their block
    // entities keep the levels and powers their saved data names (as the
    // target version saves them: Levels, primary_effect, secondary_effect;
    // not a name, kept as a protocol's component), and those set without a
    // block entity get one.
    if (b.version < 53) {
        std::set<contracts::BlockPos> beacons;
        for (auto& [p, raw] : s.blocks) {
            if (static_cast<gameplay::BlockType>(raw & 0xFF) != gameplay::BlockType::other) continue;
            const auto now = gameplay::physics::modeled_state_of(raw >> 8);
            if (!now || !now->is(gameplay::BlockType::beacon)) continue;
            raw = now->raw();
            beacons.insert(p);
        }
        const auto power = [](const protocol::nbt::Tag& saved, std::string_view key) -> std::uint8_t {
            const auto* tag = saved.find(key);
            if (!tag || tag->type() != protocol::nbt::TagType::string) return 0;
            const auto id = gameplay::effects::id(tag->text());
            return id && gameplay::effects::is_beacon_power(*id) ? static_cast<std::uint8_t>(*id + 1) : std::uint8_t{0};
        };
        std::set<contracts::BlockPos> with_entity;
        for (auto& [p, be] : s.block_entities) {
            if (!beacons.contains(p) || be.kind != gameplay::BlockType::other) continue;
            gameplay::BlockEntity beacon{gameplay::BlockType::beacon, be.order, {}, 0};
            protocol::Reader r(be.saved.bytes());
            if (const auto saved = protocol::nbt::read_network(r); saved && saved->type() == protocol::nbt::TagType::compound) {
                if (const auto* levels = saved->find("Levels"); levels && levels->type() == protocol::nbt::TagType::int_)
                    beacon.levels = static_cast<std::uint8_t>(std::clamp<std::int64_t>(levels->integer(), 0, 4));
                beacon.primary = power(*saved, "primary_effect");
                beacon.secondary = power(*saved, "secondary_effect");
            }
            be = std::move(beacon);
            with_entity.insert(p);
        }
        for (const auto p : beacons)
            if (!with_entity.contains(p)) {
                gameplay::BlockEntity beacon{gameplay::BlockType::beacon, s.next_block_entity_order++, {}, 0};
                const auto at = std::ranges::lower_bound(s.block_entities, p, {}, [](const auto& e) { return e.first; });
                s.block_entities.insert(at, {p, std::move(beacon)});
            }
    }
    return true;
}

bool decode_effects(BodyReader& b, std::vector<gameplay::effects::Effect>& list) {
    std::size_t effects{};
    if (!b.count(effects, 7) || effects > gameplay::effects::count) return false;
    list.resize(effects);
    for (auto& effect : list) {
        std::size_t count{};
        if (!b.get(b.r.u8(), effect.id) || !b.count(count, 5) || count == 0 || count > 256) return false;
        effect.levels.resize(count);
        for (auto& l : effect.levels)
            if (!b.get(b.r.varint(), l.amplifier) || !b.get(b.r.varint(), l.duration) || !b.get(b.r.boolean(), l.ambient) ||
                !b.get(b.r.boolean(), l.particles) || !b.get(b.r.boolean(), l.icon)) return false;
    }
    return true;
}

bool decode_entities(BodyReader& b, gameplay::LevelDump& s) {
    std::size_t n = 0;
    if (!b.count(n, 55)) return false;
    for (std::size_t i = 0; i < n; ++i) {
        gameplay::Entity e;
        gameplay::EntityFields fields;
        auto tag = gameplay::EntityKind::item;
        std::int32_t age{};
        if (!b.u64(e.id.value)) return false;
        if (b.version >= detail::identity_format && !b.uuid(e.uuid)) return false;
        std::uint64_t ticks{};
        if (b.version >= detail::first_entity_kind_format) {
            std::uint8_t kind{};
            if (!b.get(b.r.u8(), kind) || (b.version >= 14 && !b.u64(ticks)) || !b.vec(e.position) || !b.vec(e.velocity)) return false;
            tag = static_cast<gameplay::EntityKind>(kind);
        } else if (!b.fixed_vec(e.position) || !b.fixed_vec(e.velocity)) {
            return false;
        }
        if (!b.stack(fields.stack) || !b.get(b.r.varint(), age) || !b.u64(e.last_tick) || !b.get(b.r.boolean(), e.on_ground)) return false;
        if (b.version >= 4 && !b.get(b.r.u16(), fields.pickup_delay)) return false;
        if (b.version >= 15 && !b.u64(e.returns)) return false;
        if (b.version >= 16) {
            std::int32_t carried{};
            std::uint64_t fall_time{};
            if (!b.get(b.r.i32(), carried) || !b.u64(fall_time)) return false;
            const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(carried));
            if (!state || fall_time > UINT32_MAX) {
                b.error = "invalid falling block";
                return false;
            }
            fields.carried = *state;
            fields.fall_time = static_cast<std::uint32_t>(fall_time);
        }
        if (b.version >= 17 && !b.get(b.r.varint(), fields.fuse)) return false;
        if (b.version >= 18 && !b.get(b.r.varint(), fields.health)) return false;
        if (b.version >= 19 && (!b.get(b.r.boolean(), fields.in_ground) || !b.get(b.r.varint(), fields.life) || !b.get(b.r.varint(), fields.fire))) return false;
        if (b.version >= 20 && (!b.get(b.r.u8(), fields.variant) || !b.get(b.r.u8(), fields.status) || !b.get(b.r.f64(), fields.last_dy) || !b.get(b.r.boolean(), fields.in_water))) return false;
        if (b.version >= 21 && (!b.u64(e.piston_tick) || !b.vec(e.piston_push))) return false;
        if (b.version >= 23 && (!b.get(b.r.f32(), fields.yaw) || !b.get(b.r.boolean(), fields.flipped))) return false;
        if (b.version >= 25 && !b.get(b.r.f64(), e.fall_distance)) return false;
        if (b.version >= 36 && (!b.get(b.r.varint(), fields.experience) || !b.get(b.r.varint(), fields.orbs))) return false;
        if (b.version >= 38) {
            std::int64_t state{};
            if (!b.get(b.r.boolean(), e.seeded) || !b.get(b.r.i64(), state)) return false;
            e.own_random = static_cast<std::uint64_t>(state);
            if (e.own_random >> 48 || (!e.seeded && e.own_random != 0)) {
                b.error = "invalid entity random";
                return false;
            }
        }
        if (tag == gameplay::EntityKind::endermite) {
            auto& m = fields.endermite.emplace();
            if (!b.endermites || !e.seeded || !b.get(b.r.u16(), m.lifetime) ||
                !b.get(b.r.f32(), m.yaw) || !b.get(b.r.f32(), m.pitch) || !b.get(b.r.f32(), m.head_yaw) ||
                !b.get(b.r.f32(), m.health) || !b.get(b.r.u8(), m.hurt_time) || !b.get(b.r.u8(), m.death_time)) {
                b.error = "invalid or unmarked endermite";
                return false;
            }
            if (b.endermite_activity) {
                protocol::Uuid target;
                auto& a = m.activity;
                if (!b.get(b.r.uuid(), target) || !b.get(b.r.f32(), a.last_hit) || !b.get(b.r.u16(), a.idle_ticks) ||
                    !b.get(b.r.u8(), a.attack_delay) || !b.get(b.r.u8(), a.unseen) ||
                    !b.get(b.r.u8(), a.search_delay) || !b.get(b.r.u8(), a.waypoint) ||
                    !b.legacy_fire(a.arrow_fire)) return false;
                a.target = {target.high, target.low};
            }
        }
        const bool splash = tag == gameplay::EntityKind::splash;
        const bool pearl = tag == gameplay::EntityKind::ender_pearl;
        if (splash || pearl || tag == gameplay::EntityKind::egg || tag == gameplay::EntityKind::experience_bottle) {
            const bool egg = tag == gameplay::EntityKind::egg;
            const bool marked = egg ? b.eggs && (b.animal_levels || s.dimension == contracts::DimensionId::overworld)
                                    : pearl ? b.pearls : splash ? b.splashes : b.bottles;
            std::uint8_t flags{};
            if (!marked || !b.get(b.r.u8(), flags) || flags > 3 || (splash && !(flags & 2U))) {
                b.error = "invalid throwable flags or host";
                return false;
            }
            protocol::Uuid owner;
            auto& shot = (egg ? fields.player_egg : pearl ? fields.player_pearl :
                          splash ? fields.player_splash : fields.player_bottle).emplace();
            if (!b.get(b.r.uuid(), owner) || !b.get(b.r.f32(), shot.yaw) || !b.get(b.r.f32(), shot.pitch))
                return false;
            shot.owner = {owner.high, owner.low};
            shot.left_owner = flags & 1U;
            if ((flags & 2U) && (!b.stack(shot.projectile) || shot.projectile.empty())) {
                b.error = "invalid throwable stack";
                return false;
            }
            if (pearl && !b.get(b.r.u8(), fields.pearl_ticket_delay)) return false;
        }
        if (b.snowballs && tag == gameplay::EntityKind::snowball) {
            std::uint8_t flags{};
            if (!b.get(b.r.u8(), flags)) return false;
            if (flags) {
                if (!(flags & 1U) || flags > 7) {
                    b.error = "invalid player snowball flags";
                    return false;
                }
                protocol::Uuid owner;
                auto& ball = fields.player_snowball.emplace();
                if (!b.get(b.r.uuid(), owner) || !b.get(b.r.f32(), ball.yaw) || !b.get(b.r.f32(), ball.pitch))
                    return false;
                ball.owner = {owner.high, owner.low};
                ball.left_owner = flags & 2U;
                if ((flags & 4U) && (!b.stack(ball.projectile) || ball.projectile.empty())) {
                    b.error = "invalid snowball stack";
                    return false;
                }
            }
        }
        if (b.player_arrows && tag == gameplay::EntityKind::arrow) {
            std::uint8_t flags{};
            if (!b.get(b.r.u8(), flags)) return false;
            if (flags) {
                if (!(flags & 1U) || flags > (b.arrow_ammo ? 31 : 15)) {
                    b.error = "invalid player arrow flags";
                    return false;
                }
                protocol::Uuid owner;
                auto& shot = fields.player_arrow.emplace();
                if (!b.get(b.r.uuid(), owner) || !b.get(b.r.u8(), shot.shake) || !b.get(b.r.f32(), shot.yaw) ||
                    !b.get(b.r.f32(), shot.pitch) || !b.get(b.r.u8(), shot.power) || !b.get(b.r.u8(), shot.punch))
                    return false;
                shot.owner = {owner.high, owner.low};
                shot.creative_only = flags & 2U;
                shot.critical = flags & 4U;
                shot.left_owner = flags & 8U;
                if ((flags & 16U) && (!b.stack(shot.projectile) || shot.projectile.empty())) {
                    b.error = "invalid arrow ammunition";
                    return false;
                }
            }
        }
        if (b.rotations && tag == gameplay::EntityKind::item &&
            (!b.get(b.r.f32(), fields.item_rotation.yaw) || !b.get(b.r.f32(), fields.item_rotation.pitch))) return false;
        if (b.summoned_items && tag == gameplay::EntityKind::item && !b.get(b.r.boolean(), fields.command_summon)) return false;
        if (b.item_portals && tag == gameplay::EntityKind::item &&
            (!b.get(b.r.boolean(), fields.item_portal.pending) || !b.get(b.r.i32(), fields.item_portal.cooldown))) return false;
        if (b.item_no_gravity && tag == gameplay::EntityKind::item && !b.get(b.r.boolean(), fields.item_no_gravity))
            return false;
        if (b.item_return && tag == gameplay::EntityKind::item && !b.get(b.r.boolean(), fields.item_portal.returning))
            return false;
        if (tag == gameplay::EntityKind::item) {
            if (b.nether_items) {
                bool entry{};
                if (!b.get(b.r.boolean(), entry) || (entry && !b.pos(fields.item_portal.nether_entry.emplace()))) return false;
            } else if (fields.item_portal.needs_nether(s.dimension)) {
                b.error = "unmarked Nether item";
                return false;
            }
            if (b.item_owners) {
                bool owned{};
                if (!b.get(b.r.boolean(), owned)) return false;
                if (owned) {
                    protocol::Uuid owner;
                    if (!b.get(b.r.uuid(), owner)) return false;
                    fields.item_owner = contracts::PlayerKey{owner.high, owner.low};
                }
            }
        }
        const bool pig = tag == gameplay::EntityKind::pig;
        if (pig && (!b.pigs || (s.dimension != contracts::DimensionId::overworld && !b.animal_levels))) return false;
        if (gameplay::animal_species(tag)) {
            if (!b.animals) {
                b.error = "unmarked stationary animal";
                return false;
            }
            auto& payload = fields.animal.emplace();
            auto& t = payload.timers;
            bool floating{}, has_egg{}, sheared{};
            if (!b.get(b.r.i32(), t.age) || !b.get(b.r.i32(), t.in_love) || !b.get(b.r.boolean(), t.no_ai) ||
                !b.get(b.r.boolean(), floating) || !b.get(b.r.boolean(), has_egg)) return false;
            if (has_egg && !b.get(b.r.i32(), t.egg_lay_time.emplace())) return false;
            if (b.sheared && tag == gameplay::EntityKind::sheep && !b.get(b.r.boolean(), sheared))
                return false;
            payload.no_gravity = floating;
            payload.sheared = sheared;
            if (b.wool_colors && tag == gameplay::EntityKind::sheep) {
                std::uint8_t color{};
                if (!b.get(b.r.u8(), color) || color > 15) return false;
                payload.wool_color = color;
            }
            if (b.grazing && tag == gameplay::EntityKind::sheep && !b.get(b.r.u8(), t.grazing))
                return false;
            if (b.feeding) {
                bool present{};
                if (!b.get(b.r.i32(), payload.forced_age) || !b.get(b.r.boolean(), present)) return false;
                if (present) {
                    protocol::Uuid cause;
                    if (!b.get(b.r.uuid(), cause)) return false;
                    payload.love_cause = contracts::PlayerKey{cause.high, cause.low};
                }
            }
            if (stores_activity(b, tag)) {
                auto& a = payload.activity;
                std::uint8_t origin{}, decision{};
                if (!b.get(b.r.u8(), origin)) return false;
                a.origin = static_cast<gameplay::animal::BreedOrigin>(origin);
                if (a.from_spawner() && !b.spawners) return false;
                if (a.wild() && !b.wild) return false;
                if (pig && !origin && s.dimension != contracts::DimensionId::overworld) return false;
                if (origin) {
                    bool has_target{};
                    if ((!b.animal_levels && s.dimension != contracts::DimensionId::overworld) ||
                        !gameplay::breeding_host(tag, a.origin, s.dimension) ||
                        !b.get(b.r.u8(), decision) || !b.get(b.r.boolean(), has_target)) return false;
                    a.next = static_cast<gameplay::animal::BreedDecision>(decision);
                    if (has_target) {
                        protocol::Uuid target;
                        if (!b.get(b.r.uuid(), target) || !b.get(b.r.u8(), a.elapsed)) return false;
                        a.target = {target.high, target.low};
                        if (a.target == entity::Uuid{}) return false;
                    }
                    if (a.walking()) {
                        if (!pig && !(a.flock_walking() ? b.walking_flock : b.mobile_cows)) return false;
                        if (!b.get(b.r.f32(), a.yaw) || !b.get(b.r.u8(), a.waypoint_code)) return false;
                        if (b.food_follow) {
                            auto& f = payload.food_follow;
                            if (!b.get(b.r.boolean(), f.active) || !b.get(b.r.u8(), f.cooldown) ||
                                !b.get(b.r.u8(), f.waypoint)) return false;
                        }
                    }
                }
            }
            if (stores_injury(b, tag, payload)) {
                auto& injury = payload.injury;
                if (!b.get(b.r.u8(), injury.damage) || !b.get(b.r.u8(), injury.hurt_time) ||
                    !b.get(b.r.u8(), injury.death_time)) return false;
                if (b.landing && !payload.fixed_profile() && tag != gameplay::EntityKind::chicken) {
                    bool landed{};
                    if (!b.get(b.r.boolean(), landed)) return false;
                    injury.landed = landed;
                }
                if (b.arrow_injuries) {
                    std::uint8_t loss{};
                    if (!b.get(b.r.u8(), loss) || loss > gameplay::AnimalInjury::maximum(tag)) return false;
                    injury.arrow_damage = loss;
                }
                if (b.arrow_fire && !b.legacy_fire(t.arrow_fire)) return false;
            }
            if (b.animal_effects) {
                bool recovered{};
                if (!b.get(b.r.boolean(), recovered) || !decode_effects(b, fields.animal_effects)) return false;
                payload.injury.recovered = recovered;
            }
            if (!payload.injury.valid(tag)) return false;
            if (b.animal_fractions) {
                auto& f = fields.animal_fractions;
                std::uint8_t flags{};
                if (!b.get(b.r.u8(), flags) || flags > 3 ||
                    ((flags & 1) && (!b.get(b.r.f32(), f.remaining) || !f.remaining)) ||
                    ((flags & 2) && (!b.get(b.r.f32(), f.previous) || !f.previous)) ||
                    !f.valid(tag, payload.injury)) return false;
            }
            if (b.snow_contact) {
                std::uint8_t value{};
                if (!b.get(b.r.u8(), value) || value > 11) return false;
                if (value) payload.snow_contact = static_cast<std::uint8_t>(value - 1);
            }
            if (b.chicken_data && tag == gameplay::EntityKind::chicken) {
                std::uint8_t flags{};
                if (!b.get(b.r.u8(), flags) || flags > 6 || (flags & 3U) == 3U) return false;
                if (flags && !payload.chicken_offspring(tag)) return false;
                payload.variant = static_cast<gameplay::ChickenVariant>(flags & 3U);
                payload.hatched = flags & 4U;
                if (payload.hatched && !payload.activity.walking() &&
                    !b.get(b.r.f32(), payload.activity.yaw)) return false;
            }
            if (b.farm_variants && payload.variant_slot(tag)) {
                std::uint8_t variant{};
                if (!b.get(b.r.u8(), variant) || variant > 2) return false;
                payload.variant = static_cast<contracts::AnimalVariant>(variant);
            }
        }
        if (b.splash_effects && (fields.endermite || (fields.animal && !fields.animal->injury.active())) &&
            !decode_effects(b, fields.splash_effects)) return false;
        if (b.player_credit && (fields.animal || fields.endermite)) {
            auto& credit = fields.animal ? fields.animal->player_credit : fields.endermite->player_credit;
            if (!b.get(b.r.u8(), credit) || credit > gameplay::player_credit_ticks) return false;
        }
        if (fields.animal || fields.endermite) {
            // Never reinterpret a misplaced legacy timer, even in a
            // column containing other, correctly marked long timers.
            if (fields.animal && fields.animal->extended_fire()) return false;
            if (b.creature_fire) {
                std::uint16_t extra{};
                if (!b.get(b.r.u16(), extra) || extra > gameplay::max_creature_fire) return false;
                if (extra) {
                    auto& fire = fields.animal ? fields.animal->timers.arrow_fire : fields.endermite->activity.arrow_fire;
                    if (fire) return false;
                    fire = extra;
                    if (!(fields.animal ? fields.animal->extended_fire() : fields.endermite->extended_fire())) return false;
                }
            }
        }
        if (b.restored_hurt && fields.animal &&
            (!b.get(b.r.u8(), fields.animal->restored_hurt) || fields.animal->restored_hurt > 10)) return false;
        if (b.animal_attacker && (fields.animal || fields.endermite)) {
            auto& source = fields.animal_attacker;
            std::uint8_t flags{};
            if (!b.get(b.r.u8(), flags) || flags > 15) return false;
            source.player = (flags & 1) != 0;
            source.mob = (flags & 2) != 0;
            source.loading = (flags & 4) != 0;
            if (source.player || source.mob) {
                protocol::Uuid owner;
                if (!b.get(b.r.uuid(), owner)) return false;
                source.owner = {owner.high, owner.low};
            }
            if (source.player && !b.get(b.r.i32(), source.player_stamp)) return false;
            if ((flags & 8) && (!b.get(b.r.i32(), source.mob_stamp) || !source.mob_stamp)) return false;
            if (source.loading && !b.get(b.r.i32(), source.previous_stamp)) return false;
        }
        if (b.animal_profile && (fields.animal || fields.endermite)) {
            auto& profile = fields.animal_profile;
            std::uint8_t flags{};
            if (!b.get(b.r.u8(), flags) || flags > 127) return false;
            profile.detached = flags & 15;
            profile.speed_base = (flags & 16) != 0;
            if (flags & 32) {
                std::uint8_t amp{}, display{};
                if (!b.get(b.r.u8(), amp) || !b.get(b.r.u8(), display) || display > 7) return false;
                profile.expired_poison = gameplay::effects::Level{amp, 0, (display & 1) != 0, (display & 2) != 0,
                                                                 (display & 4) != 0};
            }
            if ((flags & 64) && (!b.get(b.r.f32(), profile.high_hit) || !profile.high_hit)) return false;
        }
        if (b.animal_traits && fields.animal) {
            auto& traits = fields.animal_traits;
            std::uint8_t flags{};
            if (!b.get(b.r.u8(), flags) || flags > 127) return false;
            traits.mobile = (flags & 1) != 0;
            traits.persistent = (flags & 2) == 0;
            traits.left_handed = (flags & 4) != 0;
            if (flags & 8) {
                double amount{};
                if (!b.get(b.r.f64(), amount) || !std::isfinite(amount)) return false;
                traits.follow_bonus = amount;
            }
            if ((flags & 16) && (!b.get(b.r.f32(), traits.yaw) || !b.get(b.r.f32(), traits.pitch) ||
                                 !traits.angles())) return false;
            traits.held_motion = (flags & 32) != 0;
            traits.floating = (flags & 64) != 0;
            if (!traits.valid()) return false;
        }
        if (b.animal_names && (fields.animal || fields.endermite)) {
            auto& display = fields.animal_name;
            std::uint8_t flags{};
            if (!b.get(b.r.u8(), flags) || flags > 7 || ((flags & 4) && !(flags & 1))) return false;
            display.visible = (flags & 2) != 0;
            display.persistent = (flags & 4) != 0;
            if (flags & 1) {
                std::int32_t release{};
                protocol::Bytes bytes;
                if (!b.get(b.r.varint(), release) || (release != 769 && release != 772) ||
                    !b.get(b.r.prefixed_bytes(1U << 20), bytes)) return false;
                display.text = contracts::ComponentPatch::make(release,
                    {{gameplay::AnimalName::custom_name, std::move(bytes)}}, {}, {});
                if (!canonical_name(display.text)) return false;
            }
        }
        if (b.endermite_traits && fields.endermite) {
            auto& t = fields.endermite->traits;
            std::uint8_t flags{};
            if (!b.get(b.r.u8(), flags) || (flags & 128)) return false;
            t.no_ai = (flags & 1) != 0;
            t.no_gravity = (flags & 2) != 0;
            t.persistent = (flags & 4) != 0;
            t.left_handed = (flags & 8) != 0;
            if (flags & 16) {
                double bonus{};
                if (!b.get(b.r.f64(), bonus)) return false;
                t.follow_bonus = bonus;
            }
            if ((flags & 32) && (!b.get(b.r.u8(), t.restored_hurt) || !t.restored_hurt)) return false;
            if (flags & 64) {
                std::int32_t lifetime{};
                if (!b.get(b.r.i32(), lifetime)) return false;
                t.extended_lifetime = lifetime;
            }
            if (!fields.endermite->valid_traits(t)) return false;
        }
        if (b.creature_air && (fields.animal || fields.endermite) && !b.get(b.r.i32(), e.air)) return false;
        if (fields.experience < -32768 || fields.orbs < 1) {
            b.error = "invalid experience orb";
            return false;
        }
        fields.age = age;
        // Before version 14 nothing reset an item's age, which counted every
        // tick since it was spawned.
        if (b.version < 14) ticks = static_cast<std::uint32_t>(std::max(age, 0));
        if (ticks > UINT32_MAX) {
            b.error = "entity tick count out of range";
            return false;
        }
        e.tick_count = static_cast<std::uint32_t>(ticks);
        if (!e.restore_fields(tag, fields)) {
            b.error = "entity state of another kind";
            return false;
        }
        if (fields.endermite && !valid_moving_record(e)) {
            b.error = "invalid endermite";
            return false;
        }
        if ((fields.player_egg || fields.player_bottle || fields.player_pearl || fields.player_splash) &&
            (!e.seeded || !valid_moving_record(e))) {
            b.error = "invalid player throwable";
            return false;
        }
        if (fields.player_snowball && !valid_moving_record(e)) {
            b.error = "invalid player snowball";
            return false;
        }
        if (fields.player_arrow && !valid_moving_record(e)) {
            b.error = "invalid player arrow";
            return false;
        }
        if (b.item_portals && tag == gameplay::EntityKind::item && !valid_portal_item(e, s.dimension)) {
            b.error = "invalid item portal record";
            return false;
        }
        if (b.item_no_gravity && tag == gameplay::EntityKind::item && !valid_gravity_item(e)) {
            b.error = "invalid item gravity record";
            return false;
        }
        s.entities.push_back(e);
    }
    return true;
}

bool decode_ticks(BodyReader& b, gameplay::LevelDump& s) {
    std::size_t n = 0;
    if (!b.count(n, 17)) return false;
    for (std::size_t i = 0; i < n; ++i) {
        WorldDump::PendingTick t;
        std::uint8_t list{}, block{};
        if (!b.get(b.r.u8(), list) || !b.pos(t.tick.pos) || !b.get(b.r.u8(), block) || !b.u64(t.tick.due)
            || !b.get(b.r.i8(), t.tick.priority) || !b.u64(t.tick.suborder))
            return false;
        if (list > 1) {
            b.error = "invalid tick list";
            return false;
        }
        t.list = static_cast<contracts::TickList>(list);
        t.tick.block = static_cast<gameplay::BlockType>(block);
        if ((b.tick_targets && t.list == contracts::TickList::block && t.tick.block == gameplay::BlockType::other) ||
            (b.fluid_targets && t.list == contracts::TickList::fluid)) {
            const auto before = b.r.remaining();
            std::int32_t target{};
            if (!b.get(b.r.varint(), target) || target < 0 || before - b.r.remaining() != protocol::varint_size(target)) {
                b.error = "invalid registry tick encoding";
                return false;
            }
            t.tick.registry_target = static_cast<std::uint32_t>(target);
        }
        s.ticks.push_back(t);
    }
    return true;
}

bool decode_block_events(BodyReader& b, gameplay::LevelDump& s) {
    std::size_t n = 0;
    if (!b.count(n, 15)) return false;
    for (std::size_t i = 0; i < n; ++i) {
        gameplay::BlockEvent e;
        std::uint8_t block{};
        if (!b.pos(e.pos) || !b.get(b.r.u8(), block) || !b.get(b.r.u8(), e.event) || !b.get(b.r.u8(), e.param)) return false;
        e.block = static_cast<gameplay::BlockType>(block);
        s.block_events.push_back(e);
    }
    return true;
}

bool decode_turn_offs(BodyReader& b, gameplay::LevelDump& s) {
    std::size_t n = 0;
    if (b.version >= 22) {
        if (!b.count(n, 13)) return false;
        for (std::size_t i = 0; i < n; ++i) {
            std::pair<contracts::BlockPos, contracts::Tick> t;
            if (!b.pos(t.first) || !b.u64(t.second)) return false;
            s.turn_offs.push_back(t);
        }
    }
    return true;
}

bool decode_level_lists(BodyReader& b, gameplay::LevelDump& s) {
    return decode_chunks(b, s) && decode_block_entities(b, s) && decode_entities(b, s) && decode_ticks(b, s) &&
           decode_block_events(b, s) && decode_turn_offs(b, s);
}

bool decode_avatar(BodyReader& b, gameplay::PlayerAvatar& a) {
    std::uint8_t dimension{};
    if (!b.get(b.r.u8(), dimension) || !b.vec(a.position) || !b.get(b.r.f32(), a.yaw) || !b.get(b.r.f32(), a.pitch) ||
        !b.get(b.r.u8(), a.game_mode) || !b.get(b.r.u8(), a.held) || !b.get(b.r.boolean(), a.on_ground) ||
        !b.get(b.r.boolean(), a.sprinting) || !b.get(b.r.f64(), a.fall_distance) || !b.get(b.r.varint(), a.food) ||
        !b.get(b.r.f32(), a.saturation) || !b.get(b.r.f32(), a.exhaustion) || !b.get(b.r.varint(), a.food_timer)) return false;
    a.dimension = static_cast<contracts::DimensionId>(dimension);
    if (b.avatar_travel) {
        std::uint8_t flags{};
        if (!b.get(b.r.u8(), flags) || ((flags & 32) && !b.player_spawn) ||
            ((flags & 192) && (!b.player_sleep || !(flags & 64))) ||
            !b.get(b.r.varint(), a.portal.charge) ||
            !b.get(b.r.u8(), a.portal.cooldown)) return false;
        if ((flags & 1) && !b.pos(a.portal.nether_entry.emplace())) return false;
        a.portal.end_entry = flags & 2;
        if (flags & 4) {
            auto& d = a.last_death.emplace();
            std::uint8_t id{};
            if (!b.get(b.r.u8(), id) || !b.pos(d.position)) return false;
            d.dimension = static_cast<contracts::DimensionId>(id);
        }
        a.awaiting_credits = flags & 8;
        a.seen_credits = flags & 16;
        if (flags & 32) {
            auto& point = a.respawn.emplace();
            std::uint8_t id{};
            if (!b.get(b.r.u8(), id) || !b.pos(point.position) || !b.get(b.r.f32(), point.angle) ||
                !b.get(b.r.boolean(), point.forced)) return false;
            point.dimension = static_cast<contracts::DimensionId>(id);
        }
        if (flags & 64) {
            if (!b.get(b.r.u8(), a.sleep_timer)) return false;
            if ((flags & 128) && !b.pos(a.sleeping_at.emplace())) return false;
            if (!a.has_sleep_data()) return false;
        }
    }
    auto& life = a.living;
    if (!b.get(b.r.f32(), life.health) || !b.get(b.r.f32(), life.absorption) || !b.get(b.r.varint(), life.fire_ticks) ||
        !b.get(b.r.varint(), life.air) || !b.get(b.r.varint(), life.frozen_ticks) || !b.get(b.r.varint(), life.hurt_cooldown) ||
        !b.get(b.r.f32(), life.last_hurt) || !b.u64(life.ticks_alive) || !b.get(b.r.boolean(), life.dead)) return false;
    return decode_effects(b, life.effects) && gameplay::living::valid(a);
}

bool decode_bossbars(BodyReader& b, gameplay::BossSnapshot& snapshot) {
    auto& r = b.r;
    using Bars = gameplay::BossBars;
    Bars::Image image;
    const auto text = [&](std::string& target, std::size_t limit) {
        const auto size = r.u16();
        if (!size || *size > limit) return false;
        const auto bytes = r.raw(*size);
        if (!bytes) return false;
        target.assign(reinterpret_cast<const char*>(bytes->data()), bytes->size());
        return true;
    };
    std::uint8_t count{};
    if (b.bossbars && (!b.get(r.u8(), count) || count == 0 || count > Bars::max_bars)) return false;
    auto available = Bars::max_memberships;
    for (unsigned i = 0; i < count; ++i) {
        auto& [key, bar] = image.entries.emplace_back();
        if (!text(key, contracts::max_boss_id_bytes) || !text(bar.name.text, contracts::max_boss_text_bytes) ||
            !text(bar.name.color, 12)) return false;
        const auto present = r.u8(), enabled = r.u8();
        const auto value = r.i32(), maximum = r.i32();
        const auto color = r.u8(), overlay = r.u8(), flags = r.u8();
        const auto n = r.u16();
        if (!present || !enabled || !value || !maximum || !color || !overlay || !flags || *flags > 15 ||
            !n || *n > contracts::max_boss_players || *n > available) return false;
        bar.name.present = *present;
        bar.name.enabled = *enabled;
        bar.value = *value;
        bar.maximum = *maximum;
        bar.color = static_cast<contracts::BossColor>(*color);
        bar.overlay = static_cast<contracts::BossOverlay>(*overlay);
        bar.visible = *flags & 1;
        bar.darken_screen = *flags & 2;
        bar.play_music = *flags & 4;
        bar.create_fog = *flags & 8;
        available -= *n;
        for (unsigned j = 0; j < *n; ++j) {
            const auto player = r.uuid();
            if (!player) return false;
            bar.players.push_back({player->high, player->low});
        }
        if (!contracts::valid_boss_id(key) || (i && image.entries[i - 1].first >= key) || !bar.valid()) return false;
    }
    if (b.boss_order) {
        auto& order = image.order.emplace();
        std::uint8_t n{};
        if (!b.get(r.u8(), order.bucket_bits) || !b.get(r.u8(), n) || n != count) return false;
        order.ranks.resize(n);
        for (auto& rank : order.ranks)
            if (!b.get(r.u8(), rank)) return false;
        if (!image.valid_order()) return false;
    }
    snapshot = gameplay::BossSnapshot(std::move(image));
    return true;
}

bool decode_scores(Reader& r, gameplay::ScoreSnapshot& scores) {
    using Board = gameplay::Scoreboard;
    Board::Image image;
    const auto text = [&](std::string& target, std::size_t limit) {
        const auto size = r.u16();
        if (!size || *size > limit) return false;
        const auto bytes = r.raw(*size);
        if (!bytes) return false;
        target.assign(reinterpret_cast<const char*>(bytes->data()), bytes->size());
        return true;
    };
    const auto definitions = r.u8();
    if (!definitions || !*definitions || *definitions > Board::max_objectives) return false;
    for (unsigned i = 0; i < *definitions; ++i) {
        auto& def = image.objectives.emplace_back();
        if (!text(def.name, Board::max_name_bytes) || !text(def.display, Board::max_display_bytes)) return false;
        const auto hearts = r.boolean();
        if (!hearts) return false;
        def.hearts = *hearts;
    }
    const auto slots = r.u8();
    if (!slots || *slots > Board::slot_count) return false;
    for (unsigned i = 0; i < *slots; ++i) {
        const auto slot = r.u8();
        const auto id = r.u8();
        if (!slot || !id) return false;
        image.slots.emplace_back(*slot, *id);
    }
    const auto capacity = r.i32();
    const auto count = r.i32();
    if (!capacity || !count || *capacity < 0 || *count < 0 || *count > *capacity / 2 ||
        static_cast<std::size_t>(*capacity) > 2 * Board::max_scores) return false;
    image.capacity = static_cast<std::uint32_t>(*capacity);
    auto remaining = Board::max_scores;
    for (int i = 0; i < *count; ++i) {
        const auto position = r.i32();
        auto& row = image.holders.emplace_back();
        if (!position || *position < 0 || !text(row.holder, Board::max_name_bytes)) return false;
        row.position = static_cast<std::uint32_t>(*position);
        const auto n = r.u8();
        if (!n || !*n || *n > remaining || *n > *definitions) return false;
        remaining -= *n;
        for (unsigned j = 0; j < *n; ++j) {
            const auto id = r.u8();
            const auto value = r.i32();
            if (!id || !value) return false;
            row.scores.emplace_back(*id, *value);
        }
    }
    if (!Board::restore(image)) return false;
    scores = gameplay::ScoreSnapshot(std::move(image));
    return true;
}

bool decode_body(BodyReader& b, Checkpoint& c) {
    if ((b.version == detail::player_format) != (contracts::has_player_rules(c.rules_id))) return false;
    auto& s = c.state;
    if (b.version >= 7) {
        std::size_t levels = 0;
        if (!b.u64(s.time) || !b.u64(s.next_entity_id)) return false;
        if (b.version >= detail::identity_format && !b.uuid(s.entity_namespace.emplace())) return false;
        if (b.version >= 8 && !b.u64(s.started)) return false;
        if (b.item_portals) {
            bool restart{};
            if (!b.get(b.r.boolean(), restart)) return false;
            if (restart) {
                b.error = "item portal restart intent is not supported";
                return false;
            }
        }
        if (b.scoreboard && !decode_scores(b.r, s.scores)) {
            b.error = "malformed global scoreboard";
            return false;
        }
        if ((b.bossbars || b.boss_order) && !decode_bossbars(b, s.bossbars)) {
            b.error = "malformed global boss bars";
            return false;
        }
        if (b.command_storage && !detail::decode_command_storage(b.r, s.command_storage)) {
            b.error = "malformed command storage";
            return false;
        }
        if (b.version >= 10) {
            std::size_t rules = 0;
            if (!b.count(rules, 5)) return false;
            for (std::size_t k = 0; k < rules; ++k) {
                std::string name;
                std::int32_t value{};
                if (!b.get(b.r.string(64), name) || !b.get(b.r.i32(), value)) return false;
                if (!s.game_rules.emplace(std::move(name), value).second) {
                    b.error = "duplicate game rule";
                    return false;
                }
            }
        }
        if (b.version >= 11 && !b.get(b.r.varlong(), s.day_time)) return false;
        if (b.version >= 12) {
            auto& weather = s.weather;
            std::uint8_t flags{};
            std::int32_t rain{}, thunder{};
            if (!b.get(b.r.varint(), weather.clear_time) || !b.get(b.r.varint(), weather.rain_time) || !b.get(b.r.varint(), weather.thunder_time)
                || !b.get(b.r.u8(), flags) || !b.get(b.r.i32(), rain) || !b.get(b.r.i32(), thunder))
                return false;
            if (flags > 3) {
                b.error = "invalid weather";
                return false;
            }
            weather.raining = (flags & 1) != 0;
            weather.thundering = (flags & 2) != 0;
            weather.rain_level = std::bit_cast<float>(rain);
            weather.thunder_level = std::bit_cast<float>(thunder);
        }
        if (b.version >= detail::first_sequence_format) {
            std::uint8_t flags{};
            if (!b.get(b.r.i32(), s.sequence_settings.salt) || !b.get(b.r.u8(), flags)) return false;
            if (flags > 3) {
                b.error = "invalid random sequence settings";
                return false;
            }
            s.sequence_settings.include_world_seed = (flags & 1) != 0;
            s.sequence_settings.include_sequence_id = (flags & 2) != 0;
        }
        if (b.version >= 26) {
            if (!b.get(b.r.u8(), s.difficulty)) return false;
            if (s.difficulty > contracts::max_difficulty) {
                b.error = "invalid difficulty";
                return false;
            }
        }
        if (b.default_mode) {
            std::uint8_t mode{};
            if (!b.get(b.r.u8(), mode) || mode > 3) {
                b.error = "invalid default game mode";
                return false;
            }
            s.default_game_mode = mode;
        }
        if (!b.count(levels, 4)) return false;
        for (std::size_t k = 0; k < levels; ++k) {
            std::uint8_t dimension{};
            if (!b.get(b.r.u8(), dimension)) return false;
            if (!contracts::valid_dimension(dimension) || (k > 0 && static_cast<std::uint8_t>(s.levels.back().dimension) >= dimension)) {
                b.error = "invalid level";
                return false;
            }
            auto& l = s.levels.emplace_back();
            l.dimension = static_cast<contracts::DimensionId>(dimension);
            if (!b.u64(l.next_suborder) || !b.u64(l.next_block_entity_order)) return false;
            if (b.version >= 8) {
                std::size_t presences = 0;
                if (!b.u64(l.last_active)) return false;
                if (b.version >= 13 && !b.u64(l.random)) return false;
                if (b.version >= 27) {
                    std::int32_t state{};
                    if (!b.get(b.r.i32(), state)) return false;
                    l.random_tick = static_cast<std::uint32_t>(state);
                }
                if (b.version >= detail::first_sequence_format) {
                    std::size_t sequences = 0;
                    if (!b.count(sequences, 17)) return false;
                    for (std::size_t q = 0; q < sequences; ++q) {
                        std::string id;
                        std::int64_t low{}, high{};
                        if (!b.get(b.r.string(256), id) || !b.get(b.r.i64(), low) || !b.get(b.r.i64(), high)) return false;
                        if (id.empty() || (!l.sequences.empty() && l.sequences.back().first >= id)) {
                            b.error = "invalid random sequence";
                            return false;
                        }
                        l.sequences.emplace_back(std::move(id), gameplay::RandomSequence(static_cast<std::uint64_t>(low), static_cast<std::uint64_t>(high)));
                    }
                }
                if (!b.count(presences, 41)) return false;
                for (std::size_t p = 0; p < presences; ++p) {
                    gameplay::Presence presence;
                    std::int64_t hi{}, lo{};
                    if (!b.get(b.r.i64(), hi) || !b.get(b.r.i64(), lo)
                        || !(b.version >= 13 ? b.vec(presence.position) : b.fixed_vec(presence.position))
                        || !b.get(b.r.boolean(), presence.spectator) || (b.version >= 50 && !b.get(b.r.u8(), presence.held)))
                        return false;
                    if (presence.held > 8) {
                        b.error = "invalid presence";
                        return false;
                    }
                    presence.player = {static_cast<std::uint64_t>(hi), static_cast<std::uint64_t>(lo)};
                    l.presences.push_back(presence);
                }
            }
            if (!decode_level_lists(b, l)) return false;
        }
    } else {
        // Before version 7: the overworld alone, with the counters first.
        auto& l = s.level(contracts::DimensionId::overworld);
        if (!b.u64(s.time) || !b.u64(l.next_suborder) || !b.u64(s.next_entity_id) || !b.u64(l.next_block_entity_order)
            || !decode_level_lists(b, l))
            return false;
    }
    if (b.version < 9 && s.time < UINT64_MAX)
        for (auto& l : s.levels)
            for (auto& ch : l.chunks)
                if (ch.level == gameplay::ChunkLevel::unloaded) ch.saved_at = s.time + 1;
    std::size_t n = 0;
    if (!b.count(n, 13)) return false;
    for (std::size_t i = 0; i < n; ++i) {
        gameplay::Ticket t;
        std::int32_t id{};
        if (!b.get(b.r.i32(), id) || !b.get(b.r.i32(), t.center.x) || !b.get(b.r.i32(), t.center.z) || !b.get(b.r.u8(), t.radius)) return false;
        std::uint8_t load_radius{}; // before version 8; a forced square keeps none
        if (b.version >= 2 && b.version < 8 && !b.get(b.r.u8(), load_radius)) return false;
        if (b.version >= 7) {
            std::uint8_t dimension{};
            if (!b.get(b.r.u8(), dimension)) return false;
            if (!contracts::valid_dimension(dimension)) {
                b.error = "invalid ticket level";
                return false;
            }
            t.dimension = static_cast<contracts::DimensionId>(dimension);
        }
        if (b.version >= 8) {
            std::uint8_t type{};
            if (!b.get(b.r.u8(), type) || !b.get(b.r.u8(), t.level) || !b.u64(t.expires)) return false;
            if (type >= contracts::ticket_type_count) {
                b.error = "invalid ticket type";
                return false;
            }
            t.type = static_cast<contracts::TicketType>(type);
        }
        t.id = static_cast<std::uint32_t>(id);
        s.tickets.push_back(t);
    }
    if (b.version >= 4) {
        if (!b.count(n, 16 + 5 * (contracts::player_slots + 1))) return false;
        for (std::size_t i = 0; i < n; ++i) {
            gameplay::PlayerInventory p;
            std::int64_t hi{}, lo{};
            if (!b.get(b.r.i64(), hi) || !b.get(b.r.i64(), lo) || !b.stack(p.cursor)) return false;
            for (auto& st : p.slots)
                if (!b.stack(st)) return false;
            std::size_t drag = 0;
            if (!b.get(b.r.u8(), p.drag_stage) || !b.get(b.r.u8(), p.drag_type) || !b.count(drag, 2)) return false;
            p.drag_slots.resize(drag);
            for (auto& slot : p.drag_slots)
                if (!b.get(b.r.i16(), slot)) return false;
            if (b.version >= 29)
                for (auto& st : p.table)
                    if (!b.stack(st)) return false;
            if (b.version >= 30) {
                for (auto& st : p.cutter)
                    if (!b.stack(st)) return false;
                if (!b.get(b.r.i16(), p.cutter_recipe)) return false;
            }
            if (b.version >= 31)
                for (auto& st : p.smith)
                    if (!b.stack(st)) return false;
            if (b.version >= 33)
                for (auto& st : p.grind)
                    if (!b.stack(st)) return false;
            if (b.version >= 34) {
                for (auto& st : p.loom)
                    if (!b.stack(st)) return false;
                if (!b.get(b.r.i16(), p.loom_pattern)) return false;
            }
            if (b.version >= 37 && (!b.get(b.r.varint(), p.xp_level) || !b.get(b.r.f32(), p.xp_progress) || !b.get(b.r.varint(), p.xp_total)
                                    || !b.u64(p.xp_ready)))
                return false;
            if (b.version >= 40) {
                for (auto& st : p.anvil)
                    if (!b.stack(st)) return false;
                if (!b.get(b.r.string(256), p.anvil_name) || !b.get(b.r.varint(), p.anvil_cost) || p.anvil_cost < 0) return false;
            }
            if (b.version >= 41) {
                for (auto& st : p.enchant)
                    if (!b.stack(st)) return false;
                for (std::size_t k = 0; k < 3; ++k)
                    if (!b.get(b.r.varint(), p.enchant_costs[k]) || !b.get(b.r.varint(), p.enchant_clues[k])
                        || !b.get(b.r.varint(), p.enchant_clue_levels[k]) || p.enchant_costs[k] < 0 || p.enchant_clues[k] < -1
                        || p.enchant_clue_levels[k] < -1)
                        return false;
                if (!b.get(b.r.i32(), p.xp_seed)) return false;
            }
            if (b.version >= 43) {
                bool viewing{};
                if (!b.get(b.r.boolean(), viewing)) return false;
                if (viewing) {
                    contracts::BlockPos at;
                    if (!b.pos(at)) return false;
                    p.viewing = at;
                }
            }
            if (b.version >= 46)
                for (auto& st : p.ender)
                    if (!b.stack(st)) return false;
            if (b.version >= 49)
                for (auto& st : p.cartography)
                    if (!b.stack(st)) return false;
            if (b.version >= 51) {
                std::size_t known{};
                if (!b.count(known, 1)) return false;
                for (std::size_t k = 0; k < known; ++k) {
                    std::uint64_t r{};
                    // Ascending, each once.
                    if (!b.u64(r) || r > UINT32_MAX || (!p.known_crafting.empty() && r <= p.known_crafting.back())) return false;
                    p.known_crafting.push_back(static_cast<std::uint32_t>(r));
                }
            }
            if (b.version >= 52 && (!b.get(b.r.varint(), p.table_recipe) || p.table_recipe < -1)) return false;
            if (b.version >= 53)
                for (auto& st : p.beacon)
                    if (!b.stack(st)) return false;
            p.player = {static_cast<std::uint64_t>(hi), static_cast<std::uint64_t>(lo)};
            if (b.version >= detail::player_format) {
                bool present{};
                if (!b.get(b.r.boolean(), present) || (present && !decode_avatar(b, p.avatar.emplace()))) return false;
            }
            if (b.saved_pearls) {
                std::size_t count{};
                if (!b.count(count, 82) || (count && !p.avatar)) return false;
                for (std::size_t k = 0; k < count; ++k) {
                    auto& pearl = p.pearls.emplace_back();
                    std::uint8_t dimension{}, flags{};
                    protocol::Uuid uuid;
                    std::int64_t random{};
                    if (!b.get(b.r.u8(), dimension) || !contracts::valid_dimension(dimension) || !b.get(b.r.uuid(), uuid) ||
                        !b.vec(pearl.position) || !b.vec(pearl.velocity) || !b.get(b.r.i64(), random) ||
                        !b.get(b.r.f32(), pearl.yaw) || !b.get(b.r.f32(), pearl.pitch) || !b.get(b.r.u8(), flags) ||
                        flags > 3 || ((flags & 2U) && (!b.stack(pearl.projectile) || pearl.projectile.empty()))) {
                        b.error = "invalid saved pearl data";
                        return false;
                    }
                    pearl.dimension = static_cast<contracts::DimensionId>(dimension);
                    pearl.uuid = {uuid.high, uuid.low};
                    pearl.own_random = static_cast<std::uint64_t>(random);
                    pearl.left_owner = flags & 1U;
                }
            }
            s.players.push_back(std::move(p));
        }
    }
    if (b.version >= 49) {
        // One-byte ID, two centers, scale, dimension, flags and the pixels.
        // Format 50 added a holder count, which can be a single zero byte.
        const auto min_map_bytes = gameplay::map_pixels + (b.version >= 50 ? 13u : 12u);
        if (!b.get(b.r.varint(), s.last_map_id) || !b.count(n, min_map_bytes)) return false;
        for (std::size_t i = 0; i < n; ++i) {
            gameplay::MapData m;
            std::uint8_t dimension{}, flags{};
            if (!b.get(b.r.varint(), m.id) || !b.get(b.r.i32(), m.x_center) || !b.get(b.r.i32(), m.z_center) || !b.get(b.r.u8(), m.scale)
                || !b.get(b.r.u8(), dimension) || !b.get(b.r.u8(), flags))
                return false;
            std::span<const std::byte> pixels;
            if (!b.get(b.r.raw(gameplay::map_pixels), pixels)) return false;
            for (std::size_t k = 0; k < gameplay::map_pixels; ++k) m.colors[k] = static_cast<std::uint8_t>(pixels[k]);
            if (!contracts::valid_dimension(dimension) || flags > 7 || m.scale > gameplay::max_map_scale) {
                b.error = "invalid map";
                return false;
            }
            m.dimension = static_cast<contracts::DimensionId>(dimension);
            m.locked = flags & 1;
            m.tracking_position = flags & 2;
            m.unlimited_tracking = flags & 4;
            std::size_t holders = 0;
            if (b.version >= 50) {
                if (!b.count(holders, 24)) return false;
                for (std::size_t h = 0; h < holders; ++h) {
                    std::int64_t hi{}, lo{}, step{};
                    if (!b.get(b.r.i64(), hi) || !b.get(b.r.i64(), lo) || !b.get(b.r.i64(), step)) return false;
                    if (step < 0 || step > UINT32_MAX) {
                        b.error = "invalid map holder";
                        return false;
                    }
                    m.holders.push_back({{static_cast<std::uint64_t>(hi), static_cast<std::uint64_t>(lo)}, static_cast<std::uint32_t>(step)});
                }
            }
            s.maps.push_back(std::move(m));
        }
    }
    if (!b.count(n, 2)) return false;
    for (std::size_t i = 0; i < n; ++i) {
        std::string name;
        protocol::Bytes bytes;
        if (!b.get(b.r.string(256), name) || !b.get(b.r.prefixed_bytes(std::size_t{1} << 30), bytes)) return false;
        c.extras.emplace(std::move(name), std::move(bytes));
    }
    if (b.r.remaining() != 0) {
        b.error = "trailing body data";
        return false;
    }
    return true;
}

using SparseSections = std::map<std::int32_t, std::array<std::uint32_t, 4096>>;

std::vector<std::pair<std::int32_t, protocol::Bytes>> packed_sections(const SparseSections& sections) {
    std::vector<std::pair<std::int32_t, protocol::Bytes>> out;
    for (const auto& [sy, values] : sections)
        if (auto bytes = encode_section([&](std::size_t n) { return values[n]; }); !bytes.empty())
            out.emplace_back(sy, std::move(bytes));
    return out;
}

constexpr std::string_view column_magic = "CIRCCOL\x01";
struct Field {
    std::string_view tag;
    bool (*read)(BodyReader&, gameplay::LevelDump&);
};

constexpr std::array column_fields{
    Field{"sections", decode_chunks},
    Field{"block_entities", decode_block_entities},
    Field{"entities", decode_entities},
    Field{"ticks", decode_ticks},
    Field{"torch_turn_offs", decode_turn_offs},
};
} // namespace

std::vector<std::byte> detail::encode_column(const gameplay::LevelDump& column, std::int32_t format) {
    Writer record;
    CheckpointFormat layout{format};
    if (auto ok = observe_timers(layout, column); !ok) throw std::invalid_argument(ok.error());
    if (layout.spawners && !column.valid_spawners(true, false)) throw std::invalid_argument("invalid spawner column");
    if (layout.pending_hoppers && !column.pending_hoppers_have_blocks()) throw std::invalid_argument("missing hopper block");
    if (!contracts::valid_dimension(static_cast<std::uint8_t>(column.dimension)))
        throw std::invalid_argument("invalid column dimension");
    for (const auto& e : column.entities) observe(layout, e, column.dimension);
    if ((layout.mobile_cows || layout.walking_flock || layout.pigs) &&
        ((column.dimension != contracts::DimensionId::overworld && !layout.animal_levels) || !layout.valid()))
        throw std::invalid_argument("invalid walking animal column");
    record.raw(protocol::as_bytes(column_magic));
    write_format(record, layout);
    record.u8(static_cast<std::uint8_t>(column.dimension));
    record.varint(static_cast<std::int32_t>(column_fields.size()));
    const auto field = [&](std::string_view tag, auto write) {
        Writer payload;
        write(payload, column);
        record.string(tag, 32).prefixed_bytes(payload.bytes());
    };
    field("sections", [layout](Writer& w, const gameplay::LevelDump& c) {
        encode_chunks(w, c, layout, [&](std::size_t) {
            SparseSections sections;
            for (const auto& [p, raw] : c.blocks) sections[p.y >> 4][contracts::section_local_index(p)] = raw;
            return packed_sections(sections);
        });
    });
    field("block_entities", [layout](Writer& w, const gameplay::LevelDump& c) { encode_block_entities(w, c, layout); });
    field("entities", [layout](Writer& w, const gameplay::LevelDump& c) { encode_entities(w, c, layout); });
    field("ticks", [layout](Writer& w, const gameplay::LevelDump& c) { encode_ticks(w, c, layout); });
    field("torch_turn_offs", encode_turn_offs);
    return record.take();
}

std::expected<gameplay::LevelDump, std::string> detail::decode_column(std::span<const std::byte> bytes, contracts::ChunkKey key,
                                                                    std::int32_t format) {
    Reader r(bytes);
    const auto magic_bytes = r.raw(column_magic.size());
    const auto layout = read_format(r);
    const auto dimension = r.u8();
    const auto count = r.length(column_fields.size());
    if (!magic_bytes || !std::ranges::equal(*magic_bytes, protocol::as_bytes(column_magic)) || !layout.valid() ||
        layout.command_storage || layout.saved_pearls || layout.default_mode || layout.adventure || layout.avatar_travel || layout.sparse_sequences || layout.scoreboard || layout.bossbars || layout.boss_order || layout.base != format ||
        ((layout.mobile_cows || layout.walking_flock || layout.pigs) && !layout.animal_levels &&
         key.dimension != contracts::DimensionId::overworld) ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(key.dimension)) ||
        dimension != static_cast<std::uint8_t>(key.dimension) || count != column_fields.size())
        return std::unexpected("invalid column header");
    gameplay::LevelDump column;
    column.dimension = key.dimension;
    std::array<bool, column_fields.size()> seen{};
    for (std::size_t i = 0; i < *count; ++i) {
        const auto tag = r.string(32);
        const auto size = r.length(std::size_t{1} << 30);
        if (!tag || !size) return std::unexpected("invalid column field");
        const auto it = std::ranges::find(column_fields, *tag, &Field::tag);
        if (it == column_fields.end() || std::exchange(seen[static_cast<std::size_t>(it - column_fields.begin())], true))
            return std::unexpected("unknown or duplicate column field");
        const auto payload = r.raw(*size);
        if (!payload) return std::unexpected("truncated column field");
        BodyReader b{Reader(*payload), {}, format, layout.rotations, layout.animals, layout.summoned_items, layout.pending_hoppers,
                     layout.feeding, layout.item_portals, layout.cow_activity, layout.item_no_gravity, layout.item_return, layout.tick_targets,
                     false, false, layout.mobile_cows, false, layout.sheep_activity, layout.chicken_activity, layout.nether_items,
                     layout.animal_injuries, layout.column_biomes, layout.walking_injuries, false, layout.walking_flock, layout.pigs, layout.food_follow, false, layout.sheared, layout.grazing, false, layout.landing, layout.wild, layout.spawners, false, layout.player_arrows, layout.arrow_injuries, layout.arrow_fire, layout.arrow_ammo, layout.fixed_wounds, layout.animal_effects, layout.item_owners, layout.animal_fractions, layout.wool_colors, layout.snowballs, layout.snow_contact, layout.eggs, layout.chicken_data, layout.animal_levels, layout.bottles, layout.pearls, layout.saved_pearls, layout.endermites, false, layout.endermite_activity, layout.farm_variants, layout.splashes, layout.splash_effects, layout.inhabited_time, layout.player_credit, layout.creature_fire, layout.restored_hurt, layout.animal_attacker, layout.animal_profile, layout.animal_traits, layout.animal_names, layout.endermite_traits, layout.creature_air, layout.fluid_targets};
        if (!it->read(b, column) || b.r.remaining()) return std::unexpected("invalid column field " + *tag);
    }
    if (r.remaining() || column.chunks.size() != 1 || column.chunks.front().pos != key.pos)
        return std::unexpected("invalid column table");
    CheckpointFormat actual{format};
    if (auto ok = observe_timers(actual, column); !ok) return std::unexpected(ok.error());
    if (actual.spawners && !column.valid_spawners(true, false)) return std::unexpected("invalid spawner column");
    if (actual.pending_hoppers && !column.pending_hoppers_have_blocks()) return std::unexpected("missing hopper block");
    for (const auto& e : column.entities) observe(actual, e, column.dimension);
    if (auto ok = check_markers(actual, layout); !ok) return std::unexpected(ok.error());
    return column;
}

std::string sha256_hex(std::span<const std::byte> bytes) {
    std::string out;
    for (const auto b : sha256(bytes)) out += std::format("{:02x}", b);
    return out;
}

namespace {
// The body of a checkpoint whose blocks are listed in its dump.
std::vector<std::byte> dump_body(const Checkpoint& checkpoint, detail::CheckpointFormat format) {
    const auto& levels = checkpoint.state.levels;
    std::vector<std::map<contracts::ChunkPos, SparseSections>> sections(levels.size());
    for (std::size_t k = 0; k < levels.size(); ++k)
        for (const auto& [p, raw] : levels[k].blocks) sections[k][contracts::chunk_of(p)][p.y >> 4][contracts::section_local_index(p)] = raw;
    Writer body;
    encode_body(body, checkpoint, format, [&](std::size_t k, std::size_t i) {
        const auto it = sections[k].find(levels[k].chunks[i].pos);
        static const SparseSections empty;
        return packed_sections(it == sections[k].end() ? empty : it->second);
    });
    return body.take();
}

std::vector<std::byte> seal(const Checkpoint& checkpoint, detail::CheckpointFormat format,
                            const std::vector<std::byte>& body, const CheckpointOptions& options) {
    const auto compressed = protocol::deflate_bytes(body, options.compression_level);
    Writer w;
    w.raw(protocol::as_bytes(magic));
    write_format(w, format);
    w.string(checkpoint.bundle_id, 64).string(checkpoint.rules_id, 128).string(gameplay::registry::id(), 64);
    w.i64(static_cast<std::int64_t>(checkpoint.seed));
    w.i64(static_cast<std::int64_t>(checkpoint.state.time));
    w.i64(static_cast<std::int64_t>(body.size())).i64(static_cast<std::int64_t>(compressed.size()));
    w.raw(compressed);
    const auto digest = sha256(w.bytes());
    w.raw(std::as_bytes(std::span(digest)));
    return w.take();
}
} // namespace

detail::CheckpointFormat detail::checkpoint_format(std::span<const std::byte> bytes) {
    Reader r(bytes);
    const auto m = r.raw(magic.size());
    if (!m || !std::ranges::equal(*m, protocol::as_bytes(magic))) return {};
    return read_format(r);
}

namespace detail {
static std::expected<CheckpointFormat, std::string> select_format(const Checkpoint& c, SnapshotSections sections) {
    const auto base = contracts::has_player_rules(c.rules_id) ? player_format : c.state.entity_namespace ? identity_format : legacy_format;
    CheckpointFormat format{base};
    format.saved_pearls = c.state.has_saved_pearls();
    if (format.saved_pearls && c.rules_id != contracts::portal_rules)
        return std::unexpected("saved pearls require v15");
    format.default_mode = c.state.default_game_mode.has_value();
    if (format.default_mode && (c.rules_id != contracts::portal_rules || *c.state.default_game_mode > 3))
        return std::unexpected("invalid default game mode");
    format.adventure = has_adventure(c.state);
    if (format.adventure && c.rules_id != contracts::portal_rules)
        return std::unexpected("adventure requires v15");
    format.avatar_travel = has_avatar_travel(c.state);
    format.player_spawn = has_player_spawn(c.state);
    format.player_sleep = has_player_sleep(c.state);
    if (format.avatar_travel && c.rules_id != contracts::portal_rules)
        return std::unexpected("player travel requires v15");
    const auto& bars = c.state.bossbars.image();
    format.bossbars = !bars.entries.empty();
    format.boss_order = bars.order.has_value();
    if ((format.bossbars || format.boss_order) &&
        (c.rules_id != contracts::portal_rules || !gameplay::BossBars{}.restore(bars)))
        return std::unexpected("invalid or inactive global boss bars");
    format.command_storage = !c.state.command_storage.empty();
    if (format.command_storage &&
        (c.rules_id != contracts::portal_rules || !gameplay::CommandStore{}.restore(c.state.command_storage.image())))
        return std::unexpected("invalid or inactive command storage");
    format.scoreboard = !c.state.scores.empty();
    if (format.scoreboard && (c.rules_id != contracts::portal_rules || !gameplay::Scoreboard::restore(c.state.scores.image())))
        return std::unexpected("invalid or inactive global scoreboard");
    for (const auto& level : c.state.levels) {
        if (auto ok = observe_timers(format, level, &c); !ok) return std::unexpected(ok.error());
        format.sparse_sequences |= has_sparse_sequences(level);
        for (const auto& e : level.entities) {
            if (!e.matches_kind()) return std::unexpected("entity state of another kind");
            // v14 and v15 share base 55. Reject an inactive air clock
            // before planning either a snapshot or a column generation.
            if (e.air != gameplay::damage::max_air && (c.rules_id != contracts::portal_rules ||
                (!gameplay::animal_species(e.kind) && e.kind != gameplay::EntityKind::endermite)))
                return std::unexpected("invalid or inactive creature air");
            if (e.kind == gameplay::EntityKind::item && !e.item().rotation.finite())
                return std::unexpected("invalid item rotation");
            observe(format, e, level.dimension);
        }
    }
    if (format.splashes || format.endermites || format.saved_pearls || format.pearls || format.bottles || format.eggs || format.snowballs || format.item_owners || format.player_arrows || format.animals || format.summoned_items || format.pending_hoppers || format.item_portals || format.item_no_gravity || format.spawners)
        if (auto ok = check_hosts(c, sections); !ok) return std::unexpected(ok.error());
    if (format.extended() && (!extension_rules(c, base) || (base >= identity_format) != c.state.entity_namespace.has_value()))
        return std::unexpected("extended checkpoint format does not match the world rules");
    return format;
}

std::expected<CheckpointFormat, std::string> saving_format(const Checkpoint& c) {
    return select_format(c, {});
}
} // namespace detail

Status detail::complete_snapshot(Checkpoint& c, CheckpointFormat format, bool* unsupported) {
    const bool sparse = std::ranges::any_of(c.state.levels, has_sparse_sequences);
    if (sparse && !format.sparse_sequences) {
        // Old writers could encode a noncanonical level that disappeared on read.
        if (unsupported) *unsupported = true;
        return std::unexpected("unmarked sparse random sequences require checkpoint format 57");
    }
    if (format.sparse_sequences && !sparse) return std::unexpected("redundant sparse sequence marker");
    CheckpointFormat actual{format.base};
    actual.saved_pearls = c.state.has_saved_pearls();
    actual.default_mode = c.state.default_game_mode.has_value();
    actual.adventure = has_adventure(c.state);
    actual.avatar_travel = has_avatar_travel(c.state);
    actual.player_spawn = has_player_spawn(c.state);
    actual.player_sleep = has_player_sleep(c.state);
    actual.scoreboard = !c.state.scores.empty();
    actual.command_storage = !c.state.command_storage.empty();
    actual.bossbars = !c.state.bossbars.image().entries.empty();
    actual.boss_order = c.state.bossbars.image().order.has_value();
    for (const auto& level : c.state.levels) {
        if (auto ok = observe_timers(actual, level, &c); !ok) {
            if (unsupported && (actual.fluid_targets || actual.tick_targets || actual.column_biomes || actual.inhabited_time)) *unsupported = true;
            return ok;
        }
        for (const auto& e : level.entities) observe(actual, e, level.dimension);
    }
    if (unsupported && ((actual.pending_hoppers && !format.pending_hoppers) || (actual.feeding && !format.feeding) ||
                        actual.item_portals != format.item_portals || actual.cow_activity != format.cow_activity ||
                        actual.item_no_gravity != format.item_no_gravity || actual.item_return != format.item_return ||
                        actual.fluid_targets != format.fluid_targets || actual.tick_targets != format.tick_targets || actual.scoreboard != format.scoreboard ||
                        actual.creature_air != format.creature_air ||
                        actual.endermite_traits != format.endermite_traits ||
                        actual.animal_traits != format.animal_traits || actual.animal_names != format.animal_names ||
                        actual.animal_profile != format.animal_profile ||
                        actual.animal_attacker != format.animal_attacker ||
                        actual.restored_hurt != format.restored_hurt ||
                        actual.creature_fire != format.creature_fire ||
                        actual.player_credit != format.player_credit ||
                        actual.inhabited_time != format.inhabited_time ||
                        actual.splash_effects != format.splash_effects ||
                        actual.splashes != format.splashes ||
                        actual.farm_variants != format.farm_variants ||
                        actual.endermite_activity != format.endermite_activity ||
                        actual.command_storage != format.command_storage ||
                        actual.bossbars != format.bossbars || actual.mobile_cows != format.mobile_cows ||
                        actual.boss_order != format.boss_order || actual.sheep_activity != format.sheep_activity ||
                        actual.chicken_activity != format.chicken_activity || actual.nether_items != format.nether_items ||
                        actual.animal_injuries != format.animal_injuries || actual.column_biomes != format.column_biomes ||
                        actual.walking_injuries != format.walking_injuries || actual.avatar_travel != format.avatar_travel ||
                        actual.walking_flock != format.walking_flock || actual.pigs != format.pigs ||
                        actual.food_follow != format.food_follow || actual.player_spawn != format.player_spawn ||
                        actual.sheared != format.sheared || actual.grazing != format.grazing ||
                        actual.player_sleep != format.player_sleep || actual.landing != format.landing || actual.wild != format.wild ||
                        actual.spawners != format.spawners || actual.adventure != format.adventure || actual.default_mode != format.default_mode ||
                        actual.player_arrows != format.player_arrows || actual.arrow_injuries != format.arrow_injuries ||
                        actual.arrow_fire != format.arrow_fire || actual.arrow_ammo != format.arrow_ammo ||
                        actual.fixed_wounds != format.fixed_wounds || actual.animal_effects != format.animal_effects ||
                        actual.item_owners != format.item_owners || actual.animal_fractions != format.animal_fractions ||
                        actual.wool_colors != format.wool_colors || actual.snowballs != format.snowballs ||
                        actual.snow_contact != format.snow_contact || actual.eggs != format.eggs ||
                        actual.chicken_data != format.chicken_data || actual.animal_levels != format.animal_levels ||
                        actual.bottles != format.bottles || actual.pearls != format.pearls ||
                        actual.saved_pearls != format.saved_pearls || actual.endermites != format.endermites))
        *unsupported = true;
    if (auto ok = check_markers(actual, format); !ok) return ok;
    if (format.splashes || format.endermites || format.saved_pearls || format.pearls || format.bottles || format.eggs || format.snowballs || format.item_owners || format.player_arrows || format.animals || format.summoned_items || format.pending_hoppers || format.item_portals || format.item_no_gravity || format.spawners)
        if (auto ok = check_hosts(c); !ok) return ok;
    gameplay::canonicalize(c.state);
    return {};
}

namespace {
detail::CheckpointFormat checked_format(const Checkpoint& c, SnapshotSections sections = {}) {
    const auto format = detail::select_format(c, sections);
    if (!format) throw std::invalid_argument(format.error());
    return *format;
}
} // namespace

std::vector<std::byte> checkpoint_body(const Checkpoint& checkpoint) {
    return dump_body(checkpoint, checked_format(checkpoint));
}

std::vector<std::byte> detail::encode_header(const Checkpoint& checkpoint, CheckpointFormat format, const CheckpointOptions& options) {
    return seal(checkpoint, format, dump_body(checkpoint, format), options);
}

std::vector<std::byte> encode_checkpoint(const Checkpoint& checkpoint, const CheckpointOptions& options) {
    return detail::encode_header(checkpoint, checked_format(checkpoint), options);
}

struct SectionCache::Entry {
    std::shared_ptr<const SectionBlocks> section; // kept alive, so its address identifies it
    std::vector<std::byte> bytes;
    std::uint64_t used{};
};
SectionCache::SectionCache() = default;
SectionCache::~SectionCache() = default;
std::size_t SectionCache::size() const noexcept { return entries_.size(); }
std::vector<std::shared_ptr<const SectionBlocks>> SectionCache::take_dropped() { return std::exchange(dropped_, {}); }

std::vector<std::byte> encode_checkpoint(const Checkpoint& checkpoint, std::span<const std::vector<ColumnSections>> levels,
                                         const contracts::VersionBundle& bundle, SectionCache* cache, const CheckpointOptions& options) {
    const auto& state = checkpoint.state;
    bool shaped = levels.size() == state.levels.size();
    for (std::size_t k = 0; shaped && k < levels.size(); ++k)
        shaped = state.levels[k].blocks.empty() && levels[k].size() == state.levels[k].chunks.size();
    if (!shaped) throw std::invalid_argument("checkpoint: sections must replace the block lists, one entry per column");
    const auto round = cache ? ++cache->round_ : 0;
    Writer body;
    const auto format = checked_format(checkpoint, levels);
    encode_body(body, checkpoint, format, [&](std::size_t level, std::size_t i) {
        std::vector<std::pair<std::int32_t, std::vector<std::byte>>> out;
        const auto& list = levels[level][i];
        const auto min_y = bundle.shape(state.levels[level].dimension).min_y;
        for (std::size_t k = 0; k < list.size(); ++k) {
            const auto& section = list[k];
            if (!section) continue;
            const auto sy = (min_y >> 4) + static_cast<std::int32_t>(k);
            const auto encode = [&] { return encode_section([&](std::size_t n) { return (*section)[n].raw(); }); };
            if (!cache) {
                if (auto bytes = encode(); !bytes.empty()) out.emplace_back(sy, std::move(bytes));
                continue;
            }
            auto [it, fresh] = cache->entries_.try_emplace(section.get());
            if (fresh) it->second = {section, encode(), 0};
            it->second.used = round;
            if (!it->second.bytes.empty()) out.emplace_back(sy, it->second.bytes);
        }
        return out;
    });
    // Sections no longer in the world leave the cache.
    if (cache)
        std::erase_if(cache->entries_, [&](auto& e) {
            if (e.second.used == round) return false;
            cache->dropped_.push_back(std::move(e.second.section));
            return true;
        });
    return seal(checkpoint, format, body.take(), options);
}


std::expected<Checkpoint, std::string> detail::decode_header(std::span<const std::byte> bytes, const CheckpointLimits& limits,
                                                               bool complete, bool* unsupported) {
    if (bytes.size() > limits.max_bytes) return std::unexpected("checkpoint too large");
    if (bytes.size() < magic.size() + 4 + 32) return std::unexpected("checkpoint truncated");
    const auto content = bytes.first(bytes.size() - 32);
    const auto digest = sha256(content);
    if (!std::equal(digest.begin(), digest.end(), reinterpret_cast<const unsigned char*>(bytes.data() + content.size())))
        return std::unexpected("checkpoint digest mismatch");
    Reader r(content);
    const auto m = r.raw(magic.size());
    if (!m || !std::equal(m->begin(), m->end(), protocol::as_bytes(magic).begin())) return std::unexpected("not a checkpoint");
    const auto format = read_format(r);
    // A sealed extension with unknown semantics must not authorize recovery
    // from an older generation that cannot represent the new state.
    if (unsupported && (format.item_portals || format.cow_activity || format.item_no_gravity || format.item_return || format.tick_targets || format.scoreboard ||
                        format.bossbars || format.mobile_cows || format.boss_order || format.command_storage ||
                        format.sheep_activity || format.chicken_activity || format.nether_items || format.animal_injuries ||
                        format.column_biomes || format.walking_injuries || format.avatar_travel || format.walking_flock || format.pigs ||
                        format.food_follow || format.player_spawn || format.sheared || format.grazing || format.player_sleep || format.landing || format.wild || format.spawners || format.adventure || format.default_mode || format.player_arrows || format.arrow_injuries || format.arrow_fire || format.arrow_ammo || format.fixed_wounds || format.animal_effects || format.item_owners || format.animal_fractions || format.wool_colors || format.snowballs || format.snow_contact || format.eggs || format.chicken_data || format.animal_levels || format.bottles || format.pearls || format.saved_pearls || format.endermites || format.farm_variants || format.splashes || format.splash_effects || format.inhabited_time || format.player_credit || format.creature_fire || format.restored_hurt || format.animal_attacker || format.animal_profile || format.animal_traits || format.animal_names || format.endermite_traits || format.creature_air || format.fluid_targets))
        *unsupported = true;
    if (!format.valid()) return std::unexpected("unsupported checkpoint version");
    Checkpoint c;
    const auto bundle = r.string(64), rules = r.string(128);
    std::string registry(version_4_registry);
    if (format.base >= 5) {
        const auto named = r.string(64);
        if (!named) return std::unexpected("checkpoint header truncated");
        registry = *named;
    }
    // Block states are stored in the registry's encoding.
    if (registry != gameplay::registry::id())
        return std::unexpected(std::format("checkpoint uses block registry {}, not {}", registry, gameplay::registry::id()));
    const auto seed = r.i64(), tick = r.i64(), raw_size = r.i64(), compressed_size = r.i64();
    if (!bundle || !rules || !seed || !tick || !raw_size || !compressed_size) return std::unexpected("checkpoint header truncated");
    if (*raw_size < 0 || static_cast<std::uint64_t>(*raw_size) > limits.max_raw_bytes || *compressed_size < 0
        || static_cast<std::uint64_t>(*compressed_size) != r.remaining())
        return std::unexpected("checkpoint sizes do not match");
    c.bundle_id = *bundle;
    c.rules_id = *rules;
    c.seed = static_cast<std::uint64_t>(*seed);
    auto body = protocol::inflate_exact(r.rest(), static_cast<std::size_t>(*raw_size));
    if (!body) return std::unexpected("checkpoint body does not inflate");
    if ((format.bossbars || format.boss_order) && c.rules_id != contracts::portal_rules)
        return std::unexpected("global boss bars require a matching rule set");
    if (format.command_storage && c.rules_id != contracts::portal_rules)
        return std::unexpected("command storage requires v15");
    if (format.scoreboard && c.rules_id != contracts::portal_rules)
        return std::unexpected("global scoreboard requires a matching rule set");
    if (format.farm_variants && (c.rules_id != contracts::portal_rules || c.bundle_id != "java-1.21.8"))
        return std::unexpected("farm animal variants require 1.21.8 and v15");
    if ((format.chicken_data || format.animal_levels) && c.rules_id != contracts::portal_rules)
        return std::unexpected("chicken variants require v15");
    if ((format.endermites || format.endermite_traits) && c.rules_id != contracts::portal_rules)
        return std::unexpected("endermites require v15");
    if (format.saved_pearls && c.rules_id != contracts::portal_rules)
        return std::unexpected("saved pearls require v15");
    if (format.pearls && c.rules_id != contracts::portal_rules)
        return std::unexpected("ender pearls require v15");
    if (format.creature_air && c.rules_id != contracts::portal_rules)
        return std::unexpected("creature air requires v15");
    if (format.animal_names && c.rules_id != contracts::portal_rules)
        return std::unexpected("animal names require v15");
    if (format.animal_traits && c.rules_id != contracts::portal_rules)
        return std::unexpected("animal traits require v15");
    if (format.animal_profile && c.rules_id != contracts::portal_rules)
        return std::unexpected("animal effect profiles require v15");
    if (format.animal_attacker && c.rules_id != contracts::portal_rules)
        return std::unexpected("animal attackers require v15");
    if (format.restored_hurt && c.rules_id != contracts::portal_rules)
        return std::unexpected("restored hurt clock requires v15");
    if (format.creature_fire && c.rules_id != contracts::portal_rules)
        return std::unexpected("creature fire requires v15");
    if (format.player_credit && c.rules_id != contracts::portal_rules)
        return std::unexpected("player credit requires v15");
    if (format.inhabited_time && c.rules_id != contracts::portal_rules)
        return std::unexpected("inhabited time requires v15");
    if (format.splash_effects && c.rules_id != contracts::portal_rules)
        return std::unexpected("splash effects require v15");
    if (format.splashes && c.rules_id != contracts::portal_rules)
        return std::unexpected("splash potions require v15");
    if (format.bottles && c.rules_id != contracts::portal_rules)
        return std::unexpected("experience bottles require v15");
    if (format.eggs && c.rules_id != contracts::portal_rules)
        return std::unexpected("player eggs require v15");
    if (format.snow_contact && c.rules_id != contracts::portal_rules)
        return std::unexpected("snowball impacts require v15");
    if (format.snowballs && c.rules_id != contracts::portal_rules)
        return std::unexpected("player snowballs require v15");
    if (format.wool_colors && c.rules_id != contracts::portal_rules)
        return std::unexpected("sheep color requires v15");
    if (format.animal_fractions && c.rules_id != contracts::portal_rules)
        return std::unexpected("fractional animal health requires v15");
    if (format.item_owners && c.rules_id != contracts::portal_rules)
        return std::unexpected("item recipient requires v15");
    if (format.animal_effects && c.rules_id != contracts::portal_rules)
        return std::unexpected("animal effects require v15");
    if (format.fixed_wounds && c.rules_id != contracts::portal_rules)
        return std::unexpected("fixed animal arrow wounds require v15");
    if (format.arrow_ammo && c.rules_id != contracts::portal_rules)
        return std::unexpected("carried ammunition requires v15 player arrows");
    if (format.arrow_fire && c.rules_id != contracts::portal_rules)
        return std::unexpected("arrow fire requires v15");
    if (format.arrow_injuries && c.rules_id != contracts::portal_rules)
        return std::unexpected("arrow injuries require v15");
    if (format.player_arrows && c.rules_id != contracts::portal_rules)
        return std::unexpected("player arrows require v15");
    if (format.default_mode && c.rules_id != contracts::portal_rules)
        return std::unexpected("default game mode requires v15");
    if (format.adventure && c.rules_id != contracts::portal_rules)
        return std::unexpected("adventure requires v15");
    if (format.spawners && c.rules_id != contracts::portal_rules)
        return std::unexpected("configured spawners require v15");
    if ((format.tick_targets || format.fluid_targets) && c.rules_id != contracts::portal_rules)
        return std::unexpected("registry tick targets require a matching rule set");
    if (format.column_biomes && c.rules_id != contracts::portal_rules)
        return std::unexpected("saved biomes require matching rules");
    if (format.avatar_travel && c.rules_id != contracts::portal_rules)
        return std::unexpected("player travel requires v15");
    if (format.grazing && c.rules_id != contracts::portal_rules)
        return std::unexpected("a grazing sheep requires v15");
    if (format.sheared && c.rules_id != contracts::portal_rules)
        return std::unexpected("a sheared sheep requires v15");
    if ((format.animal_injuries || format.walking_injuries || format.walking_flock || format.pigs) && c.rules_id != contracts::portal_rules)
        return std::unexpected("animal injury requires a matching rule set");
    if (format.nether_items && c.rules_id != contracts::portal_rules)
        return std::unexpected("Nether item requires a matching rule set");
    if (format.item_return && c.rules_id != contracts::portal_rules)
        return std::unexpected("item return requires a matching rule set");
    if (format.item_no_gravity && c.rules_id != contracts::portal_rules)
        return std::unexpected("item gravity requires a matching rule set");
    if ((format.cow_activity || format.sheep_activity || format.chicken_activity) && c.rules_id != contracts::portal_rules)
        return std::unexpected("breeding activity requires a matching rule set");
    if (format.extended() && !extension_rules(c, format.base))
        return std::unexpected("extended checkpoint format does not match the world rules");
    BodyReader b{Reader(*body), {}, format.base, format.rotations, format.animals, format.summoned_items, format.pending_hoppers,
                 format.feeding, format.item_portals, format.cow_activity, format.item_no_gravity, format.item_return, format.tick_targets, format.scoreboard,
                 format.bossbars, format.mobile_cows, format.boss_order, format.sheep_activity, format.chicken_activity, format.nether_items,
                 format.animal_injuries, format.column_biomes, format.walking_injuries, format.avatar_travel, format.walking_flock, format.pigs, format.food_follow, format.player_spawn, format.sheared, format.grazing, format.player_sleep, format.landing, format.wild, format.spawners, format.default_mode, format.player_arrows, format.arrow_injuries, format.arrow_fire, format.arrow_ammo, format.fixed_wounds, format.animal_effects, format.item_owners, format.animal_fractions, format.wool_colors, format.snowballs, format.snow_contact, format.eggs, format.chicken_data, format.animal_levels, format.bottles, format.pearls, format.saved_pearls, format.endermites, format.command_storage, format.endermite_activity, format.farm_variants, format.splashes, format.splash_effects, format.inhabited_time, format.player_credit, format.creature_fire, format.restored_hurt, format.animal_attacker, format.animal_profile, format.animal_traits, format.animal_names, format.endermite_traits, format.creature_air, format.fluid_targets};
    if (!decode_body(b, c)) return std::unexpected("checkpoint body: " + b.error);
    if (complete)
        if (auto ok = complete_snapshot(c, format, unsupported); !ok) return std::unexpected(ok.error());
    if (!gameplay::valid_avatars(c.state, format.base == detail::player_format, format.avatar_travel, format.adventure)) return std::unexpected("invalid checkpoint players");
    if (format.base < 13) // no level random saved: each level's starts as in a new world
        for (auto& l : c.state.levels) l.random = gameplay::initial_level_random(c.seed, l.dimension, {}).state();
    if (c.state.time != static_cast<std::uint64_t>(*tick)) return std::unexpected("checkpoint tick mismatch");
    if (limits.expected_entity_namespace && limits.expected_entity_namespace != c.state.entity_namespace)
        return std::unexpected("checkpoint entity namespace mismatch");
    if (c.state.entity_namespace) {
        if (const auto ids = entity::restore_occupied_uuids(c.state); !ids) return std::unexpected(ids.error());
    }
    if (unsupported && (format.item_portals || format.cow_activity || format.item_no_gravity || format.tick_targets || format.scoreboard ||
                        format.bossbars || format.mobile_cows || format.boss_order || format.command_storage ||
                        format.sheep_activity || format.chicken_activity || format.nether_items || format.animal_injuries ||
                        format.column_biomes || format.walking_injuries || format.avatar_travel || format.walking_flock || format.pigs ||
                        format.food_follow || format.player_spawn || format.sheared || format.grazing || format.player_sleep || format.landing || format.wild || format.spawners || format.adventure || format.default_mode || format.player_arrows || format.arrow_injuries || format.arrow_fire || format.arrow_ammo || format.fixed_wounds || format.animal_effects || format.item_owners || format.animal_fractions || format.wool_colors || format.snowballs || format.snow_contact || format.eggs || format.chicken_data || format.animal_levels || format.bottles || format.pearls || format.saved_pearls || format.endermites || format.farm_variants || format.splashes || format.splash_effects || format.inhabited_time || format.player_credit || format.creature_fire || format.restored_hurt || format.animal_attacker || format.animal_profile || format.animal_traits || format.animal_names || format.endermite_traits || format.creature_air || format.fluid_targets)) *unsupported = false;
    return c;
}

std::expected<Checkpoint, std::string> decode_checkpoint(std::span<const std::byte> bytes, const CheckpointLimits& limits) {
    return detail::decode_header(bytes, limits, true);
}

std::expected<Checkpoint, std::string> upgrade_format_53(
    std::span<const std::byte> tail_file, std::string_view expected_tail_sha256, const entity::LegacySource& source,
    const std::optional<entity::CommittedTail>& tail, entity::Uuid world_namespace,
    std::span<const contracts::PlayerKey> reserved_players, const CheckpointLimits& limits) {
    if (tail_file.size() > limits.max_bytes) return std::unexpected("checkpoint too large");
    if (detail::checkpoint_format(tail_file).wire() != detail::legacy_format) return std::unexpected("expected format 53");
    if (sha256_hex(tail_file) != expected_tail_sha256) return std::unexpected("tail checkpoint SHA-256 mismatch");
    auto c = decode_checkpoint(tail_file, limits);
    if (!c) return c;
    if (c->bundle_id != source.bundle_id || c->rules_id != source.rules_id)
        return std::unexpected("tail checkpoint from other bundle or rules");
    const auto plan = entity::plan_format_53(c->state, source, tail, world_namespace, reserved_players);
    if (!plan) return std::unexpected(plan.error());

    // The plan covers every entity in this exact decoded snapshot once.
    c->state.entity_namespace = plan->world_namespace;
    for (auto& level : c->state.levels)
        for (auto& e : level.entities) {
            const auto entry = std::ranges::lower_bound(plan->identities, e.id, {}, &entity::Identity::id);
            if (entry == plan->identities.end() || entry->id != e.id) return std::unexpected("incomplete identity plan");
            e.uuid = entry->uuid;
        }
    return c;
}

} // namespace circuit::storage
