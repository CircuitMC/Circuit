// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/entity_host.hpp>
#include <circuit/gameplay/editor_cell.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/contracts/equipment_record.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/gameplay/campfire.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/gameplay/jukebox.hpp>
#include "checkpoint_format.hpp"
#include "species_markers.hpp"
#include "structure_records.hpp"
#include <circuit/protocol/statistics.hpp>
#include "command_storage.hpp"
#include "columns.hpp"
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <circuit/storage/entity_components.hpp>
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

bool extended_loot_host(gameplay::BlockType kind) {
    using enum gameplay::BlockType;
    return kind == hopper || kind == dispenser || kind == shulker_box || kind == other;
}

void write_program(Writer& w, const contracts::CommandMemory& cmd) {
    w.string(cmd.command, cmd.max_command).i32(cmd.success).i64(cmd.last);
    w.prefixed_bytes(cmd.name.bytes()).prefixed_bytes(cmd.output.bytes());
    w.boolean(cmd.track).boolean(cmd.remember).boolean(cmd.automatic).boolean(cmd.powered).boolean(cmd.condition);
}

void stack(Writer& w, const contracts::ItemStack& s) {
    w.u16(s.item).u8(s.count).u16(s.damage);
    std::vector<std::byte> patch;
    contracts::write_patch(patch, s.components);
    w.raw(patch);
}

constexpr std::uint64_t equipment_marker(contracts::SpawnerMob mob) noexcept {
    using enum contracts::SpawnerMob;
    if (mob < horse || mob > creaking) return 0;
    return 1ULL << (std::to_underlying(mob) - std::to_underlying(horse));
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
        if (format.structures) {
            if (ch.structures) structure_records::write(w, ch.structures, l.dimension, ch.pos);
            else w.u16(0);
        } else if (ch.structures) throw std::invalid_argument("unmarked structure index");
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
        if (!be.valid_loot() || (be.loot && !format.deferred_loot) ||
            (be.loot && extended_loot_host(be.kind) && !format.small_loot) ||
            (be.loot.table == gameplay::DeferredLoot::Table::named && !format.named_loot))
            throw std::invalid_argument("invalid or unmarked deferred loot");
        if (be.heart && (!format.pale_hearts || !be.valid_heart()))
            throw std::invalid_argument("invalid or unmarked heart");
        if (be.hive && (!format.bee_hives || !be.valid_hive() ||
                        (be.hive->has_extra() && !format.hive_residents)))
            throw std::invalid_argument("invalid or unmarked hive");
        if (be.treasure && (!format.excavations || !be.valid_treasure()))
            throw std::invalid_argument("invalid or unmarked excavation");
        if (be.trial && (!(be.trial.vault() ? format.vaults : format.trials) || !be.valid_trial()))
            throw std::invalid_argument("invalid or unmarked trial cell");
        if (be.conduit && (!format.conduits || !be.valid_conduit()))
            throw std::invalid_argument("invalid or unmarked conduit");
        if (be.editor && (!format.editors || !be.valid_editor()))
            throw std::invalid_argument("invalid or unmarked structure or jigsaw block");
        if (be.program && (!format.programs || !be.valid_program()))
            throw std::invalid_argument("invalid or unmarked command block");
        if (be.gateway && (!format.gateways || !be.valid_gateway()))
            throw std::invalid_argument("invalid or unmarked gateway");
        if (be.catalyst && (!format.catalysts || !be.valid_catalyst()))
            throw std::invalid_argument("invalid or unmarked catalyst");
        if (be.shrieker && (!format.shriekers || !be.valid_shrieker()))
            throw std::invalid_argument("invalid or unmarked shrieker");
        if (be.sensor && (!format.sensors || !be.valid_sensor()))
            throw std::invalid_argument("invalid or unmarked sensor");
        if (be.sign && (!format.signs || !be.valid_sign()))
            throw std::invalid_argument("invalid or unmarked sign");
        if (be.campfire && (!format.campfires || !be.valid_campfire()))
            throw std::invalid_argument("invalid or unmarked campfire");
        if (be.pot_sherds && (!format.decorated_pots || !be.valid_pot()))
            throw std::invalid_argument("invalid or unmarked decorated pot");
        if (be.jukebox_ticks && (!format.jukeboxes || !be.valid_jukebox()))
            throw std::invalid_argument("invalid or unmarked jukebox");
        if (be.spawner && !format.spawners) throw std::invalid_argument("unmarked configured spawner");
        if (be.plan && (!format.spawner_plans || !be.valid_spawner())) throw std::invalid_argument("invalid or unmarked spawner candidates");
        if (be.spawner && be.spawner->extended() && !format.mob_spawners)
            throw std::invalid_argument("unmarked mob spawner");
        if (be.spawner && be.spawner->spider() && !format.spiders)
            throw std::invalid_argument("unmarked spider spawner");
        if (be.spawner && be.spawner->mob == contracts::SpawnerMob::silverfish && !format.silverfish)
            throw std::invalid_argument("unmarked silverfish spawner");
        if (be.spawner && be.spawner->mob == contracts::SpawnerMob::iron_golem && !format.iron_golems)
            throw std::invalid_argument("unmarked iron golem spawner");
        if (be.spawner && be.spawner->slime() && !format.slimes)
            throw std::invalid_argument("unmarked slime spawner");
        if (be.spawner && be.spawner->undead_variant() && !format.husks_and_wither_skeletons)
            throw std::invalid_argument("unmarked undead variant spawner");
        if (be.spawner && be.spawner->mob == contracts::SpawnerMob::enderman && !format.endermen)
            throw std::invalid_argument("unmarked enderman spawner");
        if (be.spawner && ((be.spawner->mob == contracts::SpawnerMob::blaze && !format.blazes) ||
                           (be.spawner->mob == contracts::SpawnerMob::ghast && !format.ghasts) ||
                           (be.spawner->mob == contracts::SpawnerMob::witch && !format.witches) ||
                           (be.spawner->mob == contracts::SpawnerMob::cat && !format.cats) ||
                           (equipment_marker(be.spawner->mob) & ~format.equipment) ||
                           (be.spawner->mob == contracts::SpawnerMob::breeze && !format.breezes) ||
                           (be.spawner->mob == contracts::SpawnerMob::villager && !format.villagers) ||
                           (be.spawner->mob == contracts::SpawnerMob::zombie_villager && !format.infected)))
            throw std::invalid_argument("unmarked creature spawner");
        w.u8(static_cast<std::uint8_t>(be.kind)).varlong(static_cast<std::int64_t>(be.order)).varint(static_cast<std::int32_t>(be.slots.size()));
        for (const auto& st : be.slots) stack(w, st);
        if (format.pending_hoppers && be.kind == gameplay::BlockType::hopper) w.i16(be.cooldown);
        else w.u8(static_cast<std::uint8_t>(be.cooldown));
        if (format.wide_outputs && be.kind == gameplay::BlockType::comparator) w.i32(be.signal);
        else w.u8(static_cast<std::uint8_t>(be.signal));
        w.i32(static_cast<std::int32_t>(be.moving)).u8(be.progress).u8(be.motion);
        w.varlong(static_cast<std::int64_t>(be.ticked));
        std::vector<std::byte> patch;
        contracts::write_patch(patch, be.components);
        w.raw(patch).prefixed_bytes(be.saved.bytes());
        w.i32(be.lit_time).i32(be.lit_total).i32(be.cook_time).i32(be.cook_total);
        w.u16(be.disabled).i32(be.crafting_ticks);
        // Data packs name recipes and random sequences, in nested folders
        // with names of any length that a packet can carry.
        w.varint(static_cast<std::int32_t>(be.recipes_used.size()));
        for (const auto& [id, count] : be.recipes_used) w.string(id, protocol::max_string_units).varint(count);
        w.varint(static_cast<std::int32_t>(be.viewers.size()));
        for (const auto& v : be.viewers) w.i64(static_cast<std::int64_t>(v.hi)).i64(static_cast<std::int64_t>(v.lo));
        w.u8(be.levels).u8(be.primary).u8(be.secondary).u8(be.beam ? 1 : 0);
        if (format.spawners && be.kind == gameplay::BlockType::other) {
            if (be.spawner) {
                const auto& cage = *be.spawner;
                w.u8(cage.code()).i16(cage.delay).i16(cage.min_delay).i16(cage.max_delay)
                    .i16(cage.count).i16(cage.nearby).i16(cage.activation_range).i16(cage.spawn_range);
                if (format.spawner_plans) {
                    w.boolean(bool(be.plan));
                    if (be.plan) w.prefixed_bytes(contracts::cage_plan::encode(be.plan));
                }
            } else w.u8(0);
        }
        if ((format.deferred_loot && be.kind == gameplay::BlockType::chest) ||
            (format.named_loot && be.kind == gameplay::BlockType::barrel) ||
            (format.small_loot && extended_loot_host(be.kind))) {
            w.u8(static_cast<std::uint8_t>(be.loot.table));
            if (be.loot) w.i64(be.loot.seed);
            if (be.loot.table == gameplay::DeferredLoot::Table::named)
                w.string(be.loot.key, contracts::max_storage_id_bytes);
        }
        if (format.jukeboxes && be.kind == gameplay::BlockType::other) {
            w.u8(be.jukebox_ticks.has_value());
            if (be.jukebox_ticks) w.i64(*be.jukebox_ticks);
        }
        if (be.kind == gameplay::BlockType::other) {
            if (format.pale_hearts) {
                w.boolean(bool(be.heart));
                if (be.heart) {
                    const auto& h = *be.heart;
                    w.i64(std::bit_cast<std::int64_t>(h.high)).i64(std::bit_cast<std::int64_t>(h.low))
                     .u16(h.absent).u8(h.pulse).u8(h.check).u8(h.power);
                }
            }
            if (format.bee_hives) {
                w.boolean(bool(be.hive));
                if (be.hive) w.prefixed_bytes(contracts::apiary::encode(be.hive));
            }
            if (format.excavations) {
                w.boolean(bool(be.treasure));
                if (be.treasure) {
                    const auto& e = *be.treasure;
                    stack(w, e.item);
                    w.string(e.table, contracts::max_storage_id_bytes).i64(e.seed).u8(e.strokes);
                    if (e.strokes)
                        w.u8(std::to_underlying(*e.face)).i64(std::bit_cast<std::int64_t>(e.ready))
                            .i64(std::bit_cast<std::int64_t>(e.decay));
                }
            }
            if (format.vaults) {
                w.boolean(bool(be.trial.vault()));
                if (be.trial.vault()) w.prefixed_bytes(contracts::trial::encode(be.trial));
            }
            if (format.trials) {
                w.boolean(bool(be.trial.spawner()));
                if (be.trial.spawner()) w.prefixed_bytes(contracts::trial::encode(be.trial));
            }
        }
        if (format.conduits && be.kind == gameplay::BlockType::other) {
            w.boolean(bool(be.conduit));
            if (be.conduit) {
                const auto& core = *be.conduit;
                w.boolean(core.active).varlong(std::bit_cast<std::int64_t>(core.short_after));
                w.boolean(core.target.has_value());
                if (core.target)
                    w.i64(std::bit_cast<std::int64_t>(core.target->high)).i64(std::bit_cast<std::int64_t>(core.target->low));
            }
        }
        if (format.editors && be.kind == gameplay::BlockType::other) {
            w.boolean(bool(be.editor));
            if (be.editor) w.prefixed_bytes(contracts::editor::encode(be.editor));
        }
        if (format.programs && be.kind == gameplay::BlockType::other) {
            w.boolean(bool(be.program));
            if (be.program) write_program(w, *be.program);
        }
        if (format.gateways && be.kind == gameplay::BlockType::other) {
            w.boolean(be.gateway.has_value());
            if (be.gateway) {
                const auto& g = *be.gateway;
                w.i64(g.age).u8(g.cooldown).boolean(g.exit.has_value());
                if (g.exit) {
                    pos(w, *g.exit);
                    w.boolean(g.exact);
                }
            }
        }
        if (format.catalysts && be.kind == gameplay::BlockType::other) {
            w.u8(be.catalyst ? static_cast<std::uint8_t>(be.catalyst->size()) : 0xff);
            if (be.catalyst) for (const auto& cursor : *be.catalyst) {
                pos(w, cursor.pos);
                w.u16(cursor.charge).u16(cursor.update_delay).u16(cursor.decay_delay)
                    .u8(cursor.faces.value_or(0xff));
            }
        }
        if (format.shriekers && be.kind == gameplay::BlockType::other) {
            w.boolean(bool(be.shrieker));
            if (be.shrieker) {
                w.u8(be.shrieker->warning).boolean(be.shrieker->pending.has_value());
                if (const auto& p = be.shrieker->pending) {
                    const auto& sig = p->signal;
                    w.f64(sig.origin.x).f64(sig.origin.y).f64(sig.origin.z)
                        .uuid({sig.source.high, sig.source.low}).f32(p->distance)
                        .i64(std::bit_cast<std::int64_t>(p->tick)).u8(p->delay);
                }
            }
        }
        if (format.sensors && be.kind == gameplay::BlockType::other) {
            w.u8(be.sensor ? (be.sensor->calibrated ? 2 : 1) : 0);
            if (be.sensor) {
                w.u8(be.sensor->last).boolean(be.sensor->pending.has_value());
                if (const auto& p = be.sensor->pending) {
                    const auto& sig = p->signal;
                    w.u8(std::to_underlying(sig.event)).f64(sig.origin.x).f64(sig.origin.y).f64(sig.origin.z)
                        .uuid({sig.source.high, sig.source.low}).uuid({sig.projectile_owner.high, sig.projectile_owner.low})
                        .f32(p->distance).i64(std::bit_cast<std::int64_t>(p->tick)).u8(p->delay);
                }
            }
        }
        if (format.signs && be.kind == gameplay::BlockType::other) {
            w.u8(be.sign ? (be.sign->hanging ? 2 : 1) : 0);
            if (be.sign) {
                w.u8(be.sign->waxed).i64(std::bit_cast<std::int64_t>(be.sign->editor.hi))
                    .i64(std::bit_cast<std::int64_t>(be.sign->editor.lo));
                for (const auto* side : {&be.sign->front, &be.sign->back}) {
                    w.u8(side->color).u8(side->glowing);
                    for (const auto& line : side->lines) w.string(line, 1152);
                }
            }
        }
        if (format.campfires && be.kind == gameplay::BlockType::other) {
            w.u8(be.campfire.has_value());
            if (be.campfire) {
                for (auto t : be.campfire->progress) w.i32(t);
                for (auto t : be.campfire->total) w.i32(t);
            }
        }
        if (format.decorated_pots && be.kind == gameplay::BlockType::other) {
            w.u8(be.pot_sherds.has_value());
            if (be.pot_sherds)
                for (auto item : *be.pot_sherds) w.i16(std::bit_cast<std::int16_t>(item));
        }
    }
}

detail::CheckpointFormat read_format(Reader& r) {
    auto base = r.i32().value_or(0);
    const bool difficulty_lock = base == detail::difficulty_lock_format;
    if (difficulty_lock) base = r.i32().value_or(0);
    const bool host_rules = base == detail::host_rules_format;
    if (host_rules) base = r.i32().value_or(0);
    const bool editors = base == detail::editors_format;
    if (editors) base = r.i32().value_or(0);
    const bool section_places = base == detail::section_places_format;
    if (section_places) base = r.i32().value_or(0);
    const bool tnt_lighters = base == detail::tnt_lighters_format;
    if (tnt_lighters) base = r.i32().value_or(0);
    const bool rider_lists = base == detail::rider_lists_format;
    if (rider_lists) base = r.i32().value_or(0);
    const bool entity_extras = base == detail::entity_extras_format;
    if (entity_extras) base = r.i32().value_or(0);
    const bool hive_residents = base == detail::hive_residents_format;
    if (hive_residents) base = r.i32().value_or(0);
    const bool creature_attributes = base == detail::creature_attributes_format;
    if (creature_attributes) base = r.i32().value_or(0);
    const bool player_attributes = base == detail::player_attributes_format;
    if (player_attributes) base = r.i32().value_or(0);
    const bool open_doors = base == detail::open_doors_format;
    if (open_doors) base = r.i32().value_or(0);
    const bool egg_visits = base == detail::egg_visits_format;
    if (egg_visits) base = r.i32().value_or(0);
    const bool farm_leisure = base == detail::farm_leisure_format;
    if (farm_leisure) base = r.i32().value_or(0);
    const bool voices = base == detail::voices_format;
    if (voices) base = r.i32().value_or(0);
    const bool creature_targets = base == detail::creature_targets_format;
    if (creature_targets) base = r.i32().value_or(0);
    const bool raider_pauses = base == detail::raider_pauses_format;
    if (raider_pauses) base = r.i32().value_or(0);
    const bool client_loading = base == detail::client_loading_format;
    if (client_loading) base = r.i32().value_or(0);
    const bool darkness = base == detail::darkness_format;
    if (darkness) base = r.i32().value_or(0);
    const bool sieges = base == detail::sieges_format;
    if (sieges) base = r.i32().value_or(0);
    const bool portal_kinds = base == detail::portal_kinds_format;
    if (portal_kinds) base = r.i32().value_or(0);
    const bool spawner_plans = base == detail::spawner_plans_format;
    if (spawner_plans) base = r.i32().value_or(0);
    const bool world_border = base == detail::world_border_format;
    if (world_border) base = r.i32().value_or(0);
    const bool command_tags = base == detail::command_tags_format;
    if (command_tags) base = r.i32().value_or(0);
    const bool scheduled_functions = base == detail::scheduled_functions_format;
    if (scheduled_functions) base = r.i32().value_or(0);
    const bool locator = base == detail::locator_format;
    if (locator) base = r.i32().value_or(0);
    const bool walk_effects = base == detail::walk_effects_format;
    if (walk_effects) base = r.i32().value_or(0);
    const bool map_pins = base == detail::map_pins_format;
    if (map_pins) base = r.i32().value_or(0);
    const bool rail_seats = base == detail::rail_seats_format;
    if (rail_seats) base = r.i32().value_or(0);
    const bool cart_pitch = base == detail::cart_pitch_format;
    if (cart_pitch) base = r.i32().value_or(0);
    const bool cart_loot = base == detail::cart_loot_format;
    if (cart_loot) base = r.i32().value_or(0);
    const bool seeker_eyes = base == detail::seeker_eyes_format;
    if (seeker_eyes) base = r.i32().value_or(0);
    const bool pale_hearts = base == detail::pale_hearts_format;
    if (pale_hearts) base = r.i32().value_or(0);
    const bool exhibitions = base == detail::exhibitions_format;
    if (exhibitions) base = r.i32().value_or(0);
    const bool wall_objects = base == detail::wall_objects_format;
    if (wall_objects) base = r.i32().value_or(0);
    const bool trader_timer = base == detail::trader_timer_format;
    if (trader_timer) base = r.i32().value_or(0);
    const bool bee_hives = base == detail::bee_hives_format;
    if (bee_hives) base = r.i32().value_or(0);
    const bool shoulder_birds = base == detail::shoulder_birds_format;
    if (shoulder_birds) base = r.i32().value_or(0);
    const bool insomnia_timer = base == detail::insomnia_timer_format;
    if (insomnia_timer) base = r.i32().value_or(0);
    const bool golem_throws = base == detail::golem_throws_format;
    if (golem_throws) base = r.i32().value_or(0);
    const bool guided = base == detail::guided_format;
    if (guided) base = r.i32().value_or(0);
    const bool hero_prices = base == detail::hero_prices_format;
    if (hero_prices) base = r.i32().value_or(0);
    const bool invasions = base == detail::invasions_format;
    if (invasions) base = r.i32().value_or(0);
    const bool patrol_timer = base == detail::patrol_timer_format;
    if (patrol_timer) base = r.i32().value_or(0);
    const bool fangs = base == detail::fangs_format;
    if (fangs) base = r.i32().value_or(0);
    const bool pig_rides = base == detail::pig_rides_format;
    if (pig_rides) base = r.i32().value_or(0);
    const bool tagged_piglins = base == detail::tagged_piglins_format;
    if (tagged_piglins) base = r.i32().value_or(0);
    std::uint64_t equipment{};
    for (auto i = detail::equipment_formats.size(); i-- > 0;) {
        if (base != detail::equipment_formats[i]) continue;
        equipment |= 1ULL << i;
        base = r.i32().value_or(0);
    }
    const bool merchants = base == detail::merchants_format;
    if (merchants) base = r.i32().value_or(0);
    const bool root_boats = base == detail::root_boats_format;
    if (root_boats) base = r.i32().value_or(0);
    const bool boat_rides = base == detail::boat_rides_format;
    if (boat_rides) base = r.i32().value_or(0);
    const bool boat_hulls = base == detail::boat_hulls_format;
    if (boat_hulls) base = r.i32().value_or(0);
    const bool world_spawn = base == detail::world_spawn_format;
    if (world_spawn) base = r.i32().value_or(0);
    const bool lingering_clouds = base == detail::lingering_clouds_format;
    if (lingering_clouds) base = r.i32().value_or(0);
    const bool lingering_bottles = base == detail::lingering_bottles_format;
    if (lingering_bottles) base = r.i32().value_or(0);
    const bool forced_modes = base == detail::forced_modes_format;
    if (forced_modes) base = r.i32().value_or(0);
    const bool small_loot = base == detail::small_loot_format;
    if (small_loot) base = r.i32().value_or(0);
    const bool wide_outputs = base == detail::wide_outputs_format;
    if (wide_outputs) base = r.i32().value_or(0);
    const bool command_carts = base == detail::command_carts_format;
    if (command_carts) base = r.i32().value_or(0);
    const bool excavations = base == detail::excavations_format;
    if (excavations) base = r.i32().value_or(0);
    const bool leashes = base == detail::leashes_format;
    if (leashes) base = r.i32().value_or(0);
    const bool undead_archive = base == detail::undead_archive_format;
    if (undead_archive) base = r.i32().value_or(0);
    const bool visual_bolt = base == detail::visual_bolt_format;
    if (visual_bolt) base = r.i32().value_or(0);
    const bool llama_spit = base == detail::llama_spit_format;
    if (llama_spit) base = r.i32().value_or(0);
    const bool wind_charges = base == detail::wind_charges_format;
    if (wind_charges) base = r.i32().value_or(0);
    const bool breezes = base == detail::breezes_format;
    if (breezes) base = r.i32().value_or(0);
    const bool ominous_items = base == detail::ominous_items_format;
    if (ominous_items) base = r.i32().value_or(0);
    const bool infected = base == detail::infected_format;
    if (infected) base = r.i32().value_or(0);
    const bool villagers = base == detail::villagers_format;
    if (villagers) base = r.i32().value_or(0);
    const bool mob_splashes = base == detail::mob_splashes_format;
    if (mob_splashes) base = r.i32().value_or(0);
    const bool cats = base == detail::cats_format;
    if (cats) base = r.i32().value_or(0);
    const bool witches = base == detail::witches_format;
    if (witches) base = r.i32().value_or(0);
    const bool command_names = base == detail::command_names_format;
    if (command_names) base = r.i32().value_or(0);
    const bool vaults = base == detail::vaults_format;
    if (vaults) base = r.i32().value_or(0);
    const bool trials = base == detail::trials_format;
    if (trials) base = r.i32().value_or(0);
    const bool conduits = base == detail::conduits_format;
    if (conduits) base = r.i32().value_or(0);
    const bool programs = base == detail::programs_format;
    if (programs) base = r.i32().value_or(0);
    const bool cart_devices = base == detail::cart_devices_format;
    if (cart_devices) base = r.i32().value_or(0);
    const bool ghasts = base == detail::ghasts_format;
    if (ghasts) base = r.i32().value_or(0);
    const bool blazes = base == detail::blazes_format;
    if (blazes) base = r.i32().value_or(0);
    const bool fireballs = base == detail::fireballs_format;
    if (fireballs) base = r.i32().value_or(0);
    const bool transit = base == detail::transit_format;
    if (transit) base = r.i32().value_or(0);
    const bool gateways = base == detail::gateways_format;
    if (gateways) base = r.i32().value_or(0);
    const bool dragons = base == detail::dragons_format;
    if (dragons) base = r.i32().value_or(0);
    const bool end_fight = base == detail::end_fight_format;
    if (end_fight) base = r.i32().value_or(0);
    const bool catalysts = base == detail::catalysts_format;
    if (catalysts) base = r.i32().value_or(0);
    const bool minecarts = base == detail::minecarts_format;
    if (minecarts) base = r.i32().value_or(0);
    const bool wardens = base == detail::wardens_format;
    if (wardens) base = r.i32().value_or(0);
    const bool shriekers = base == detail::shriekers_format;
    if (shriekers) base = r.i32().value_or(0);
    const bool end_crystals = base == detail::end_crystals_format;
    if (end_crystals) base = r.i32().value_or(0);
    const bool endermen = base == detail::endermen_format;
    if (endermen) base = r.i32().value_or(0);
    const bool sensors = base == detail::sensors_format;
    if (sensors) base = r.i32().value_or(0);
    const bool structures = base == detail::structures_format;
    if (structures) base = r.i32().value_or(0);
    const bool signs = base == detail::signs_format;
    if (signs) base = r.i32().value_or(0);
    const bool husks_and_wither_skeletons = base == detail::husks_and_wither_skeletons_format;
    if (husks_and_wither_skeletons) base = r.i32().value_or(0);
    const bool named_loot = base == detail::named_loot_format;
    if (named_loot) base = r.i32().value_or(0);
    const bool statistics = base == detail::statistics_format;
    if (statistics) base = r.i32().value_or(0);
    const bool slimes = base == detail::slimes_format;
    if (slimes) base = r.i32().value_or(0);
    const bool campfires = base == detail::campfires_format;
    if (campfires) base = r.i32().value_or(0);
    const bool player_profile = base == detail::player_profile_format;
    if (player_profile) base = r.i32().value_or(0);
    const bool knowledge = base == detail::knowledge_format;
    if (knowledge) base = r.i32().value_or(0);
    const bool decorated_pots = base == detail::decorated_pots_format;
    if (decorated_pots) base = r.i32().value_or(0);
    const bool iron_golems = base == detail::iron_golems_format;
    if (iron_golems) base = r.i32().value_or(0);
    const bool silverfish = base == detail::silverfish_format;
    if (silverfish) base = r.i32().value_or(0);
    const bool deferred_loot = base == detail::deferred_loot_format;
    if (deferred_loot) base = r.i32().value_or(0);
    const bool ground_roams = base == detail::ground_roam_format;
    if (ground_roams) base = r.i32().value_or(0);
    const bool jukeboxes = base == detail::jukebox_format;
    if (jukeboxes) base = r.i32().value_or(0);
    const bool item_throwers = base == detail::item_thrower_format;
    if (item_throwers) base = r.i32().value_or(0);
    const bool spiders = base == detail::spiders_format;
    if (spiders) base = r.i32().value_or(0);
    const bool section_order = base == detail::section_order_format;
    if (section_order) base = r.i32().value_or(0);
    const bool extra_equipment = base == detail::extra_equipment_format;
    if (extra_equipment) base = r.i32().value_or(0);
    const bool mob_spawners = base == detail::mob_spawners_format;
    if (mob_spawners) base = r.i32().value_or(0);
    const bool undead_traits = base == detail::undead_traits_format;
    if (undead_traits) base = r.i32().value_or(0);
    const bool undead_effects = base == detail::undead_effects_format;
    if (undead_effects) base = r.i32().value_or(0);
    const bool fishing = base == detail::fishing_format;
    if (fishing) base = r.i32().value_or(0);
    const bool clouds = base == detail::cloud_format;
    if (clouds) base = r.i32().value_or(0);
    const bool creepers = base == detail::creeper_format;
    if (creepers) base = r.i32().value_or(0);
    const bool attached_rockets = base == detail::attached_rockets_format;
    if (attached_rockets) base = r.i32().value_or(0);
    const bool gliding = base == detail::gliding_format;
    if (gliding) base = r.i32().value_or(0);
    const bool fish_activity = base == detail::fish_activity_format;
    if (fish_activity) base = r.i32().value_or(0);
    const bool spawn_water_ambient = base == detail::water_ambient_format;
    if (spawn_water_ambient) base = r.i32().value_or(0);
    const bool fish = base == detail::fish_format;
    if (fish) base = r.i32().value_or(0);
    const bool piglins = base == detail::piglin_format;
    if (piglins) base = r.i32().value_or(0);
    const bool lightning = base == detail::lightning_format;
    if (lightning) base = r.i32().value_or(0);
    const bool launch_data = base == detail::launch_data_format;
    if (launch_data) base = r.i32().value_or(0);
    const bool vertical_motion = base == detail::vertical_motion_format;
    if (vertical_motion) base = r.i32().value_or(0);
    const bool mob_arrows = base == detail::mob_arrows_format;
    if (mob_arrows) base = r.i32().value_or(0);
    const bool skeletons = base == detail::skeleton_format;
    if (skeletons) base = r.i32().value_or(0);
    const bool ownerless_throws = base == detail::ownerless_throws_format;
    if (ownerless_throws) base = r.i32().value_or(0);
    const bool projectile_tags = base == detail::projectile_tags_format;
    if (projectile_tags) base = r.i32().value_or(0);
    const bool spawn_monsters = base == detail::monster_spawning_format;
    if (spawn_monsters) base = r.i32().value_or(0);
    const bool player_motion = base == detail::player_motion_format;
    if (player_motion) base = r.i32().value_or(0);
    const bool tridents = base == detail::trident_format;
    if (tridents) base = r.i32().value_or(0);
    const bool arrow_origins = base == detail::arrow_origin_format;
    if (arrow_origins) base = r.i32().value_or(0);
    const bool drowned = base == detail::drowned_format;
    if (drowned) base = r.i32().value_or(0);
    const bool rockets = base == detail::rocket_format;
    if (rockets) base = r.i32().value_or(0);
    const bool crossbows = base == detail::crossbow_format;
    if (crossbows) base = r.i32().value_or(0);
    const bool zombies = base == detail::zombie_format;
    if (zombies) base = r.i32().value_or(0);
    const bool creature_contact = base == detail::creature_contact_format;
    if (creature_contact) base = r.i32().value_or(0);
    const bool creature_frost = base == detail::creature_frost_format;
    if (creature_frost) base = r.i32().value_or(0);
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
    const bool criteria = base == detail::criteria_format;
    if (criteria) base = r.i32().value_or(0);
    const bool teams = base == detail::teams_format;
    if (teams) base = r.i32().value_or(0);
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
            item_portals, cow_activity, item_no_gravity, item_return, tick_targets, scoreboard, teams, criteria, bossbars,
            mobile_cows, boss_order, sheep_activity, chicken_activity, nether_items, animal_injuries, column_biomes, walking_injuries, avatar_travel, walking_flock, pigs, food_follow, player_spawn, sheared, grazing, player_sleep, landing, wild, spawners, adventure, default_mode, player_arrows, arrow_injuries, arrow_fire, arrow_ammo, fixed_wounds, animal_effects, item_owners, animal_fractions, wool_colors, snowballs, snow_contact, eggs, chicken_data, animal_levels, bottles, pearls, saved_pearls, endermites, command_storage, endermite_activity, farm_variants, splashes, splash_effects, inhabited_time, player_credit, creature_fire, restored_hurt, animal_attacker, animal_profile, animal_traits, animal_names, endermite_traits, creature_air, fluid_targets, creature_frost, creature_contact, zombies, crossbows, rockets, drowned, arrow_origins, tridents, player_motion, spawn_monsters, projectile_tags, ownerless_throws, mob_arrows, skeletons, vertical_motion, launch_data, lightning, piglins, fish, fish_activity, spawn_water_ambient, gliding, attached_rockets, creepers, clouds, fishing, undead_effects, undead_traits, mob_spawners, extra_equipment, section_order, spiders, item_throwers, jukeboxes, ground_roams, deferred_loot, silverfish, iron_golems, slimes, campfires, decorated_pots, knowledge, player_profile, statistics, named_loot, husks_and_wither_skeletons, signs, structures, sensors, endermen, end_crystals, shriekers, wardens, minecarts, catalysts, end_fight, dragons, gateways, transit, fireballs, blazes, ghasts, cart_devices, programs, conduits, trials, vaults, command_names, witches, cats, mob_splashes, villagers, infected, ominous_items, breezes, wind_charges, llama_spit, visual_bolt, undead_archive, leashes, excavations, command_carts, wide_outputs, small_loot, forced_modes, lingering_bottles, lingering_clouds, world_spawn, boat_hulls, boat_rides, merchants, root_boats, equipment, tagged_piglins, pig_rides, fangs, patrol_timer, invasions, hero_prices, guided, golem_throws, insomnia_timer, shoulder_birds, bee_hives, trader_timer, wall_objects, exhibitions, pale_hearts, seeker_eyes, cart_loot, cart_pitch, rail_seats, map_pins, walk_effects, locator, scheduled_functions, command_tags, world_border, spawner_plans, portal_kinds, sieges, raider_pauses, host_rules, editors, section_places, tnt_lighters, creature_targets, voices, egg_visits, farm_leisure, hive_residents, creature_attributes, player_attributes, darkness, client_loading, difficulty_lock, rider_lists, entity_extras, open_doors};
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
    if (format.difficulty_lock) w.i32(detail::difficulty_lock_format);
    if (format.host_rules) w.i32(detail::host_rules_format);
    if (format.editors) w.i32(detail::editors_format);
    if (format.section_places) w.i32(detail::section_places_format);
    if (format.tnt_lighters) w.i32(detail::tnt_lighters_format);
    if (format.rider_lists) w.i32(detail::rider_lists_format);
    if (format.entity_extras) w.i32(detail::entity_extras_format);
    if (format.hive_residents) w.i32(detail::hive_residents_format);
    if (format.creature_attributes) w.i32(detail::creature_attributes_format);
    if (format.player_attributes) w.i32(detail::player_attributes_format);
    if (format.open_doors) w.i32(detail::open_doors_format);
    if (format.egg_visits) w.i32(detail::egg_visits_format);
    if (format.farm_leisure) w.i32(detail::farm_leisure_format);
    if (format.voices) w.i32(detail::voices_format);
    if (format.creature_targets) w.i32(detail::creature_targets_format);
    if (format.raider_pauses) w.i32(detail::raider_pauses_format);
    if (format.client_loading) w.i32(detail::client_loading_format);
    if (format.darkness) w.i32(detail::darkness_format);
    if (format.sieges) w.i32(detail::sieges_format);
    if (format.portal_kinds) w.i32(detail::portal_kinds_format);
    if (format.spawner_plans) w.i32(detail::spawner_plans_format);
    if (format.world_border) w.i32(detail::world_border_format);
    if (format.command_tags) w.i32(detail::command_tags_format);
    if (format.scheduled_functions) w.i32(detail::scheduled_functions_format);
    if (format.locator) w.i32(detail::locator_format);
    if (format.walk_effects) w.i32(detail::walk_effects_format);
    if (format.map_pins) w.i32(detail::map_pins_format);
    if (format.rail_seats) w.i32(detail::rail_seats_format);
    if (format.cart_pitch) w.i32(detail::cart_pitch_format);
    if (format.cart_loot) w.i32(detail::cart_loot_format);
    if (format.seeker_eyes) w.i32(detail::seeker_eyes_format);
    if (format.pale_hearts) w.i32(detail::pale_hearts_format);
    if (format.exhibitions) w.i32(detail::exhibitions_format);
    if (format.wall_objects) w.i32(detail::wall_objects_format);
    if (format.trader_timer) w.i32(detail::trader_timer_format);
    if (format.bee_hives) w.i32(detail::bee_hives_format);
    if (format.shoulder_birds) w.i32(detail::shoulder_birds_format);
    if (format.insomnia_timer) w.i32(detail::insomnia_timer_format);
    if (format.golem_throws) w.i32(detail::golem_throws_format);
    if (format.guided) w.i32(detail::guided_format);
    if (format.hero_prices) w.i32(detail::hero_prices_format);
    if (format.invasions) w.i32(detail::invasions_format);
    if (format.patrol_timer) w.i32(detail::patrol_timer_format);
    if (format.fangs) w.i32(detail::fangs_format);
    if (format.pig_rides) w.i32(detail::pig_rides_format);
    if (format.tagged_piglins) w.i32(detail::tagged_piglins_format);
    for (auto i = detail::equipment_formats.size(); i-- > 0;)
        if (format.equipment & (1ULL << i)) w.i32(detail::equipment_formats[i]);
    if (format.merchants) w.i32(detail::merchants_format);
    if (format.root_boats) w.i32(detail::root_boats_format);
    if (format.boat_rides) w.i32(detail::boat_rides_format);
    if (format.boat_hulls) w.i32(detail::boat_hulls_format);
    if (format.world_spawn) w.i32(detail::world_spawn_format);
    if (format.lingering_clouds) w.i32(detail::lingering_clouds_format);
    if (format.lingering_bottles) w.i32(detail::lingering_bottles_format);
    if (format.forced_modes) w.i32(detail::forced_modes_format);
    if (format.small_loot) w.i32(detail::small_loot_format);
    if (format.wide_outputs) w.i32(detail::wide_outputs_format);
    if (format.command_carts) w.i32(detail::command_carts_format);
    if (format.excavations) w.i32(detail::excavations_format);
    if (format.leashes) w.i32(detail::leashes_format);
    if (format.undead_archive) w.i32(detail::undead_archive_format);
    if (format.visual_bolt) w.i32(detail::visual_bolt_format);
    if (format.llama_spit) w.i32(detail::llama_spit_format);
    if (format.wind_charges) w.i32(detail::wind_charges_format);
    if (format.breezes) w.i32(detail::breezes_format);
    if (format.ominous_items) w.i32(detail::ominous_items_format);
    if (format.infected) w.i32(detail::infected_format);
    if (format.villagers) w.i32(detail::villagers_format);
    if (format.mob_splashes) w.i32(detail::mob_splashes_format);
    if (format.cats) w.i32(detail::cats_format);
    if (format.witches) w.i32(detail::witches_format);
    if (format.command_names) w.i32(detail::command_names_format);
    if (format.vaults) w.i32(detail::vaults_format);
    if (format.trials) w.i32(detail::trials_format);
    if (format.conduits) w.i32(detail::conduits_format);
    if (format.programs) w.i32(detail::programs_format);
    if (format.cart_devices) w.i32(detail::cart_devices_format);
    if (format.ghasts) w.i32(detail::ghasts_format);
    if (format.blazes) w.i32(detail::blazes_format);
    if (format.fireballs) w.i32(detail::fireballs_format);
    if (format.transit) w.i32(detail::transit_format);
    if (format.gateways) w.i32(detail::gateways_format);
    if (format.dragons) w.i32(detail::dragons_format);
    if (format.end_fight) w.i32(detail::end_fight_format);
    if (format.catalysts) w.i32(detail::catalysts_format);
    if (format.minecarts) w.i32(detail::minecarts_format);
    if (format.wardens) w.i32(detail::wardens_format);
    if (format.shriekers) w.i32(detail::shriekers_format);
    if (format.end_crystals) w.i32(detail::end_crystals_format);
    if (format.endermen) w.i32(detail::endermen_format);
    if (format.sensors) w.i32(detail::sensors_format);
    if (format.structures) w.i32(detail::structures_format);
    if (format.signs) w.i32(detail::signs_format);
    if (format.husks_and_wither_skeletons) w.i32(detail::husks_and_wither_skeletons_format);
    if (format.named_loot) w.i32(detail::named_loot_format);
    if (format.statistics) w.i32(detail::statistics_format);
    if (format.slimes) w.i32(detail::slimes_format);
    if (format.campfires) w.i32(detail::campfires_format);
    if (format.player_profile) w.i32(detail::player_profile_format);
    if (format.knowledge) w.i32(detail::knowledge_format);
    if (format.decorated_pots) w.i32(detail::decorated_pots_format);
    if (format.iron_golems) w.i32(detail::iron_golems_format);
    if (format.silverfish) w.i32(detail::silverfish_format);
    if (format.deferred_loot) w.i32(detail::deferred_loot_format);
    if (format.ground_roams) w.i32(detail::ground_roam_format);
    if (format.jukeboxes) w.i32(detail::jukebox_format);
    if (format.item_throwers) w.i32(detail::item_thrower_format);
    if (format.spiders) w.i32(detail::spiders_format);
    if (format.section_order) w.i32(detail::section_order_format);
    if (format.extra_equipment) w.i32(detail::extra_equipment_format);
    if (format.mob_spawners) w.i32(detail::mob_spawners_format);
    if (format.undead_traits) w.i32(detail::undead_traits_format);
    if (format.undead_effects) w.i32(detail::undead_effects_format);
    if (format.fishing) w.i32(detail::fishing_format);
    if (format.clouds) w.i32(detail::cloud_format);
    if (format.creepers) w.i32(detail::creeper_format);
    if (format.attached_rockets) w.i32(detail::attached_rockets_format);
    if (format.gliding) w.i32(detail::gliding_format);
    if (format.fish_activity) w.i32(detail::fish_activity_format);
    if (format.spawn_water_ambient) w.i32(detail::water_ambient_format);
    if (format.fish) w.i32(detail::fish_format);
    if (format.piglins) w.i32(detail::piglin_format);
    if (format.lightning) w.i32(detail::lightning_format);
    if (format.launch_data) w.i32(detail::launch_data_format);
    if (format.vertical_motion) w.i32(detail::vertical_motion_format);
    if (format.mob_arrows) w.i32(detail::mob_arrows_format);
    if (format.skeletons) w.i32(detail::skeleton_format);
    if (format.ownerless_throws) w.i32(detail::ownerless_throws_format);
    if (format.projectile_tags) w.i32(detail::projectile_tags_format);
    if (format.spawn_monsters) w.i32(detail::monster_spawning_format);
    if (format.player_motion) w.i32(detail::player_motion_format);
    if (format.tridents) w.i32(detail::trident_format);
    if (format.arrow_origins) w.i32(detail::arrow_origin_format);
    if (format.drowned) w.i32(detail::drowned_format);
    if (format.rockets) w.i32(detail::rocket_format);
    if (format.crossbows) w.i32(detail::crossbow_format);
    if (format.zombies) w.i32(detail::zombie_format);
    if (format.creature_contact) w.i32(detail::creature_contact_format);
    if (format.creature_frost) w.i32(detail::creature_frost_format);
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
    if (format.criteria) w.i32(detail::criteria_format);
    if (format.teams) w.i32(detail::teams_format);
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
    if (c.bundle_id != "java-1.21.8" || c.rules_id != contracts::portal_rules)
        for (const auto& inv : c.state.players)
            if (inv.avatar && inv.avatar->locator.read().active()) return false;
    if (base == detail::player_format) return contracts::has_player_rules(c.rules_id);
    if (base == detail::identity_format) return c.rules_id == contracts::identity_rules;
    return base == detail::legacy_format && !contracts::persistent_rules(c.rules_id);
}

bool has_sparse_sequences(const gameplay::LevelDump& level) {
    return !level.sequences.empty() && level.chunks.empty() && level.presences.empty() && !level.last_active;
}

// Piglins always store the pause between their shots. Pillagers and
// illusioners do so only under a marker of their own.
bool raider_rests(gameplay::EntityKind kind) {
    return kind != gameplay::EntityKind::piglin && gameplay::rests_between_shots(kind);
}
bool pausing_raider(const gameplay::Entity& e) {
    return raider_rests(e.kind) && e.mob().equipped().shot_delay;
}

bool tramples_eggs(gameplay::EntityKind kind) {
    using enum gameplay::EntityKind;
    return kind == zombie || kind == husk || kind == drowned || kind == zombie_villager || kind == zombified_piglin;
}

// Ground creatures keep their target in a record of their own.
bool keeps_target(gameplay::EntityKind kind) {
    using enum gameplay::EntityKind;
    switch (kind) {
    case zombie: case husk: case drowned: case zombie_villager: case zombified_piglin:
    case skeleton: case stray: case bogged: case wither_skeleton:
    case spider: case cave_spider: case creeper: case endermite: return true;
    default: return false;
    }
}
entity::Uuid hunted(const gameplay::Entity& e) {
    if (!keeps_target(e.kind)) return {};
    return e.undead_family() ? e.undead().activity.victim :
           e.kind == gameplay::EntityKind::endermite ? e.endermite().activity.victim : e.hostile_mob().activity.victim;
}

// The doors that some creatures mean to close.
bool keeps_doors(gameplay::EntityKind kind) {
    using enum gameplay::EntityKind;
    return kind == villager || kind == piglin || kind == piglin_brute || kind == vindicator;
}
gameplay::DoorKeeping doors_in_mind(const gameplay::Entity& e) {
    if (!keeps_doors(e.kind)) return {};
    return e.kind == gameplay::EntityKind::villager ? e.resident().doors : e.mob().equipped().doors;
}
void encode_doors(Writer& w, const gameplay::DoorKeeping& m) {
    w.u8(static_cast<std::uint8_t>(m.ahead ? 1 + m.doors[0].has_value() + m.doors[1].has_value() : 0));
    if (!m.ahead) return;
    w.u8(m.wait);
    pos(w, *m.ahead);
    for (const auto& door : m.doors) if (door) pos(w, *door);
}

// A single pass collects all entity extensions for a column or generation.
// Never infer a command origin from counters on an unmarked item.
void observe(detail::CheckpointFormat& format, const gameplay::Entity& e, contracts::DimensionId level) {
    format.walk_effects |= e.footsteps.active();
    format.locator |= e.locator.read().active();
    format.command_tags |= !e.labels.values().empty();
    format.rider_lists |= !e.aboard.read().seats.empty();
    format.entity_extras |= e.extras.read().active();
    format.transit |= e.in_transit();
    format.section_places |= e.place.moved();
    format.raider_pauses |= pausing_raider(e);
    format.tnt_lighters |= e.kind == gameplay::EntityKind::primed_tnt && e.tnt().lit_by != entity::Uuid{};
    format.creature_targets |= hunted(e) != entity::Uuid{};
    format.voices |= e.voice != 0;
    format.open_doors |= !doors_in_mind(e).empty();
    format.egg_visits |= e.egg_visit.stage != gameplay::EggVisit::Stage::none;
    if (gameplay::animal_species(e.kind)) format.farm_leisure |= e.animal().leisure.present();
    format.portal_kinds |= e.contact_kind != gameplay::PortalContactKind::unrecorded;
    if (e.kind == gameplay::EntityKind::eye_of_ender) {
        format.seeker_eyes = true;
        return;
    }
    if (e.exhibition()) {
        format.exhibitions = true;
        return;
    }
    if (e.hanging()) {
        format.wall_objects = true;
        return;
    }
    if (e.kind == gameplay::EntityKind::evoker_fangs) {
        format.fangs = true;
        return;
    }
    if (e.kind == gameplay::EntityKind::ominous_item_spawner) {
        format.ominous_items = true;
        return;
    }
    if (e.ground_hunter() && e.ground_roam()) format.ground_roams = true;
    if (e.kind == gameplay::EntityKind::fishing_bobber) {
        format.fishing = true;
        return;
    }
    if (e.kind == gameplay::EntityKind::area_effect_cloud) {
        format.clouds = true;
        format.lingering_clouds |= e.matches_kind() && e.area_cloud().lingering();
        format.fireballs |= e.matches_kind() && e.area_cloud().dragon_breath();
        return;
    }
    format.leashes |= e.leash() != nullptr;
    format.creature_attributes |= !e.saved_attributes().empty();
    detail::species_marker(e.kind).set(format);
    if (e.has_ground_body() || e.fish_family()) {
        if (e.fish_family()) format.fish_activity |= e.fish().activity.present();
        format.animal_attacker |= e.animal_attacker().present();
        format.projectile_tags |= !(e.fish_family() ? e.fish().tags : e.hostile_mob().tags).values().empty();
        format.animal_names |= e.animal_display().present();
        format.splash_effects |= !e.animal_effects().empty();
        return;
    }
    if (e.kind == gameplay::EntityKind::falling_block)
        format.excavations |= e.falling().cancel_drop || !e.falling().drop_item;
    format.tagged_piglins |= e.kind == gameplay::EntityKind::zombified_piglin && !e.projectile_tags().values().empty();
    format.projectile_tags |= gameplay::has_separate_tag_slot(e.kind) && !e.projectile_tags().values().empty();
    // Each undead marker owns a complete record. It does not enable
    // conditional fields on livestock or another family.
    if (e.undead_family()) {
        format.animal_attacker |= e.animal_attacker().present();
        format.undead_archive |= (e.kind != gameplay::EntityKind::zombie_villager && e.animal_attacker().present()) ||
                                   e.undead().archived() ||
                                   (gameplay::ordinary_undead_tags(e.kind) && !e.projectile_tags().values().empty());
        format.section_order |= e.undead().arrival() != 0;
        format.undead_traits |= e.undead().has_extra_flags() ||
                                 (e.kind != gameplay::EntityKind::zombified_piglin && e.animal_display().present());
        if (e.kind != gameplay::EntityKind::zombified_piglin)
            format.undead_effects |= !e.animal_effects().empty();
        if (e.kind == gameplay::EntityKind::zombified_piglin) {
            format.animal_names |= e.animal_display().present();
            format.splash_effects |= !e.animal_effects().empty();
        }
        return;
    }
    format.creature_contact |= e.contact.present();
    format.creature_frost |= e.frozen_ticks != 0;
    format.creature_air |= e.air != gameplay::damage::max_air;
    format.animal_names |= e.animal_display().present();
    if (e.kind == gameplay::EntityKind::item) {
        format.item_owners |= e.item_owner().has_value();
        format.item_throwers |= e.item_thrower().has_value();
        format.rotations |= e.item().rotation.bits() != 0;
        format.summoned_items |= e.item().command_summon;
        format.item_portals |= e.item().portal.active();
        format.item_no_gravity |= e.item().no_gravity;
        format.item_return |= e.item().portal.returning;
        format.nether_items |= e.item().portal.needs_nether(level);
    } else if (e.kind == gameplay::EntityKind::snowball) {
        format.snowballs |= e.snowball().thrown.has_value();
        format.golem_throws |= e.snowball().caster != entity::Uuid{};
        format.ownerless_throws |= e.snowball().thrown && e.snowball().thrown->ownerless;
    } else if (e.kind == gameplay::EntityKind::endermite) {
        format.endermite_traits |= e.endermite().traits.present();
        format.endermite_activity |= e.endermite().active();
        format.player_credit |= e.endermite().player_credit != 0;
        format.animal_profile |= e.animal_effect_profile().present();
        format.animal_attacker |= e.animal_attacker().present();
        format.creature_fire |= e.endermite().extended_fire() != 0;
        format.splash_effects |= !e.animal_effects().empty();
    } else if (e.kind == gameplay::EntityKind::ender_pearl) {
        format.pearls = true;
        format.ownerless_throws |= e.ender_pearl().thrown && e.ender_pearl().thrown->ownerless;
    } else if (e.kind == gameplay::EntityKind::firework_rocket) {
        format.rockets = true;
        format.attached_rockets |= e.rocket().attached;
        format.launch_data |= e.rocket().launch.has_value();
    } else if (e.kind == gameplay::EntityKind::wither_skull || e.kind == gameplay::EntityKind::shulker_bullet) {
        format.guided = true;
    } else if (e.kind == gameplay::EntityKind::llama_spit) {
        format.llama_spit = true;
    } else if (e.wind_charge()) {
        format.wind_charges = true;
    } else if (e.fireball_family()) {
        format.fireballs = true;
    } else if (e.kind == gameplay::EntityKind::ender_dragon) {
        format.dragons = true;
    } else if (e.kind == gameplay::EntityKind::end_crystal) {
        format.end_crystals = true;
    } else if (e.kind == gameplay::EntityKind::boat) {
        format.boat_hulls |= e.boat().extended();
        format.cart_loot |= e.boat().load && bool(e.boat().load->loot);
        format.boat_rides |= e.boat().ride.read().active();
    } else if (e.kind == gameplay::EntityKind::minecart) {
        format.minecarts |= bool(e.minecart().load);
        format.cart_pitch |= std::bit_cast<std::uint32_t>(e.minecart().pitch) != 0;
        format.rail_seats |= e.minecart().ride.read().active();
        format.cart_loot |= e.minecart().load && bool(e.minecart().load->loot);
        if (const auto& load = e.minecart().load; load && load->cage) {
            format.blazes |= load->cage->mob == contracts::SpawnerMob::blaze;
            format.ghasts |= load->cage->mob == contracts::SpawnerMob::ghast;
            format.witches |= load->cage->mob == contracts::SpawnerMob::witch;
            format.cats |= load->cage->mob == contracts::SpawnerMob::cat;
            format.equipment |= equipment_marker(load->cage->mob);
            format.breezes |= load->cage->mob == contracts::SpawnerMob::breeze;
            format.villagers |= load->cage->mob == contracts::SpawnerMob::villager;
            format.infected |= load->cage->mob == contracts::SpawnerMob::zombie_villager;
        }
        format.command_carts |= e.minecart().load.type() == gameplay::CartType::command;
        format.cart_devices |= e.minecart().load.type() == gameplay::CartType::furnace ||
                               e.minecart().load.type() == gameplay::CartType::tnt;
    } else if (e.kind == gameplay::EntityKind::lightning_bolt) {
        format.lightning = true;
        format.visual_bolt |= e.lightning().visual;
    } else if (e.kind == gameplay::EntityKind::trident) {
        format.tridents = true;
    } else if (e.kind == gameplay::EntityKind::splash) {
        format.splashes = true;
        format.mob_splashes |= e.splash().mob_owner() != entity::Uuid{};
        format.lingering_bottles |= e.splash().lingering ||
            (e.splash().thrown && e.splash().thrown->projectile.item == gameplay::items::lingering_potion);
        format.ownerless_throws |= e.splash().thrown && e.splash().thrown->ownerless;
    } else if (e.kind == gameplay::EntityKind::experience_bottle) {
        format.bottles = true;
        format.ownerless_throws |= e.experience_bottle().thrown && e.experience_bottle().thrown->ownerless;
    } else if (e.kind == gameplay::EntityKind::egg) {
        format.animal_levels |= level != contracts::DimensionId::overworld;
        format.eggs = true;
        format.ownerless_throws |= e.egg().thrown && e.egg().thrown->ownerless;
    } else if (e.kind == gameplay::EntityKind::arrow) {
        format.player_arrows |= e.arrow().shot.has_value();
        format.arrow_ammo |= e.arrow().shot && !e.arrow().shot->projectile.empty();
        format.crossbows |= e.arrow().shot && e.arrow().shot->weapon.item == gameplay::items::crossbow;
        format.arrow_origins |= e.arrow().shot && e.arrow().shot->has_origin;
        format.mob_arrows |= e.arrow().shot && e.arrow().shot->mob;
        format.launch_data |= e.arrow().shot && e.arrow().shot->ownerless && e.arrow_damage() != 2.0;
    } else if (gameplay::animal_species(e.kind)) {
        format.animal_levels |= (e.has_breeding_activity() || e.kind == gameplay::EntityKind::pig) &&
            level != contracts::DimensionId::overworld;
        const auto& activity = e.animal().activity;
        if (e.kind == gameplay::EntityKind::pig) {
            format.pigs = true;
            format.pig_rides |= e.animal().pig.read().active();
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
    if (!structure_records::valid(level, checkpoint, format.structures) ||
        (format.structures && format.base != detail::player_format))
        return std::unexpected("invalid or inactive structure data");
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
        if (be.kind == gameplay::BlockType::comparator && (be.signal < 0 || be.signal > 15)) {
            if (format.base != detail::player_format || (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("wide comparator output requires v15");
            format.wide_outputs = true;
        } else if (!std::in_range<std::uint8_t>(be.signal)) return std::unexpected("invalid byte signal");
        if (!be.valid_loot() || (be.loot && (format.base != detail::player_format ||
            (checkpoint && checkpoint->rules_id != contracts::portal_rules))))
            return std::unexpected("invalid or unsupported deferred loot");
        if (be.loot && be.kind != gameplay::BlockType::chest && be.kind != gameplay::BlockType::barrel)
            format.small_loot = true;
        format.deferred_loot |= static_cast<bool>(be.loot);
        format.named_loot |= be.loot.table == gameplay::DeferredLoot::Table::named;
        if (be.heart) {
            if (!be.valid_heart() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported heart");
            format.pale_hearts = true;
        }
        if (be.hive) {
            if (!be.valid_hive() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported hive");
            format.bee_hives = true;
            format.hive_residents |= be.hive->has_extra();
        }
        if (be.treasure) {
            if (!be.valid_treasure() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported brushable block");
            format.excavations = true;
        }
        if (be.trial) {
            if (!be.valid_trial() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported trial cell");
            format.trials |= bool(be.trial.spawner());
            format.vaults |= bool(be.trial.vault());
        }
        if (be.conduit) {
            if (!be.valid_conduit() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported conduit");
            format.conduits = true;
        }
        if (be.editor) {
            if (!be.valid_editor() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported structure or jigsaw block");
            format.editors = true;
        }
        if (be.program) {
            if (!be.valid_program() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported command block");
            format.programs = true;
        }
        if (be.gateway) {
            if (!be.valid_gateway() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported gateway");
            format.gateways = true;
        }
        if (be.catalyst) {
            if (!be.valid_catalyst() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported catalyst");
            format.catalysts = true;
        }
        if (be.shrieker) {
            if (!be.valid_shrieker() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported shrieker");
            format.shriekers = true;
        }
        if (be.sensor) {
            if (!be.valid_sensor() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported sensor");
            format.sensors = true;
        }
        if (be.sign) {
            if (!be.valid_sign() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported sign");
            format.signs = true;
        }
        if (be.campfire) {
            if (!be.valid_campfire() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported campfire");
            format.campfires = true;
        }
        if (be.pot_sherds) {
            if (!be.valid_pot() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported decorated pot");
            format.decorated_pots = true;
        }
        if (be.jukebox_ticks) {
            if (!be.valid_jukebox() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported jukebox");
            format.jukeboxes = true;
        }
        if (be.spawner) {
            if (!be.valid_spawner() || format.base != detail::player_format ||
                (checkpoint && checkpoint->rules_id != contracts::portal_rules))
                return std::unexpected("invalid or unsupported spawner");
            format.spawners = true;
            format.spawner_plans |= bool(be.plan);
            format.mob_spawners |= be.spawner->extended();
            format.spiders |= be.spawner->spider();
            format.silverfish |= be.spawner->mob == contracts::SpawnerMob::silverfish;
            format.iron_golems |= be.spawner->mob == contracts::SpawnerMob::iron_golem;
            format.slimes |= be.spawner->slime();
            format.husks_and_wither_skeletons |= be.spawner->undead_variant();
            format.endermen |= be.spawner->mob == contracts::SpawnerMob::enderman;
            format.blazes |= be.spawner->mob == contracts::SpawnerMob::blaze;
            format.ghasts |= be.spawner->mob == contracts::SpawnerMob::ghast;
            format.witches |= be.spawner->mob == contracts::SpawnerMob::witch;
            format.cats |= be.spawner->mob == contracts::SpawnerMob::cat;
            format.equipment |= equipment_marker(be.spawner->mob);
            format.breezes |= be.spawner->mob == contracts::SpawnerMob::breeze;
            format.villagers |= be.spawner->mob == contracts::SpawnerMob::villager;
            format.infected |= be.spawner->mob == contracts::SpawnerMob::zombie_villager;
        }
    }
    return {};
}

Status check_markers(detail::CheckpointFormat actual, detail::CheckpointFormat expected) {
    if (actual.fluid_targets != expected.fluid_targets) return std::unexpected("inconsistent fluid tick marker");
    if (actual.zombies != expected.zombies) return std::unexpected("inconsistent zombie marker");
    if (actual.crossbows != expected.crossbows) return std::unexpected("inconsistent crossbow marker");
    if (actual.attached_rockets != expected.attached_rockets) return std::unexpected("inconsistent rocket attachment marker");
    if (actual.structures != expected.structures) return std::unexpected("inconsistent structure marker");
    if (actual.fireballs != expected.fireballs) return std::unexpected("inconsistent fireball marker");
    if (actual.transit != expected.transit) return std::unexpected("inconsistent gateway transit marker");
    if (actual.dragons != expected.dragons) return std::unexpected("inconsistent dragon marker");
    if (actual.end_crystals != expected.end_crystals) return std::unexpected("inconsistent End crystal marker");
    if (actual.lingering_bottles != expected.lingering_bottles ||
        actual.lingering_clouds != expected.lingering_clouds)
        return std::unexpected("inconsistent lingering marker");
    if (actual.boat_hulls != expected.boat_hulls || actual.boat_rides != expected.boat_rides)
        return std::unexpected("inconsistent boat markers");
    if (actual.world_spawn != expected.world_spawn)
        return std::unexpected("inconsistent world spawn marker");
    if (actual.forced_modes != expected.forced_modes)
        return std::unexpected("inconsistent forced modes marker");
    if (actual.small_loot != expected.small_loot)
        return std::unexpected("inconsistent small loot marker");
    if (actual.wide_outputs != expected.wide_outputs)
        return std::unexpected("inconsistent wide outputs marker");
    if (actual.command_carts != expected.command_carts)
        return std::unexpected("inconsistent command carts marker");
    if (actual.excavations != expected.excavations)
        return std::unexpected("inconsistent excavation marker");
    if (actual.leashes != expected.leashes)
        return std::unexpected("inconsistent leash marker");
    if (actual.undead_archive != expected.undead_archive)
        return std::unexpected("inconsistent undead archive marker");
    if (actual.visual_bolt != expected.visual_bolt)
        return std::unexpected("inconsistent visual bolt marker");
    if (actual.llama_spit != expected.llama_spit)
        return std::unexpected("inconsistent llama spit marker");
    if (actual.wind_charges != expected.wind_charges)
        return std::unexpected("inconsistent wind charge marker");
    if (actual.world_border != expected.world_border) return std::unexpected("inconsistent world border marker");
    if (actual.locator != expected.locator) return std::unexpected("inconsistent locator marker");
    if (actual.scheduled_functions != expected.scheduled_functions)
        return std::unexpected("inconsistent function schedule marker");
    if (actual.difficulty_lock != expected.difficulty_lock) return std::unexpected("inconsistent difficulty lock marker");
    if (actual.host_rules != expected.host_rules) return std::unexpected("inconsistent server rule marker");
    if (actual.editors != expected.editors) return std::unexpected("inconsistent structure block marker");
    if (actual.section_places != expected.section_places) return std::unexpected("inconsistent section place marker");
    if (actual.tnt_lighters != expected.tnt_lighters) return std::unexpected("inconsistent TNT lighter marker");
    if (actual.creature_targets != expected.creature_targets) return std::unexpected("inconsistent creature target marker");
    if (actual.rider_lists != expected.rider_lists) return std::unexpected("inconsistent rider list marker");
    if (actual.entity_extras != expected.entity_extras) return std::unexpected("inconsistent entity extras marker");
    if (actual.creature_attributes != expected.creature_attributes) return std::unexpected("inconsistent attribute marker");
    if (actual.player_attributes != expected.player_attributes) return std::unexpected("inconsistent player attribute marker");
    if (actual.hive_residents != expected.hive_residents) return std::unexpected("inconsistent hive resident marker");
    if (actual.open_doors != expected.open_doors) return std::unexpected("inconsistent open door marker");
    if (actual.egg_visits != expected.egg_visits) return std::unexpected("inconsistent egg visit marker");
    if (actual.farm_leisure != expected.farm_leisure) return std::unexpected("inconsistent farm leisure marker");
    if (actual.voices != expected.voices) return std::unexpected("inconsistent creature voice marker");
    if (actual.raider_pauses != expected.raider_pauses) return std::unexpected("inconsistent raider pause marker");
    if (actual.client_loading != expected.client_loading) return std::unexpected("inconsistent loading player marker");
    if (actual.darkness != expected.darkness) return std::unexpected("inconsistent darkness marker");
    if (actual.sieges != expected.sieges) return std::unexpected("inconsistent zombie siege marker");
    if (actual.portal_kinds != expected.portal_kinds) return std::unexpected("inconsistent portal contact marker");
    if (actual.spawner_plans != expected.spawner_plans) return std::unexpected("inconsistent spawner candidate marker");
    if (actual.command_tags != expected.command_tags) return std::unexpected("inconsistent command tag marker");
    if (actual.walk_effects != expected.walk_effects) return std::unexpected("inconsistent footstep marker");
    if (actual.map_pins != expected.map_pins) return std::unexpected("inconsistent map attachment marker");
    if (actual.rail_seats != expected.rail_seats) return std::unexpected("inconsistent cart passenger marker");
    if (actual.cart_pitch != expected.cart_pitch) return std::unexpected("inconsistent cart pitch marker");
    if (actual.cart_loot != expected.cart_loot) return std::unexpected("inconsistent vehicle loot marker");
    if (actual.seeker_eyes != expected.seeker_eyes) return std::unexpected("inconsistent eye marker");
    if (actual.pale_hearts != expected.pale_hearts) return std::unexpected("inconsistent heart marker");
    if (actual.exhibitions != expected.exhibitions) return std::unexpected("inconsistent exhibition marker");
    if (actual.wall_objects != expected.wall_objects) return std::unexpected("inconsistent hanging entity marker");
    if (actual.trader_timer != expected.trader_timer) return std::unexpected("inconsistent trader schedule marker");
    if (actual.bee_hives != expected.bee_hives) return std::unexpected("inconsistent hive marker");
    if (actual.shoulder_birds != expected.shoulder_birds) return std::unexpected("inconsistent shoulder birds marker");
    if (actual.insomnia_timer != expected.insomnia_timer) return std::unexpected("inconsistent insomnia timer marker");
    if (actual.golem_throws != expected.golem_throws) return std::unexpected("inconsistent snow golem marker");
    if (actual.guided != expected.guided) return std::unexpected("inconsistent guided projectile marker");
    if (actual.hero_prices != expected.hero_prices) return std::unexpected("inconsistent hero discounts marker");
    if (actual.invasions != expected.invasions) return std::unexpected("inconsistent village raid marker");
    if (actual.patrol_timer != expected.patrol_timer) return std::unexpected("inconsistent patrol timer marker");
    if (actual.fangs != expected.fangs) return std::unexpected("inconsistent fangs marker");
    if (actual.pig_rides != expected.pig_rides) return std::unexpected("inconsistent pig ride marker");
    if (actual.tagged_piglins != expected.tagged_piglins)
        return std::unexpected("inconsistent converted piglin tag marker");
    if (actual.equipment != expected.equipment)
        return std::unexpected("inconsistent equipment markers");
    if (actual.breezes != expected.breezes)
        return std::unexpected("inconsistent breeze marker");
    if (actual.villagers != expected.villagers || actual.infected != expected.infected)
        return std::unexpected("inconsistent villager markers");
    if (actual.ominous_items != expected.ominous_items)
        return std::unexpected("inconsistent ominous item marker");
    if (actual.mob_splashes != expected.mob_splashes)
        return std::unexpected("inconsistent mob splash marker");
    if (actual.cats != expected.cats || actual.witches != expected.witches)
        return std::unexpected("inconsistent witch or cat marker");
    if (actual.blazes != expected.blazes || actual.ghasts != expected.ghasts)
        return std::unexpected("inconsistent airborne mob marker");
    if (actual.wardens != expected.wardens) return std::unexpected("inconsistent warden marker");
    if (actual.endermen != expected.endermen) return std::unexpected("inconsistent enderman marker");
    if (actual.cart_devices != expected.cart_devices) return std::unexpected("inconsistent cart device marker");
    if (actual.minecarts != expected.minecarts) return std::unexpected("inconsistent minecart marker");
    if (actual.trials != expected.trials || actual.vaults != expected.vaults)
        return std::unexpected("inconsistent trial cell markers");
    if (actual.conduits != expected.conduits) return std::unexpected("inconsistent conduit marker");
    if (actual.programs != expected.programs) return std::unexpected("inconsistent command block marker");
    if (actual.gateways != expected.gateways) return std::unexpected("inconsistent end gateway marker");
    if (actual.catalysts != expected.catalysts) return std::unexpected("inconsistent catalyst marker");
    if (actual.shriekers != expected.shriekers) return std::unexpected("inconsistent shrieker marker");
    if (actual.sensors != expected.sensors) return std::unexpected("inconsistent sensor marker");
    if (actual.signs != expected.signs) return std::unexpected("inconsistent sign marker");
    if (actual.husks_and_wither_skeletons != expected.husks_and_wither_skeletons)
        return std::unexpected("inconsistent husk or wither skeleton marker");
    if (actual.named_loot != expected.named_loot) return std::unexpected("inconsistent named loot marker");
    if (actual.root_boats != expected.root_boats) return std::unexpected("inconsistent RootVehicle marker");
    if (actual.merchants != expected.merchants) return std::unexpected("inconsistent merchant marker");
    if (actual.statistics != expected.statistics) return std::unexpected("inconsistent statistics marker");
    if (actual.command_names != expected.command_names) return std::unexpected("inconsistent player name marker");
    if (actual.player_profile != expected.player_profile) return std::unexpected("inconsistent player profile marker");
    if (actual.knowledge != expected.knowledge) return std::unexpected("inconsistent player knowledge marker");
    if (actual.decorated_pots != expected.decorated_pots) return std::unexpected("inconsistent decorated pot marker");
    if (actual.campfires != expected.campfires) return std::unexpected("inconsistent campfire marker");
    if (actual.slimes != expected.slimes) return std::unexpected("inconsistent slime marker");
    if (actual.iron_golems != expected.iron_golems) return std::unexpected("inconsistent iron golem marker");
    if (actual.silverfish != expected.silverfish) return std::unexpected("inconsistent silverfish marker");
    if (actual.deferred_loot != expected.deferred_loot) return std::unexpected("inconsistent deferred loot marker");
    if (actual.ground_roams != expected.ground_roams) return std::unexpected("inconsistent ground roam marker");
    if (actual.jukeboxes != expected.jukeboxes) return std::unexpected("inconsistent jukebox marker");
    if (actual.item_throwers != expected.item_throwers) return std::unexpected("inconsistent item thrower marker");
    if (actual.spiders != expected.spiders) return std::unexpected("inconsistent spider marker");
    if (actual.section_order != expected.section_order) return std::unexpected("inconsistent section order marker");
    if (actual.extra_equipment != expected.extra_equipment) return std::unexpected("inconsistent equipment marker");
    if (actual.gliding != expected.gliding) return std::unexpected("inconsistent glide marker");
    if (actual.rockets != expected.rockets) return std::unexpected("inconsistent firework marker");
    if (actual.mob_spawners != expected.mob_spawners) return std::unexpected("inconsistent mob spawner marker");
    if (actual.undead_traits != expected.undead_traits) return std::unexpected("inconsistent undead traits marker");
    if (actual.undead_effects != expected.undead_effects) return std::unexpected("inconsistent undead effects marker");
    if (actual.fishing != expected.fishing) return std::unexpected("inconsistent fishing marker");
    if (actual.clouds != expected.clouds) return std::unexpected("inconsistent cloud marker");
    if (actual.creepers != expected.creepers) return std::unexpected("inconsistent creeper marker");
    if (actual.fish != expected.fish) return std::unexpected("inconsistent fish marker");
    if (actual.fish_activity != expected.fish_activity) return std::unexpected("inconsistent fish activity marker");
    if (actual.piglins != expected.piglins) return std::unexpected("inconsistent piglin marker");
    if (actual.lightning != expected.lightning) return std::unexpected("inconsistent lightning marker");
    if (actual.launch_data != expected.launch_data) return std::unexpected("inconsistent projectile launch marker");
    if (actual.mob_arrows != expected.mob_arrows) return std::unexpected("inconsistent mob arrow marker");
    if (actual.skeletons != expected.skeletons) return std::unexpected("inconsistent skeleton marker");
    if (actual.ownerless_throws != expected.ownerless_throws) return std::unexpected("inconsistent ownerless throw marker");
    if (actual.projectile_tags != expected.projectile_tags) return std::unexpected("inconsistent projectile tags marker");
    if (actual.spawn_water_ambient != expected.spawn_water_ambient) return std::unexpected("inconsistent water ambient marker");
    if (actual.spawn_monsters != expected.spawn_monsters) return std::unexpected("inconsistent monster spawning marker");
    if (actual.vertical_motion != expected.vertical_motion) return std::unexpected("inconsistent vertical motion marker");
    if (actual.player_motion != expected.player_motion) return std::unexpected("inconsistent player motion marker");
    if (actual.tridents != expected.tridents) return std::unexpected("inconsistent trident marker");
    if (actual.arrow_origins != expected.arrow_origins) return std::unexpected("inconsistent arrow origin marker");
    if (actual.drowned != expected.drowned) return std::unexpected("inconsistent drowned marker");
    if (actual.creature_contact != expected.creature_contact) return std::unexpected("inconsistent creature contact marker");
    if (actual.creature_frost != expected.creature_frost) return std::unexpected("inconsistent creature frost marker");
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
    if (actual.end_fight != expected.end_fight) return std::unexpected("inconsistent End fight marker");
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
    if (actual.criteria != expected.criteria) return std::unexpected("inconsistent scoreboard settings marker");
    if (actual.teams != expected.teams) return std::unexpected("inconsistent teams marker");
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

bool valid_moving_record(const gameplay::Entity& e) {
    return gameplay::moving_record(e) && (e.kind != gameplay::EntityKind::arrow || valid_arrow_data(e)) &&
           (e.kind != gameplay::EntityKind::firework_rocket || valid_rocket_charge(e.rocket()));
}

// Check before splitting and after assembly. Hosts must exist even when unloaded.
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
        // The writer checks packed blocks when it unpacks their column.
        const bool elsewhere = !sections.empty() || c.packed[std::to_underlying(level.dimension)];
        if (!level.valid_bound_inventories(false, elsewhere))
            return std::unexpected("invalid bound inventory host or order");
        if (!level.valid_spawners(false, elsewhere)) return std::unexpected("invalid spawner host or order");
        if (!elsewhere && !level.pending_hoppers_have_blocks()) return std::unexpected("missing hopper block");
        std::map<contracts::ChunkPos, std::size_t> indexes;
        for (const auto& [pos, be] : level.block_entities) {
            if (be.cooldown >= 0 && !be.spawner && !be.bound_inventory() && !be.loot) continue;
            if (be.loot && !be.components.empty() && be.components.protocol() != (*bundle)->protocol)
                return std::unexpected("incompatible loot chest component release");
            if ((be.bound_inventory() || be.spawner) && !be.bound_protocol((*bundle)->protocol))
                return std::unexpected("incompatible bound inventory component release");
            if (!shape.contains_y(pos.y) || !contracts::within_border(pos))
                return std::unexpected(be.loot ? "invalid loot chest position" : be.spawner ? "invalid spawner position" : be.bound_inventory() ? "invalid bound inventory position" : "invalid pending hopper position");
            required.insert(chunk_of(pos));
            if (sections.empty()) continue;
            if (indexes.empty())
                for (std::size_t i = 0; i < level.chunks.size(); ++i) indexes.emplace(level.chunks[i].pos, i);
            const auto index = indexes.find(chunk_of(pos));
            if (index == indexes.end())
                return std::unexpected(be.loot ? "missing loot chest column" : be.spawner ? "missing spawner column" : be.bound_inventory() ? "missing bound inventory column" : "missing hopper column");
            const auto& column = sections[k][index->second];
            const auto sy = static_cast<std::size_t>((pos.y - shape.min_y) >> 4);
            if (sy >= column.size() || !column[sy])
                return std::unexpected(be.loot ? "missing loot chest block" : be.spawner ? "missing spawner block" : be.bound_inventory() ? "missing bound inventory block" : "missing hopper block");
            const auto state = (*column[sy])[contracts::section_local_index(pos)];
            if (be.loot) {
                if (!state.is(be.kind) || (be.pot_sherds && !gameplay::is_decorated_pot(state)) ||
                    (be.loot.table == gameplay::DeferredLoot::Table::spawn_bonus_chest && state.variant() != 0))
                    return std::unexpected("missing loot container block");
            } else if (be.heart) {
                if (!gameplay::heart_block(state)) return std::unexpected("incompatible heart block");
            } else if (be.hive) {
                if (!gameplay::hive_block(state)) return std::unexpected("incompatible hive block");
            } else if (be.treasure) {
                if (!gameplay::brushable(state)) return std::unexpected("incompatible brushable block");
            } else if (be.trial) {
                if (!gameplay::trial_cell::matches(state, be.trial)) return std::unexpected("incompatible trial block");
            } else if (be.conduit) {
                if (!gameplay::conduit::block(state)) return std::unexpected("incompatible conduit block");
            } else if (be.editor) {
                if (!gameplay::editor_cell::matches(state, be.editor)) return std::unexpected("incompatible structure or jigsaw block");
            } else if (be.program) {
                if (!gameplay::command_cell::mode(state)) return std::unexpected("incompatible command block");
            } else if (be.gateway) {
                if (!gameplay::gateway::block(state)) return std::unexpected("incompatible end gateway block");
            } else if (be.catalyst) {
                if (!gameplay::catalyst::block(state)) return std::unexpected("incompatible catalyst block");
            } else if (be.shrieker) {
                if (!gameplay::vibration::shrieker(state)) return std::unexpected("incompatible shrieker block");
            } else if (be.sensor) {
                if (!gameplay::vibration::sensor(state) || gameplay::vibration::calibrated(state) != be.sensor->calibrated)
                    return std::unexpected("incompatible sensor block");
            } else if (be.sign) {
                if (!gameplay::is_sign(state) || gameplay::hanging_sign(state) != be.sign->hanging)
                    return std::unexpected("incompatible sign block");
            } else if (be.campfire) {
                if (!gameplay::is_campfire(state)) return std::unexpected("missing campfire block");
            } else if (be.pot_sherds) {
                if (!gameplay::is_decorated_pot(state)) return std::unexpected("missing decorated pot block");
            } else if (be.jukebox_ticks) {
                if (!gameplay::jukebox_matches(state, be)) return std::unexpected("missing jukebox block");
            } else if (be.spawner ? !gameplay::is_passive_spawner(state) : !state.is(gameplay::BlockType::hopper))
                return std::unexpected(be.loot ? "missing loot chest block" : be.spawner ? "missing spawner block" : be.bound_inventory() ? "missing bound inventory block" : "missing hopper block");
        }
        for (const auto& e : level.entities) {
            const gameplay::HostScope scope{**bundle, level.dimension, c.state.time, c.state.next_entity_id};
            bool needs_column{};
            if (const auto fault = gameplay::saved_fault(e, scope, needs_column)) return std::unexpected(std::string(*fault));
            if (!canonical_name(e.animal_name())) return std::unexpected("invalid animal name or release");
            if (e.kind == gameplay::EntityKind::arrow && !valid_arrow_data(e)) return std::unexpected("invalid player arrow history");
            if (e.kind == gameplay::EntityKind::firework_rocket && !valid_rocket_charge(e.rocket()))
                return std::unexpected("invalid player projectile history");
            if (needs_column) required.insert(chunk_of(contracts::block_of(e.position)));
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

// Ground mobs share target, contact and damage clocks.
// The kind-specific fields precede this suffix.
void encode_hostile_clocks(Writer& w, const gameplay::Entity& e, const auto& c) {
    const auto& a = c.activity;
    w.f32(c.yaw).f32(c.pitch).f32(c.head_yaw).f32(c.health)
        .u8(c.hurt_time).u8(c.death_time).u8(c.player_credit)
        .uuid({a.target.hi, a.target.lo}).f32(a.last_hit).u16(a.idle_ticks)
        .u8(a.attack_delay).u8(a.unseen).u8(a.search_delay).u8(a.waypoint).u16(a.arrow_fire)
        .i32(e.air).i32(e.frozen_ticks)
        .u8(static_cast<std::uint8_t>(e.contact.drag) | (e.contact.frost_modifier ? 4u : 0u));
    if (c.follow_bonus) w.f64(*c.follow_bonus);
}

void encode_creeper(Writer& w, const gameplay::Entity& e, const gameplay::CreeperPayload& c) {
    const auto flags = c.no_ai | (c.no_gravity << 1) | (c.persistent << 2) | (c.left_handed << 3) |
                       (c.silent << 4) | (c.invulnerable << 5) | (c.glowing << 6) | (c.powered << 7) |
                       (c.ignited << 8) | ((c.swell_dir == 1) << 9) | (c.follow_bonus.has_value() << 10);
    w.u16(static_cast<std::uint16_t>(flags)).u16(std::bit_cast<std::uint16_t>(c.fuse))
        .u16(c.swell).u8(c.explosion_radius);
    encode_hostile_clocks(w, e, c);
}

void encode_warden(Writer& out, const gameplay::WardenState& state) {
    out.u16(state.dig_cooldown).u16(state.sonic_cooldown).u16(state.sniff_cooldown)
        .u8(state.vibration_cooldown).u8(state.projectile_cooldown).u8(state.touch_cooldown)
        .u8(state.visible_anger).u8(std::to_underlying(state.action)).u8(state.action_ticks)
        .u8(state.disturbance_ticks);
    if (state.disturbance_ticks)
        out.i32(state.disturbance.x).i32(state.disturbance.y).i32(state.disturbance.z);
    out.u16(static_cast<std::uint16_t>(state.suspects.size()));
    for (const auto& s : state.suspects) out.uuid({s.uuid.high, s.uuid.low}).u8(s.anger);
    out.boolean(state.pending.has_value());
    if (const auto& pending = state.pending) {
        const auto& sig = pending->signal;
        out.u8(std::to_underlying(sig.event)).f64(sig.origin.x).f64(sig.origin.y).f64(sig.origin.z)
            .uuid({sig.source.high, sig.source.low}).uuid({sig.projectile_owner.high, sig.projectile_owner.low})
            .f32(pending->distance).i64(std::bit_cast<std::int64_t>(pending->tick)).u8(pending->delay);
    }
}

// Village profiles keep the displayed trade order and both prices.
// Inventory, job memories and the conversion clock are species-specific.
void encode_village(Writer& w, const gameplay::VillageState& v, bool infected) {
    const auto& p = v.profile;
    w.u8(std::to_underlying(p.data.type)).u8(std::to_underlying(p.data.job)).u8(p.data.level).i32(p.data.xp)
        .u8(static_cast<std::uint8_t>(p.offers.size()));
    for (const auto& offer : p.offers) {
        stack(w, offer.buy);
        stack(w, offer.second);
        stack(w, offer.sell);
        w.i32(offer.uses).i32(offer.max_uses).i32(offer.xp).i32(offer.demand).i32(offer.special_price)
            .f32(offer.price_multiplier).boolean(offer.reward);
    }
    w.u16(static_cast<std::uint16_t>(v.gossips.size()));
    for (const auto& entry : v.gossips)
        w.uuid({entry.target.hi, entry.target.lo}).u8(std::to_underlying(entry.type)).i32(entry.value);
    for (auto attribute : v.attributes) w.u8(attribute);
    const auto extra = static_cast<std::uint8_t>((v.mate.value != 0) | (v.stock_day.has_value() << 1) |
        (v.released_work << 2) | (v.returning_home << 3) | ((v.skipped_jobs != 0) << 4) |
        ((v.gift_delay != 0) << 5));
    w.u8(static_cast<std::uint8_t>(v.speed_attribute | (v.cooled << 1) | (v.empty_offers << 2) |
                                  (v.empty_gossips << 3) | (v.can_pick_up << 4) | (v.sleeping << 5) |
                                  ((v.attack_attribute != 0) << 6) | ((extra != 0) << 7)));
    if (extra) {
        w.u8(extra);
        if (v.mate.value) w.varlong(std::bit_cast<std::int64_t>(v.mate.value));
        if (v.stock_day) w.i64(*v.stock_day);
        if (v.skipped_jobs) w.u8(v.skipped_jobs);
        if (v.gift_delay) w.u16(v.gift_delay);
    }
    if (v.attack_attribute) w.u8(v.attack_attribute);
    if (infected) {
        w.i32(v.curing).uuid({v.healer.hi, v.healer.lo});
        return;
    }
    w.u8(static_cast<std::uint8_t>(v.inventory.size()));
    for (const auto& item : v.inventory) stack(w, item);
    for (const auto* point : {&v.home, &v.work, &v.meeting, &v.potential_job}) {
        w.boolean(point->has_value());
        if (*point) {
            w.u8(std::to_underlying((*point)->dimension));
            pos(w, (*point)->position);
        }
    }
    for (const auto& clock : {v.last_work, v.last_slept, v.last_woken}) {
        w.boolean(clock.has_value());
        if (clock) w.i64(*clock);
    }
    w.i64(v.restock).i64(v.decay).i32(v.age).i32(v.forced_age).u16(v.golem_delay).u16(v.panic)
        .u16(v.breeding).u16(v.assignment).u8(v.food).u8(v.restocks).u8(v.promotion).u8(v.refusal).u8(v.restored_hurt);
}

void encode_equipment(Writer& w, const gameplay::EquipmentState& a, contracts::GroundSpecies type) {
    const auto put = [&]<class T>(const T& x) {
        if constexpr (std::same_as<T, contracts::ItemStack>) stack(w, x);
        else if constexpr (std::same_as<T, contracts::PlayerKey>) w.uuid({x.hi, x.lo});
        else if constexpr (std::same_as<T, bool>) w.boolean(x);
        else if constexpr (std::same_as<T, std::uint8_t>) w.u8(x);
        else if constexpr (std::same_as<T, std::uint16_t>) w.u16(x);
        else if constexpr (std::same_as<T, std::uint32_t>) w.i32(std::bit_cast<std::int32_t>(x));
        else if constexpr (std::same_as<T, std::int32_t>) w.i32(x);
        else if constexpr (std::same_as<T, std::int64_t>) w.i64(x);
        else if constexpr (std::same_as<T, float>) w.f32(x);
        else if constexpr (std::same_as<T, double>) w.f64(x);
        else static_assert(false, "unknown equipment field");
        return true;
    };
    if (!contracts::equipment_record(a.profile, put)) throw std::invalid_argument("invalid equipment profile");
    if (!gameplay::aim_record(a.aim.read(), type, put)) throw std::invalid_argument("invalid aim record");
    if (std::holds_alternative<contracts::RaiderData>(a.profile.data)) {
        w.u8(a.casting).u8(a.warmup).u8(a.sight).u16(a.conjure).u16(a.secondary).u16(a.primary);
        put(a.last_blind);
        if (a.casting == 3 && a.warmup) put(a.wool_target);
    }
    for (std::size_t i = 0; i < a.rider_fields(); ++i) put(a.riders[i]);
    if (std::holds_alternative<contracts::HappyGhastData>(a.profile.data)) {
        w.u8(a.flight_delay).boolean(a.descending).boolean(a.standing_player).boolean(a.flight_goal.has_value());
        if (a.flight_goal) w.f64(a.flight_goal->x).f64(a.flight_goal->y).f64(a.flight_goal->z);
    }
    if (const auto* h = std::get_if<contracts::MountData>(&a.profile.data); h && contracts::llama_species(h->species)) {
        w.u8(a.spit_delay);
        if (a.spit_delay) w.uuid({a.spit_target.high, a.spit_target.low});
    }
    if (std::holds_alternative<contracts::AllayData>(a.profile.data)) {
        w.boolean(a.music.has_value());
        if (a.music) w.i32(a.music->x).i32(a.music->y).i32(a.music->z);
        w.boolean(a.note.has_value());
        if (a.note) {
            const auto& n = *a.note;
            const auto& s = n.signal;
            w.f64(s.origin.x).f64(s.origin.y).f64(s.origin.z).uuid({s.source.high, s.source.low})
                .i64(static_cast<std::int64_t>(n.tick)).f32(n.distance).u8(n.delay);
        }
    }
    w.u16(a.refuse);
    w.varlong(std::bit_cast<std::int64_t>(a.mate.value));
    w.u16(a.admire).u16(a.flee).u16(a.hunting_delay).u16(a.celebration)
        .u8(a.restored_hurt).u8(a.hit_window).u8(a.courtship).u8(a.graze).u8(a.rear)
        .u8(a.mouth).u8(a.dash).u8(a.jump).u8(a.charge)
        .boolean(a.cooled).boolean(a.dancing).boolean(a.charging).boolean(a.saddled_jump);
}
void encode_ground_mob(Writer& w, const gameplay::Entity& e, const gameplay::GroundMobPayload& c, bool pauses) {
    const auto flags = c.no_ai | (c.no_gravity << 1) | (c.persistent << 2) | (c.left_handed << 3) |
                       (c.silent << 4) | (c.invulnerable << 5) | (c.glowing << 6) | (c.player_created << 7) |
                       (c.follow_bonus.has_value() << 8) | ((c.victim != entity::Uuid{}) << 9);
    w.u16(static_cast<std::uint16_t>(flags));
    if (flags & 512) w.uuid({c.victim.high, c.victim.low});
    if (e.fire_mob()) {
        const auto& a = c.airborne();
        w.u8(static_cast<std::uint8_t>(a.restored_hurt | (a.speed_attribute << 4) | (a.cooled << 5)));
    }
    if (e.kind == gameplay::EntityKind::silverfish) w.u8(c.wake_ticks);
    else if (gameplay::equipped_kind(e.kind)) {
        const auto& gear = c.equipped();
        encode_equipment(w, gear, gameplay::ground_species(e.kind));
        if (e.kind == gameplay::EntityKind::wandering_trader) {
            encode_village(w, gear.market.read(), false);
            w.u8(gear.drink);
        }
        if (e.kind == gameplay::EntityKind::strider)
            w.u16(gear.boost).u16(gear.remaining).boolean(gear.shivering);
        if (e.kind == gameplay::EntityKind::piglin || e.kind == gameplay::EntityKind::piglin_brute) {
            w.u16(c.anger_time);
            if (c.anger_time) w.uuid({c.angry_at.hi, c.angry_at.lo});
        }
        if (e.kind == gameplay::EntityKind::skeleton_horse)
            w.varlong(std::bit_cast<std::int64_t>(gear.jockey.value)).u8(c.spawn_guard);
        if (e.kind == gameplay::EntityKind::ravager) w.varlong(std::bit_cast<std::int64_t>(gear.jockey.value));
        if (e.kind == gameplay::EntityKind::piglin || (pauses && raider_rests(e.kind))) w.u8(gear.shot_delay);
        else if (gear.shot_delay) throw std::invalid_argument("unmarked raider pause");
        if (e.kind == gameplay::EntityKind::piglin || e.kind == gameplay::EntityKind::hoglin) {
            w.u8(gear.repellent_ticks).boolean(gear.repellent.has_value());
            if (gear.repellent) w.i32(gear.repellent->x).i32(gear.repellent->y).i32(gear.repellent->z);
        }
    }
    else if (e.kind == gameplay::EntityKind::villager) encode_village(w, c.villager(), false);
    else if (e.kind == gameplay::EntityKind::breeze) {
        const auto& a = c.breeze();
        w.u8(static_cast<std::uint8_t>(a.restored_hurt | (a.speed_attribute << 4) | (a.cooled << 5) |
                                      (a.landing.has_value() << 6) | (a.reversed_attributes << 7)))
            .u16(a.jump_cooldown).u8(a.shoot).u8(a.charging).u8(a.recovering).u8(a.shoot_cooldown)
            .u8(a.inhaling).u8(a.sliding);
        if (a.landing) w.i32(a.landing->x).i32(a.landing->y).i32(a.landing->z);
    }
    else if (e.kind == gameplay::EntityKind::witch) {
        const auto& a = c.witch();
        w.u8(static_cast<std::uint8_t>(a.restored_hurt | (a.speed_attribute << 4) | (a.cooled << 5) |
                                      (a.can_join_raid << 6)))
            .u8(std::to_underlying(a.drink)).u8(a.remaining).u8(a.next_throw).u8(a.seen);
    } else if (e.kind == gameplay::EntityKind::cat) {
        const auto& a = c.cat();
        const auto& p = a.profile;
        const auto flags = p.sitting | (p.owner.has_value() << 1) | (p.love_cause.has_value() << 2) |
            (a.sitting_pose << 3) | (a.crouching << 4) | (a.sprinting << 5) | ((a.mate != entity::Uuid{}) << 6);
        w.u8(static_cast<std::uint8_t>(a.restored_hurt | (a.speed_attribute << 4) | (a.cooled << 5)))
            .u8(std::to_underlying(p.variant)).u8(p.collar).u8(static_cast<std::uint8_t>(flags))
            .i32(p.age).i32(p.forced_age).u16(p.in_love)
            .u8(a.courtship).u8(a.follow_delay).u8(a.flee_ticks);
        if (p.owner) w.uuid({p.owner->hi, p.owner->lo});
        if (p.love_cause) w.uuid({p.love_cause->hi, p.love_cause->lo});
        if (flags & 64) w.uuid({a.mate.high, a.mate.low});
    }
    else if (e.kind == gameplay::EntityKind::blaze) {
        const auto& a = c.airborne();
        w.u8(a.volley).u8(a.next_shot).u8(a.height_delay).f32(a.height_offset);
    } else if (e.kind == gameplay::EntityKind::ghast) {
        const auto& a = c.airborne();
        w.u8(a.power).u8(std::bit_cast<std::uint8_t>(a.charge)).u8(a.move_delay).boolean(a.destination.has_value());
        if (a.destination) w.f64(a.destination->x).f64(a.destination->y).f64(a.destination->z);
    }
    else if (e.kind == gameplay::EntityKind::warden) encode_warden(w, c.warden.read());
    else if (e.slime_family()) {
        w.u8(static_cast<std::uint8_t>(c.slime.size | (c.slime.was_on_ground << 7)))
            .u8(c.slime.jump_delay).u8(c.slime.turn_delay);
    }
    else {
        w.u16(c.anger_time);
        if (c.anger_time) w.uuid({c.angry_at.hi, c.angry_at.lo});
    }
    if (e.kind == gameplay::EntityKind::enderman) {
        const auto& state = c.enderman;
        w.i32(static_cast<std::int32_t>(state.carried.raw())).u8(state.gaze_ticks).u8(state.chase_ticks)
            .u8(static_cast<std::uint8_t>(state.stared | (state.aggressive << 1) | (state.restored_hurt << 2)));
    }
    encode_hostile_clocks(w, e, c);
}

void encode_spider(Writer& w, const gameplay::Entity& e, const gameplay::SpiderPayload& c) {
    const auto flags = c.no_ai | (c.no_gravity << 1) | (c.persistent << 2) | (c.left_handed << 3) |
                       (c.silent << 4) | (c.invulnerable << 5) | (c.glowing << 6) | (c.climbing << 7) |
                       (c.follow_bonus.has_value() << 8);
    w.u16(static_cast<std::uint16_t>(flags));
    encode_hostile_clocks(w, e, c);
}

void encode_fish(Writer& w, const gameplay::Entity& e, const gameplay::FishPayload& f) {
    const auto flags = (f.from_bucket ? 1 : 0) | (f.no_ai ? 2 : 0) | (f.no_gravity ? 4 : 0) |
        (f.persistent ? 8 : 0) | (f.left_handed ? 16 : 0) | (f.silent ? 32 : 0) |
        (f.invulnerable ? 64 : 0) | (f.glowing ? 128 : 0);
    w.u8(static_cast<std::uint8_t>(flags)).f32(f.yaw).f32(f.pitch).f32(f.head_yaw)
        .f32(f.health).f32(f.last_hit).u16(std::bit_cast<std::uint16_t>(f.fire)).u16(f.idle_ticks)
        .u8(f.hurt_time).u8(f.death_time).u8(f.player_credit).u8(f.restored_hurt)
        .i32(e.air).i32(e.frozen_ticks)
        .u8(static_cast<std::uint8_t>(e.contact.drag) | (e.contact.frost_modifier ? 4u : 0u) |
            (f.speed_attribute ? 8u : 0u) | (f.zero_chances ? 16u : 0u));
    if (e.kind == gameplay::EntityKind::salmon || e.kind == gameplay::EntityKind::tropical_fish)
        w.i32(f.variant);
    if (e.kind == gameplay::EntityKind::pufferfish)
        w.u8(f.puff).u8(f.inflate_ticks).u8(f.deflate_ticks);
    w.boolean(f.follow_bonus.has_value());
    if (f.follow_bonus) w.f64(*f.follow_bonus);
}

void encode_swimming(Writer& w, const gameplay::FishActivity& m) {
    w.boolean(m.present());
    if (!m.present()) return;
    w.varlong(static_cast<std::int64_t>(m.leader.value));
    pos(w, m.target);
    pos(w, m.waypoint);
    w.f32(m.speed).u8(static_cast<std::uint8_t>(m.goal)).u8(m.path_ticks).u8(m.repath_ticks).u8(m.school_delay);
}

void encode_undead(Writer& w, const gameplay::Entity& e) {
    const auto& z = e.undead();
    const auto subtype = e.skeleton_family() ? static_cast<int>(e.skeleton().sheared)
                                             : e.zombie().baby | (e.zombie().can_break_doors << 6);
    const auto flags = subtype | (z.no_ai << 1) | (z.no_gravity << 2) | (z.persistent << 3) |
                       (z.left_handed << 4) | (z.can_pick_up_loot << 5) | (z.aggressive << 7);
    const auto& a = z.activity;
    w.u8(static_cast<std::uint8_t>(flags)).f32(z.yaw).f32(z.pitch).f32(z.head_yaw).f32(z.health);
    if (e.kind == gameplay::EntityKind::zombie || e.kind == gameplay::EntityKind::husk)
        w.i32(e.zombie().in_water_time).i32(e.zombie().conversion_time);
    if (e.kind == gameplay::EntityKind::skeleton) w.i32(e.skeleton().in_snow_time).i32(e.skeleton().conversion_time);
    w.u8(z.hurt_time).u8(z.death_time).u8(z.player_credit).u8(z.restored_hurt)
        .uuid({a.target.hi, a.target.lo}).f32(a.last_hit).u16(a.idle_ticks)
        .u8(a.attack_delay).u8(a.unseen).u8(a.search_delay).u8(a.waypoint).u16(a.arrow_fire)
        .i32(e.air).i32(e.frozen_ticks)
        .u8(static_cast<std::uint8_t>(e.contact.drag) | (e.contact.frost_modifier ? 4u : 0u));
    if (!z.loadout.present()) {
        w.u8(0);
        return;
    }
    const auto& p = z.loadout.get();
    std::uint8_t equipment{}, chances{};
    for (std::size_t i = 0; i < p.equipment.size(); ++i) {
        const auto bit = static_cast<std::uint8_t>(1u << i);
        if (p.equipment[i].item) equipment |= bit;
        if (p.drop_chances[i]) chances |= bit;
    }
    const auto ranged = e.skeleton_family()
        ? e.skeleton().draw || e.skeleton().shot_delay || e.skeleton().sight_ticks
        : e.zombie().throw_delay || e.zombie().sight_ticks;
    const auto profile = (equipment ? 1u : 0u) | (chances ? 2u : 0u) | (p.follow_bonus ? 4u : 0u) |
                         (p.knockback_bonus ? 8u : 0u) | (p.reinforcements ? 16u : 0u) |
                         (ranged ? 32u : 0u);
    w.u8(static_cast<std::uint8_t>(profile));
    if (equipment) {
        w.u8(equipment);
        for (const auto& item : p.equipment) if (item.item) stack(w, item);
    }
    if (chances) {
        w.u8(chances);
        for (const auto chance : p.drop_chances) if (chance) w.f32(chance);
    }
    if (p.follow_bonus) w.f64(*p.follow_bonus);
    if (p.knockback_bonus) w.f64(*p.knockback_bonus);
    if (p.reinforcements) w.f64(*p.reinforcements);
    if (ranged) {
        if (e.skeleton_family()) w.u8(e.skeleton().draw).u8(e.skeleton().shot_delay).u8(e.skeleton().sight_ticks);
        else w.u8(e.drowned().throw_delay).u8(e.drowned().sight_ticks);
    }
}

void encode_tags(Writer& w, const gameplay::EntityTags& tags) {
    w.varint(static_cast<std::int32_t>(tags.values().size()));
    for (const auto& name : tags.values()) w.string(name, gameplay::EntityTags::max_string);
}

void encode_riders(Writer& w, const gameplay::RiderList& list) {
    w.u8(static_cast<std::uint8_t>(list.seats.size()));
    for (const auto& seat : list.seats) {
        const bool user = seat.player != contracts::PlayerKey{};
        w.boolean(user).i64(std::bit_cast<std::int64_t>(user ? seat.player.hi : seat.creature.value));
        if (user) w.i64(std::bit_cast<std::int64_t>(seat.player.lo));
    }
}

void write_attributes(Writer& w, const contracts::SavedAttributes& saved) {
    w.u8(static_cast<std::uint8_t>(saved.entries().size()));
    for (const auto& entry : saved.entries()) {
        w.u8(std::to_underlying(entry.key)).u8(entry.base.has_value());
        if (entry.base) w.f64(*entry.base);
        w.u8(static_cast<std::uint8_t>(entry.modifiers.size()));
        for (const auto& m : entry.modifiers)
            w.string(m.id, contracts::SavedAttributes::max_id).f64(m.amount)
                .u8(static_cast<std::uint8_t>(std::to_underlying(m.operation) | (m.derived ? 4 : 0)));
    }
}

void write_locator(Writer& w, const contracts::LocatorSettings& s) {
    w.u8((s.icon.color ? 1 : 0) | (s.icon.style.empty() ? 0 : 2) | (s.transmit ? 4 : 0) | (s.receive ? 8 : 0));
    if (s.icon.color) w.i32(*s.icon.color);
    if (!s.icon.style.empty()) w.string(s.icon.style, contracts::max_storage_id_bytes);
    if (s.transmit) w.f64(*s.transmit);
    if (s.receive) w.f64(*s.receive);
}

void write_footsteps(Writer& w, const gameplay::FootstepState& s) {
    if (!s.valid()) throw std::invalid_argument("invalid footstep state");
    w.boolean(s.active());
    if (!s.active()) return;
    pos(w, s.cell);
    w.u8(s.frost).u8(s.soul).boolean(s.traction);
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
        if (format.leashes) {
            const auto& link = fields.leash;
            if (!link) w.u8(0);
            else {
                if (!link->valid() || !e.leash_body() || (e.uuid != entity::Uuid{} && e.uuid == link->holder))
                    throw std::invalid_argument("invalid leash");
                w.u8((link->fence ? 2 : 1) | (link->home ? 4 : 0));
                if (link->fence) {
                    pos(w, *link->fence);
                    w.u8(link->fence_age);
                } else {
                    w.uuid({link->holder.high, link->holder.low});
                    w.u8(link->missing);
                }
                if (link->home) pos(w, *link->home);
            }
        } else if (fields.leash) throw std::invalid_argument("unmarked leash");
        if (format.creature_attributes) {
            write_attributes(w, fields.attributes);
            if (!fields.attributes.empty()) w.f32(fields.raised_health);
        } else if (!fields.attributes.empty() || fields.raised_health != 0.f) throw std::invalid_argument("unmarked attributes");
        if (fields.fishing && (!format.fishing || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked fishing line");
        if (fields.eye && (!format.seeker_eyes || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked eye");
        if (fields.exhibit && (!format.exhibitions || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked exhibit");
        if (fields.hanging && (!format.wall_objects || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked hanging entity");
        if (fields.fangs && (!format.fangs || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked evoker fangs");
        if (fields.ominous_item && (!format.ominous_items || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked ominous item");
        if (fields.area_cloud && (!format.clouds || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked cloud");
        const bool marked = detail::species_marker(e.kind).in(format);
        if (fields.mob && (!marked || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked ground mob");
        if (fields.spider && (!marked || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked spider");
        if (fields.creeper && (!marked || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked creeper");
        if (fields.fish && (!marked || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked fish");
        if (fields.skeleton && (!marked || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked skeleton");
        if (fields.zombie && (!marked || !format.valid() || !e.seeded || !valid_moving_record(e)))
            throw std::invalid_argument("invalid or unmarked zombie");
        const bool inline_environment = e.undead_family() || e.fish_family() || fields.creeper.has_value() || fields.spider.has_value() || fields.mob.has_value();
        if (!inline_environment && e.contact.present() && (!format.creature_contact || (!fields.animal && !fields.endermite) ||
                                    !e.contact.valid(e.frozen_ticks)))
            throw std::invalid_argument("unmarked or invalid creature contact");
        if (!inline_environment && e.frozen_ticks && (!format.creature_frost || (!fields.animal && !fields.endermite)))
            throw std::invalid_argument("unmarked creature frost");
        if (!inline_environment && e.air != gameplay::damage::max_air && (!format.creature_air || (!fields.animal && !fields.endermite)))
            throw std::invalid_argument("unmarked creature air");
        stack(w, fields.stack);
        w.varint(fields.age).varlong(static_cast<std::int64_t>(e.last_tick));
        w.boolean(e.on_ground);
        if (format.voices) w.varlong(static_cast<std::int64_t>(e.voice));
        else if (e.voice) throw std::invalid_argument("unmarked creature voice");
        if (const auto& visit = e.egg_visit; format.egg_visits) {
            if (!visit.valid() || (visit.stage != gameplay::EggVisit::Stage::none && !tramples_eggs(e.kind))) throw std::invalid_argument("invalid egg visit");
            w.u8(std::to_underlying(visit.stage));
            if (visit.stage == gameplay::EggVisit::Stage::waiting) w.u16(visit.turns);
            else if (visit.stage != gameplay::EggVisit::Stage::none) {
                pos(w, visit.nest);
                if (visit.stage == gameplay::EggVisit::Stage::going) w.u16(visit.turns);
                w.u8(visit.steps);
            }
        } else if (visit.stage != gameplay::EggVisit::Stage::none) throw std::invalid_argument("unmarked egg visit");
        if (const auto victim = hunted(e); format.creature_targets && keeps_target(e.kind)) {
            w.boolean(victim != entity::Uuid{});
            if (victim != entity::Uuid{}) w.uuid({victim.high, victim.low});
        } else if (victim != entity::Uuid{}) throw std::invalid_argument("unmarked creature target");
        if (const auto m = doors_in_mind(e); format.open_doors && keeps_doors(e.kind)) encode_doors(w, m);
        else if (!m.empty()) throw std::invalid_argument("unmarked door in mind");
        if (format.walk_effects) write_footsteps(w, e.footsteps);
        if (format.locator) write_locator(w, e.locator.read());
        if (format.command_tags) encode_tags(w, e.labels);
        if (format.rider_lists) encode_riders(w, e.aboard.read());
        else if (!e.aboard.read().seats.empty()) throw std::invalid_argument("unmarked riders");
        if (format.entity_extras) w.u8(e.extras.read().flags);
        else if (e.extras.read().active()) throw std::invalid_argument("unmarked entity extras");
        w.u16(fields.pickup_delay);
        w.varlong(static_cast<std::int64_t>(e.returns));
        w.i32(static_cast<std::int32_t>(fields.carried.raw())).varlong(static_cast<std::int64_t>(fields.fall_time));
        if (e.kind == gameplay::EntityKind::falling_block) {
            if (format.excavations) w.boolean(fields.cancel_drop).boolean(fields.drop_item);
            else if (fields.cancel_drop || !fields.drop_item) throw std::invalid_argument("unmarked falling policy");
        }
        w.varint(fields.fuse);
        if (e.kind == gameplay::EntityKind::primed_tnt && format.tnt_lighters) w.uuid({fields.lit_by.high, fields.lit_by.low});
        else if (fields.lit_by != entity::Uuid{}) throw std::invalid_argument("unmarked TNT lighter");
        w.varint(fields.health);
        w.boolean(fields.in_ground).varint(fields.life).varint(fields.fire);
        w.u8(fields.variant).u8(fields.status).f64(fields.last_dy).boolean(fields.in_water);
        w.varlong(static_cast<std::int64_t>(e.piston_tick)).f64(e.piston_push.x).f64(e.piston_push.y).f64(e.piston_push.z);
        if ((e.in_transit() && !format.transit) || !e.valid_transit() ||
            (e.contact_kind != gameplay::PortalContactKind::unrecorded && !format.portal_kinds))
            throw std::invalid_argument("invalid gateway transit");
        if (format.transit) {
            w.u16(e.gateway_wait).boolean(e.gateway_cell.has_value());
            if (e.gateway_cell) pos(w, *e.gateway_cell);
            if (e.gateway_cell && format.portal_kinds) w.u8(std::to_underlying(e.contact_kind));
        }
        if (!e.place.valid() || (e.place.moved() && !format.section_places)) throw std::invalid_argument("invalid section place");
        if (format.section_places) {
            w.varlong(static_cast<std::int64_t>(e.place.tick));
            if (e.place.moved()) w.varlong(static_cast<std::int64_t>(e.place.last)).varint(static_cast<std::int32_t>(e.place.turn));
        }
        w.f32(fields.yaw).boolean(fields.flipped);
        if (e.kind == gameplay::EntityKind::minecart && format.cart_pitch) w.f32(fields.cart_pitch);
        if (e.kind == gameplay::EntityKind::minecart && format.rail_seats) {
            if (!e.minecart().valid_seat()) throw std::invalid_argument("invalid minecart seat");
            const auto& seat = fields.ride.seats[0];
            if (seat.player != contracts::PlayerKey{})
                w.u8(1 | (fields.cart_input << 2)).i64(std::bit_cast<std::int64_t>(seat.player.hi))
                    .i64(std::bit_cast<std::int64_t>(seat.player.lo));
            else if (seat.creature.value) w.u8(2).i64(std::bit_cast<std::int64_t>(seat.creature.value));
            else w.u8(0);
        }
        const bool boat = e.kind == gameplay::EntityKind::boat;
        if (boat) {
            if (format.boat_hulls) {
                const auto& h = fields.hull;
                w.f32(h.pitch).u8((h.invulnerable ? 1 : 0) | (h.silent ? 2 : 0) |
                                  (h.glowing ? 4 : 0) | (h.no_gravity ? 8 : 0) |
                                  (h.name_visible ? 16 : 0) | (h.fresh_fire ? 32 : 0));
            } else if (e.boat().extended()) throw std::invalid_argument("unmarked boat fittings");
            const auto& ride = fields.ride;
            if (format.boat_rides) {
                w.u8(ride.paddles).u8(ride.submerged).u8(ride.strokes[0]).u8(ride.strokes[1]);
                for (const auto& seat : ride.seats) {
                    if (seat.player != contracts::PlayerKey{}) {
                        w.u8(1).i64(std::bit_cast<std::int64_t>(seat.player.hi))
                               .i64(std::bit_cast<std::int64_t>(seat.player.lo));
                    } else if (seat.creature.value) w.u8(2).i64(std::bit_cast<std::int64_t>(seat.creature.value));
                    else w.u8(0);
                }
            } else if (ride.active()) throw std::invalid_argument("unmarked boat ride");
        }
        const bool supplies = (format.minecarts && e.kind == gameplay::EntityKind::minecart) ||
                              (format.boat_hulls && boat);
        if (fields.cart && (!supplies ||
                            !fields.cart->valid() || !canonical_name(fields.cart->name)))
            throw std::invalid_argument("invalid or unmarked minecart");
        if (supplies) {
            if (const auto& cart = fields.cart) {
                w.u8(static_cast<std::uint8_t>(std::to_underlying(cart->type) + 1))
                    .boolean(cart->disabled).boolean(cart->reversed).u8(cart->hurt).f32(cart->damage);
                w.boolean(!cart->name.empty());
                if (!cart->name.empty()) w.varint(cart->name.protocol()).prefixed_bytes(cart->name.added().front().value);
                for (const auto& item : cart->slots) stack(w, item);
                if (cart->loot && !format.cart_loot) throw std::invalid_argument("unmarked vehicle loot");
                if (format.cart_loot && !cart->slots.empty()) {
                    w.boolean(bool(cart->loot));
                    if (cart->loot) w.string(cart->loot.key,contracts::max_storage_id_bytes).i64(cart->loot.seed);
                }
                if (cart->cage && ((cart->cage->mob == contracts::SpawnerMob::blaze && !format.blazes) ||
                                   (cart->cage->mob == contracts::SpawnerMob::ghast && !format.ghasts) ||
                                   (cart->cage->mob == contracts::SpawnerMob::witch && !format.witches) ||
                                   (cart->cage->mob == contracts::SpawnerMob::cat && !format.cats) ||
                                   (equipment_marker(cart->cage->mob) & ~format.equipment) ||
                                   (cart->cage->mob == contracts::SpawnerMob::breeze && !format.breezes) ||
                                   (cart->cage->mob == contracts::SpawnerMob::villager && !format.villagers) ||
                                   (cart->cage->mob == contracts::SpawnerMob::zombie_villager && !format.infected)))
                    throw std::invalid_argument("unmarked creature spawner cart");
                if (const auto& cage = cart->cage)
                    w.u8(cage->code()).i16(cage->delay).i16(cage->min_delay).i16(cage->max_delay)
                        .i16(cage->count).i16(cage->nearby).i16(cage->activation_range).i16(cage->spawn_range);
                if (const auto* drive = std::get_if<contracts::FurnaceCart>(&cart->device)) {
                    if (!format.cart_devices) throw std::invalid_argument("unmarked furnace cart");
                    w.i16(drive->fuel).f64(drive->push_x).f64(drive->push_z).boolean(drive->burning).f64(drive->push_y);
                } else if (const auto* bomb = std::get_if<contracts::ExplosiveCart>(&cart->device)) {
                    if (!format.cart_devices) throw std::invalid_argument("unmarked TNT cart");
                    w.i32(bomb->fuse).f32(bomb->power).f32(bomb->speed_factor);
                } else if (const auto* card = std::get_if<contracts::CommandCart>(&cart->device)) {
                    if (!format.command_carts) throw std::invalid_argument("unmarked command cart");
                    w.u8(card->wait);
                    write_program(w, *card->program);
                }
            } else w.u8(0);
        }
        w.f64(e.fall_distance);
        w.varint(fields.experience).varint(fields.orbs);
        w.boolean(e.seeded).i64(static_cast<std::int64_t>(e.own_random));
        if (const auto& line = fields.fishing) {
            w.i64(static_cast<std::int64_t>(line->owner.hi)).i64(static_cast<std::int64_t>(line->owner.lo))
                .i64(static_cast<std::int64_t>(line->target_player.hi))
                .i64(static_cast<std::int64_t>(line->target_player.lo))
                .i64(static_cast<std::int64_t>(line->target.value))
                .f32(line->yaw).f32(line->pitch).f32(line->angle)
                .u16(line->wait).u16(line->approach).u16(line->nibble).u16(line->ground_ticks)
                .u8(line->out_of_water).u8(line->luck).u8(line->lure).u8(static_cast<std::uint8_t>(line->state))
                .boolean(line->open_water).u8((line->left_owner ? 1 : 0) | (line->submerged ? 2 : 0));
        }
        if (const auto& o = fields.eye) {
            stack(w,o->item);
            w.f64(o->aim.x).f64(o->aim.y).f64(o->aim.z).f32(o->yaw).f32(o->pitch)
                .u8(o->silent | (o->invulnerable << 1) | (o->no_gravity << 2) | (o->glowing << 3) |
                    (o->survives << 4) | (o->guided << 5));
            encode_tags(w,o->tags);
        }
        if (const auto& j = fields.exhibit) {
            w.prefixed_bytes(j->object.encode());
            stack(w,j->object.item);
            encode_tags(w,j->tags);
        }
        if (const auto& j = fields.hanging) {
            const auto& d = j->object;
            pos(w,d.cell);
            w.u8(std::to_underlying(d.face)).u8(d.variant).u8(d.rotation).u8(d.flags()).f32(d.chance)
             .u8(j->support_ticks);
            stack(w,d.item);
            encode_tags(w,j->tags);
        }
        if (const auto& j = fields.fangs) {
            w.uuid({j->owner.high, j->owner.low}).i32(j->warmup).u8(j->active).f32(j->yaw).f32(j->pitch)
                .u8((j->silent ? 1 : 0) | (j->invulnerable ? 2 : 0) | (j->no_gravity ? 4 : 0) | (j->glowing ? 8 : 0));
            encode_tags(w, j->tags);
        }
        if (const auto& o = fields.ominous_item) {
            stack(w, o->item);
            w.i64(o->after).f32(o->yaw).f32(o->pitch)
                .u8((o->silent ? 1 : 0) | (o->invulnerable ? 2 : 0) | (o->no_gravity ? 4 : 0) | (o->glowing ? 8 : 0));
            encode_tags(w, o->tags);
        }
        if (const auto& cloud = fields.area_cloud) {
            if (format.lingering_clouds) w.boolean(cloud->lingering());
            else if (cloud->lingering()) throw std::invalid_argument("unmarked lingering cloud");
            if (format.fireballs) w.u8(std::to_underlying(cloud->dragon_mode));
            w.u16(cloud->age).f32(cloud->radius);
            if (cloud->lingering()) {
                const auto& data = cloud->potion.read();
                stack(w, data.potion);
                w.uuid({data.owner.hi, data.owner.lo}).i32(std::bit_cast<std::int32_t>(data.color))
                    .u8(static_cast<std::uint8_t>(cloud->victims.size()));
            } else if (cloud->dragon_breath()) {
                if (!format.fireballs) throw std::invalid_argument("unmarked dragon breath");
                w.uuid({cloud->dragon_owner.high, cloud->dragon_owner.low})
                    .u16(static_cast<std::uint16_t>(cloud->victims.size()));
            } else {
                encode_effects(w, cloud->effects);
                w.u8(static_cast<std::uint8_t>(cloud->victims.size()));
            }
            for (const auto& v : cloud->victims)
                w.boolean(v.player).i64(static_cast<std::int64_t>(v.high)).i64(static_cast<std::int64_t>(v.low))
                    .u16(v.until);
        }
        if (fields.mob) encode_ground_mob(w, e, *fields.mob, format.raider_pauses);
        if (fields.spider) encode_spider(w, e, *fields.spider);
        if (fields.creeper) encode_creeper(w, e, *fields.creeper);
        if (fields.fish) {
            encode_fish(w, e, *fields.fish);
            if (format.fish_activity) encode_swimming(w, fields.fish->activity);
            else if (fields.fish->activity.present()) throw std::invalid_argument("unmarked fish activity");
        }
        if (e.undead_family() && format.undead_archive && e.kind != gameplay::EntityKind::zombie_villager) {
            const auto& body = e.undead();
            w.boolean(body.cooled);
            if (e.kind == gameplay::EntityKind::skeleton) w.u8(body.spawn_guard);
            for (auto id : body.attributes) {
                w.u8(id);
                if (!id) break;
            }
        }
        if (e.undead_family()) encode_undead(w, e);
        if (fields.infected) encode_village(w, e.resident(), true);
        if (const auto& p = fields.piglin) {
            if (!p->valid()) throw std::invalid_argument("invalid piglin anger");
            // A calm mob costs one byte and has no remembered player.
            const auto flags = (p->anger_time || p->pending ? 1 : 0) | (p->pending ? 2 : 0) | (p->angry_speed ? 4 : 0);
            w.u8(static_cast<std::uint8_t>(flags));
            if (flags) w.uuid({p->angry_at.hi, p->angry_at.lo}).i32(p->anger_time).u8(p->sound_delay).u8(p->alert_delay);
        }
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
        if (const auto& f = fields.fireball) {
            if (!((e.kind == gameplay::EntityKind::shulker_bullet || e.kind == gameplay::EntityKind::wither_skull) ?
                  format.guided : e.kind == gameplay::EntityKind::llama_spit ? format.llama_spit :
                  e.wind_charge() ? format.wind_charges : format.fireballs) ||
                !format.valid() || !e.seeded || !valid_moving_record(e))
                throw std::invalid_argument("invalid or unmarked fireball");
            w.uuid({f->owner.high, f->owner.low}).f64(f->acceleration)
                .f32(f->yaw).f32(f->pitch).i16(f->fire)
                .u8(static_cast<std::uint8_t>(f->launched | f->left_owner << 1 | f->in_water << 2 |
                                               f->silent << 3 | f->invulnerable << 4 | f->no_gravity << 5 | f->glowing << 6));
            if (e.kind == gameplay::EntityKind::fireball || e.kind == gameplay::EntityKind::wither_skull) w.u8(f->power);
            if (e.kind == gameplay::EntityKind::shulker_bullet) {
                const auto& g = f->guidance.read();
                w.uuid({g.target.hi, g.target.lo}).u8(g.direction).i32(g.steps);
                w.f64(g.delta.x).f64(g.delta.y).f64(g.delta.z);
            }
            if (e.fireball_family() && e.kind != gameplay::EntityKind::dragon_fireball) stack(w, f->item);
            encode_tags(w, f->tags);
        }
        if (const auto& record = fields.dragon) {
            const auto& dragon = record->read();
            if (!format.dragons || !format.valid() || !e.seeded || !valid_moving_record(e) || !dragon.valid())
                throw std::invalid_argument("invalid or unmarked dragon");
            gameplay::DragonState::visit(dragon, [&]<class T>(T value) {
                if constexpr (std::is_same_v<T, float>) w.f32(value);
                else if constexpr (std::is_same_v<T, double>) w.f64(value);
                else if constexpr (std::is_same_v<T, std::uint64_t>) w.i64(std::bit_cast<std::int64_t>(value));
                else if constexpr (std::is_same_v<T, std::uint16_t>) w.u16(value);
                else if constexpr (std::is_same_v<T, std::int32_t>) w.i32(value);
                else {
                    static_assert(sizeof(T) == 1);
                    w.u8(static_cast<std::uint8_t>(value));
                }
                return true;
            });
        }
        if (const auto& gem = fields.crystal) {
            if (!format.end_crystals || !format.valid() || !e.seeded || !valid_moving_record(e) || !gem->valid())
                throw std::invalid_argument("invalid or unmarked End crystal");
            w.f32(gem->yaw).f32(gem->pitch).u8((gem->bottom ? 1 : 0) | (gem->invulnerable ? 2 : 0) |
                                              (gem->beam ? 4 : 0));
            if (gem->beam) w.i32(gem->beam->x).i32(gem->beam->y).i32(gem->beam->z);
        }
        if (const auto& bolt = fields.lightning) {
            if (!format.lightning || !format.valid() || !e.seeded || !valid_moving_record(e) ||
                e.velocity != contracts::Vec3{} || (e.tick_count && bolt->life == 2))
                throw std::invalid_argument("invalid or unmarked lightning");
            w.f32(bolt->yaw).u8(static_cast<std::uint8_t>(bolt->life + 9)).u8(bolt->flashes);
            if (format.visual_bolt) w.boolean(bolt->visual);
        }
        if (fields.trident) {
            if (!format.tridents || !format.valid() || !e.seeded || !valid_moving_record(e))
                throw std::invalid_argument("invalid or unmarked trident");
            const auto& t = *fields.trident;
            const bool mob = t.mob_owner != entity::Uuid{};
            const bool impact = t.last_impact != gameplay::BlockState{};
            const auto tags = t.tags.values();
            const auto extra = (t.ownerless ? 1U : 0U) | (tags.empty() ? 0U : 2U);
            const auto flags = (t.left_owner ? 1U : 0U) | (t.launched ? 2U : 0U) | (t.in_ground ? 4U : 0U) |
                               (t.dealt_damage ? 8U : 0U) | (t.returning ? 16U : 0U) | (impact ? 32U : 0U) |
                               (mob ? 64U : 0U) | (extra ? 128U : 0U);
            w.u8(static_cast<std::uint8_t>(flags));
            if (extra) w.u8(static_cast<std::uint8_t>(extra));
            if (mob) w.uuid({t.mob_owner.high, t.mob_owner.low});
            else if (!t.ownerless) w.uuid({t.owner.hi, t.owner.lo});
            w.f32(t.yaw).f32(t.pitch).i16(static_cast<std::int16_t>(t.life)).i16(static_cast<std::int16_t>(t.fire))
                .u8(t.shake).u8(t.pickup).u8(t.embedded_ticks);
            stack(w, t.projectile);
            if (impact) w.i32(static_cast<std::int32_t>(t.last_impact.raw()));
            if (!tags.empty()) encode_tags(w, t.tags);
        }
        if (fields.mob) {
            if (format.projectile_tags) encode_tags(w, fields.mob->tags);
            else if (!fields.mob->tags.values().empty()) throw std::invalid_argument("unmarked ground mob tags");
        }
        if (fields.spider) {
            if (format.projectile_tags) encode_tags(w, fields.spider->tags);
            else if (!fields.spider->tags.values().empty()) throw std::invalid_argument("unmarked spider tags");
        }
        if (fields.creeper) {
            if (format.projectile_tags) encode_tags(w, fields.creeper->tags);
            else if (!fields.creeper->tags.values().empty()) throw std::invalid_argument("unmarked creeper tags");
        }
        if (fields.fish) {
            if (format.projectile_tags) encode_tags(w, fields.fish->tags);
            else if (!fields.fish->tags.values().empty()) throw std::invalid_argument("unmarked fish tags");
        }
        if (format.projectile_tags && gameplay::has_separate_tag_slot(e.kind) &&
            (!gameplay::ordinary_undead_tags(e.kind) || format.undead_archive) &&
            (e.kind != gameplay::EntityKind::zombified_piglin || format.tagged_piglins))
            encode_tags(w, fields.projectile_tags);
        else if (!fields.projectile_tags.values().empty())
            throw std::invalid_argument("unmarked projectile tags");
        if (fields.rocket) {
            if (!format.rockets || !format.valid() || !e.seeded || !valid_moving_record(e))
                throw std::invalid_argument("invalid or unmarked firework");
            const auto& r = *fields.rocket;
            w.uuid({r.owner.hi, r.owner.lo}).boolean(r.angled).boolean(r.left_owner)
                .f32(r.yaw).f32(r.pitch).i32(r.life).i32(r.lifetime).u16(r.explosions);
            stack(w, r.projectile);
            if (r.launch && !format.launch_data) throw std::invalid_argument("unmarked rocket launch");
            if (format.launch_data) {
                w.u8(r.launch ? (r.launch->launched ? 3U : 1U) : 0U);
                if (r.launch) w.i16(r.launch->fire);
            }
            if (format.attached_rockets) w.boolean(r.attached);
            else if (r.attached) throw std::invalid_argument("unmarked rocket attachment");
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
            const bool mob = fields.throwable_mob != entity::Uuid{};
            if (splash && !format.lingering_bottles &&
                (fields.splash_lingering || shot->projectile.item == gameplay::items::lingering_potion))
                throw std::invalid_argument("unmarked lingering potion");
            if (!shot->valid_origin(fields.throwable_mob, fields.splash_lingering) || (mob && (!splash || !format.mob_splashes)) ||
                (shot->ownerless && !format.ownerless_throws))
                throw std::invalid_argument("invalid throwable owner");
            const auto flags = (shot->left_owner ? 1U : 0U) | (carried ? 2U : 0U) |
                               (shot->ownerless ? 4U : 0U) | (shot->launched ? 8U : 0U) |
                               (shot->extinguished ? 16U : 0U) | (mob ? 32U : 0U) |
                               (fields.splash_lingering ? 64U : 0U);
            w.u8(static_cast<std::uint8_t>(flags));
            if (mob) w.uuid({fields.throwable_mob.high, fields.throwable_mob.low});
            else if (!shot->ownerless) w.uuid({shot->owner.hi, shot->owner.lo});
            w.f32(shot->yaw).f32(shot->pitch);
            if (carried) stack(w, shot->projectile);
            if (pearl) w.u8(fields.pearl_ticket_delay);
        }
        if (const auto& ball = fields.player_snowball) {
            if (!format.snowballs || !format.valid() || !valid_moving_record(e))
                throw std::invalid_argument("invalid or unmarked player snowball");
            const bool custom = !ball->projectile.empty();
            const bool golem = fields.throwable_mob != entity::Uuid{};
            if (!ball->valid_origin(fields.throwable_mob) || (golem && !format.golem_throws) ||
                (ball->ownerless && !format.ownerless_throws))
                throw std::invalid_argument("invalid snowball owner");
            const auto flags = 1U | (ball->left_owner ? 2U : 0U) | (custom ? 4U : 0U) |
                               (ball->ownerless ? 8U : 0U) | (ball->launched ? 16U : 0U) |
                               (ball->extinguished ? 32U : 0U) | (golem ? 64U : 0U);
            w.u8(static_cast<std::uint8_t>(flags));
            if (golem) w.uuid({fields.throwable_mob.high, fields.throwable_mob.low});
            else if (!ball->ownerless) w.uuid({ball->owner.hi, ball->owner.lo});
            w.f32(ball->yaw).f32(ball->pitch);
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
            const bool crossbow = shot.weapon.item == gameplay::items::crossbow;
            if (shot.mob && !format.mob_arrows) throw std::invalid_argument("unmarked mob arrow");
            if (shot.has_origin && !format.arrow_origins) throw std::invalid_argument("unmarked arrow origin");
            if (crossbow && !format.crossbows) throw std::invalid_argument("unmarked crossbow");
            const auto flags = 1U | (shot.creative_only ? 2U : 0U) | (shot.critical ? 4U : 0U) |
                               (shot.left_owner ? 8U : 0U) | (ammo ? 16U : 0U) | (crossbow ? 32U : 0U) |
                               (shot.has_origin ? 64U : 0U) | (shot.copies_data || !fields.arrow_data.empty() ? 128U : 0U);
            w.u8(static_cast<std::uint8_t>(flags)).uuid({shot.owner.hi, shot.owner.lo}).u8(shot.shake)
                .f32(shot.yaw).f32(shot.pitch).u8(shot.power).u8(shot.punch);
            if (ammo) stack(w, shot.projectile);
            if (crossbow) {
                stack(w, shot.weapon);
                w.u8(shot.pierce).u8(static_cast<std::uint8_t>(shot.pierced.size()));
                for (auto id : shot.pierced) w.varlong(static_cast<std::int64_t>(id.value));
                w.u8(static_cast<std::uint8_t>(shot.pierced_players.size()));
                for (auto player : shot.pierced_players) w.uuid({player.hi, player.lo});
            }
            if (shot.has_origin) {
                const bool impact = shot.last_impact != gameplay::BlockState{};
                const bool weaponless = shot.ownerless && shot.weapon == contracts::ItemStack{};
                const bool duration = fields.spectral_duration != 200;
                w.u8(static_cast<std::uint8_t>((shot.launched ? 1U : 0U) | (impact ? 2U : 0U) |
                                               (shot.extinguished ? 4U : 0U) | (shot.ownerless ? 8U : 0U) |
                                               (shot.pickup_disabled ? 16U : 0U) | (weaponless ? 32U : 0U) |
                                               (shot.recorded_air ? 64U : 0U) | (duration ? 128U : 0U)));
                if (format.mob_arrows) {
                    w.boolean(shot.mob);
                    if (shot.mob) w.f64(fields.arrow_damage);
                }
                if (shot.ownerless) {
                    const bool damage = fields.arrow_damage != 2.0;
                    if (damage && !format.launch_data) throw std::invalid_argument("unmarked arrow damage");
                    if (format.launch_data) {
                        w.boolean(damage);
                        if (damage) w.f64(fields.arrow_damage);
                    }
                }
                if (!crossbow && !weaponless) stack(w, shot.weapon);
                if (impact) w.i32(static_cast<std::int32_t>(shot.last_impact.raw()));
                if (duration) w.i32(fields.spectral_duration);
                if (!fields.arrow_data.empty()) {
                    std::vector<std::byte> patch;
                    contracts::write_patch(patch, fields.arrow_data);
                    w.raw(patch);
                }
            }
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
        if (format.item_throwers && e.kind == gameplay::EntityKind::item) {
            w.boolean(fields.item_thrower.has_value());
            if (const auto& source = fields.item_thrower) w.uuid({source->high, source->low});
        } else if (fields.item_thrower) {
            throw std::invalid_argument("unmarked item thrower");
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
            if (pig && (!format.pigs || (l.dimension != contracts::DimensionId::overworld && !format.animal_levels)))
                throw std::invalid_argument("invalid pig encoding");
            if (!format.animals || !format.valid() || gameplay::entity_payload_fault(e))
                throw std::invalid_argument("invalid stationary animal encoding");
            const auto& t = fields.animal->timers;
            w.i32(t.age).i32(t.in_love).boolean(t.no_ai).boolean(fields.animal->no_gravity).boolean(t.egg_lay_time.has_value());
            if (t.egg_lay_time) w.i32(*t.egg_lay_time);
            if (pig) {
                const auto& ride = fields.animal->pig.read();
                if (format.pig_rides) {
                    stack(w, ride.saddle);
                    w.uuid({ride.rider.hi, ride.rider.lo}).u16(ride.boost).u16(ride.remaining).f32(ride.drop).boolean(ride.silent);
                } else if (ride.active()) throw std::invalid_argument("unmarked pig equipment");
            }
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
                    if (const auto& l = fields.animal->leisure; format.farm_leisure) {
                        if (!l.valid()) throw std::invalid_argument("invalid farm leisure");
                        w.u8(std::to_underlying(l.way)).u8(l.company).u8(l.left).u8(l.panic);
                        if (l.way != gameplay::AnimalLeisure::Way::none) {
                            pos(w, l.goal);
                            w.boolean(l.under_way);
                            if (l.under_way) pos(w, l.step);
                        }
                    }
                }
            } else if (e.has_breeding_activity()) {
                throw std::invalid_argument("unmarked breeding activity");
            }
            if (!format.farm_leisure && fields.animal->leisure.present()) throw std::invalid_argument("unmarked farm leisure");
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
                if (!animal.valid_snow_contact(e.kind))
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
        if (format.splash_effects && (fields.endermite || fields.piglin || fields.fish || fields.mob || fields.spider || fields.creeper || (fields.animal && !fields.animal->injury.active())))
            encode_effects(w, fields.splash_effects);
        else if (fields.skeleton || (fields.zombie && !fields.piglin)) {
            if (format.undead_effects) encode_effects(w, fields.splash_effects);
            else if (!fields.splash_effects.empty()) throw std::invalid_argument("unmarked undead effects");
        } else if (!fields.splash_effects.empty()) {
            throw std::invalid_argument("unmarked splash effects");
        }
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
        }
        if (fields.animal || fields.endermite || fields.fish || fields.mob || fields.spider || fields.infected || fields.creeper ||
            (format.undead_archive && (fields.zombie || fields.skeleton))) {
            const auto& source = fields.animal_attacker;
            if (format.animal_attacker) {
                const auto flags = (source.player ? 1 : 0) | (source.mob ? 2 : 0) |
                                   (source.loading ? 4 : 0) | (source.mob_stamp ? 8 : 0) | (source.live_769 ? 16 : 0);
                w.u8(static_cast<std::uint8_t>(flags));
                if (source.player || source.mob) w.uuid({source.owner.hi, source.owner.lo});
                if (source.player) w.i32(source.player_stamp);
                if (source.mob_stamp) w.i32(source.mob_stamp);
                if (source.loading) w.i32(source.previous_stamp);
            } else if (source.present()) throw std::invalid_argument("unmarked animal attacker");
        }
        if (fields.animal || fields.endermite) {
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
        }
        if (e.undead_family()) {
            const auto& body = e.undead();
            const auto& display = fields.animal_name;
            const bool label = !fields.piglin && !display.text.empty();
            const bool visible = !fields.piglin && display.visible;
            if (format.undead_traits) {
                const auto flags = body.silent | (body.glowing << 1) | (body.invulnerable << 2) |
                                   (label << 3) | (visible << 4);
                w.u8(static_cast<std::uint8_t>(flags));
                if (label) {
                    if (!canonical_name(display.text)) throw std::invalid_argument("noncanonical undead name");
                    w.varint(display.text.protocol()).prefixed_bytes(display.text.added().front().value);
                }
            } else if (body.has_extra_flags() || label || visible) {
                throw std::invalid_argument("unmarked undead traits");
            }
            if (body.arrival() && (!format.section_order || !body.can_pick_up_loot))
                throw std::invalid_argument("invalid dispenser candidate rank");
            if (format.section_order) w.i64(std::bit_cast<std::int64_t>(body.arrival()));
        }
        if (format.ground_roams && e.ground_hunter()) {
            w.boolean(fields.roam.has_value());
            if (const auto& route = fields.roam) {
                if (!route->valid(e.tick_count)) throw std::invalid_argument("invalid ground roam");
                pos(w, route->goal);
                w.i32(std::bit_cast<std::int32_t>(route->started)).u8(route->heading);
            }
        } else if (fields.roam) throw std::invalid_argument("unmarked ground roam");
        if (fields.animal || fields.endermite || fields.piglin || fields.fish || fields.mob || fields.spider || fields.creeper) {
            const auto& display = fields.animal_name;
            if (format.animal_names) {
                const auto& text = display.text;
                if (!canonical_name(text)) throw std::invalid_argument("noncanonical animal name");
                const auto flags = (text.empty() ? 0 : 1) | (display.visible ? 2 : 0) | (display.persistent ? 4 : 0);
                w.u8(static_cast<std::uint8_t>(flags));
                if (!text.empty()) w.varint(text.protocol()).prefixed_bytes(text.added().front().value);
            } else if (display.present()) throw std::invalid_argument("unmarked animal names");
        }
        if (fields.animal || fields.endermite) {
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
            if (format.creature_frost) w.i32(e.frozen_ticks);
            if (format.creature_contact)
                w.u8(static_cast<std::uint8_t>(e.contact.drag) | (e.contact.frost_modifier ? 4u : 0u));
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
        w.string(id, protocol::max_string_units).i64(static_cast<std::int64_t>(sequence.low())).i64(static_cast<std::int64_t>(sequence.high()));
    w.varint(static_cast<std::int32_t>(l.presences.size()));
    for (const auto& p : l.presences) {
        w.i64(static_cast<std::int64_t>(p.player.hi)).i64(static_cast<std::int64_t>(p.player.lo)).f64(p.position.x).f64(p.position.y)
            .f64(p.position.z).boolean(p.spectator).u8(p.held);
        if (format.section_order) w.i64(std::bit_cast<std::int64_t>(p.arrival));
    }
    if (format.structures) structure_records::write_pending(w, l);
    else if (!l.pending_structures.empty()) throw std::invalid_argument("unmarked pending structures");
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

bool has_loading_client(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return p.avatar && p.avatar->loading; });
}

bool has_player_motion(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return p.avatar && p.avatar->has_motion_data(); });
}

bool has_section_order(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.levels, [](const auto& level) {
        return std::ranges::any_of(level.presences, [](const auto& p) { return p.arrival != 0; }) ||
               std::ranges::any_of(level.entities, [](const auto& e) {
                   return e.undead_family() && e.matches_kind() && e.undead().arrival() != 0;
               });
    });
}

bool has_statistics(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return !p.statistics.empty(); });
}

bool valid_statistics(const Checkpoint& c) {
    if (!has_statistics(c.state)) return true;
    if (c.rules_id != contracts::portal_rules) return false;
    const auto bundle = contracts::BundleRegistry::select_for_replay(c.bundle_id, c.rules_id);
    if (!bundle) return false;
    const auto* tables = protocol::ContentTables::for_protocol((*bundle)->protocol);
    if (!tables) return false;
    for (const auto& p : c.state.players)
        if (!p.statistics.empty() && (p.player == contracts::PlayerKey{} || !protocol::valid_statistics(*tables, p.statistics)))
            return false;
    return true;
}

void write_statistics(Writer& w, const contracts::Statistics& stats) {
    w.varint(static_cast<std::int32_t>(stats.size()));
    for (unsigned i = 0; i < contracts::Statistics::groups; ++i)
        for (const auto& [key, value] : stats.group(static_cast<contracts::StatisticKind>(i)))
            w.u8(static_cast<std::uint8_t>(i)).string(key, contracts::Statistics::max_name).i32(value);
}

bool has_command_names(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return !p.profile.command_name.empty(); });
}

bool has_profile(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return !p.profile.empty(); });
}

bool valid_profiles(const Checkpoint& c) {
    for (const auto& p : c.state.players)
        if (!p.profile.empty() && (c.rules_id != contracts::portal_rules || !p.valid_profile())) return false;
    return true;
}

// Cold player files only retain the two references on 1.21.8. A native
// checkpoint on either protocol must resume the very same command tick.
std::uint8_t profile_flags(const gameplay::PlayerProfile& p, bool modern) {
    return static_cast<std::uint8_t>((p.score ? 1 : 0) |
        (p.warning_ticks || p.warning_cooldown || p.warning_level ? 2 : 0) |
        (p.flying ? 4 : 0) | (p.entered_nether ? 8 : 0) | (p.arrival() ? 16 : 0) | (p.contact.empty() ? 0 : modern ? 32 : 64));
}

void write_profile(Writer& w, const gameplay::PlayerProfile& p, bool modern) {
    const auto flags = profile_flags(p, modern);
    w.u8(flags);
    if (flags & 1) w.i32(p.score);
    if (flags & 2) w.varint(p.warning_ticks).varint(p.warning_cooldown).varint(p.warning_level);
    if (const auto& v = p.entered_nether) w.f64(v->x).f64(v->y).f64(v->z);
    if (const auto* cold = p.arrival()) {
        const auto v = cold->velocity;
        w.f64(v.x).f64(v.y).f64(v.z).i32(cold->hurt_by).u8(cold->hurt_time).u8(cold->death_time);
    }
    if (const auto& c = p.contact; flags & (32 | 64)) {
        const bool player = c.player != contracts::PlayerKey{};
        const bool attacker = c.attacker != entity::Uuid{};
        w.u8(static_cast<std::uint8_t>(player | (attacker << 1)));
        if (player) w.i64(std::bit_cast<std::int64_t>(c.player.hi)).i64(std::bit_cast<std::int64_t>(c.player.lo)).u8(c.credit);
        if (attacker) w.i64(std::bit_cast<std::int64_t>(c.attacker.high)).i64(std::bit_cast<std::int64_t>(c.attacker.low)).i32(c.elapsed);
    }
}

bool has_knowledge(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return !p.knowledge.empty(); });
}

bool valid_knowledge(const Checkpoint& c) {
    for (const auto& p : c.state.players)
        if (!p.knowledge.empty() && (c.rules_id != contracts::portal_rules || p.player == contracts::PlayerKey{}))
            return false;
    return true;
}

bool has_extra_equipment(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, &gameplay::PlayerInventory::has_extra_equipment);
}

bool has_root_boats(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return !p.saved_boat.empty(); });
}

bool observe_root_boats(detail::CheckpointFormat& format, const gameplay::WorldDump& world) {
    for (const auto& p : world.players) {
        if (!p.valid_shoulders()) return false;
        if (!p.shoulders.empty()) {
            format.shoulder_birds = true;
            for (const auto& bird : p.shoulders) observe(format, bird, p.avatar->dimension);
        }
        if (p.saved_boat.empty()) continue;
        if (!p.avatar || p.saved_boat.size() > gameplay::RiderList::most) return false;
        // Earlier markers held a vehicle and at most one rider.
        format.rider_lists |= p.saved_boat.size() > 2;
        format.root_boats = true;
        // The player vehicle field belongs to every private attachment.
        format.boat_rides = true;
        for (const auto& e : p.saved_boat) {
            if (!e.matches_kind()) return false;
            observe(format, e, p.avatar->dimension);
        }
    }
    return true;
}

bool hero_prices(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return p.merchant.read().hero != 0; });
}

bool has_merchants(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return p.merchant.read().open(); });
}

bool valid_player_extras(const Checkpoint& c) {
    if (has_section_order(c.state) && c.rules_id != contracts::portal_rules) return false;
    const auto bundle = contracts::BundleRegistry::select_for_replay(c.bundle_id, c.rules_id);
    for (const auto& p : c.state.players) {
        if (p.merchant.read() != gameplay::MerchantSession{} && (!bundle || !p.valid_merchant(**bundle))) return false;
        if (p.extra_equipment == decltype(p.extra_equipment){}) continue;
        if (!bundle || !p.valid_extra_equipment(**bundle)) return false;
    }
    return true;
}

bool has_stride(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return p.avatar && p.avatar->stride.active(); });
}

bool has_glide(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return p.avatar && p.avatar->glide; });
}

bool has_vertical_motion(const gameplay::WorldDump& state) {
    return std::ranges::any_of(state.players, [](const auto& p) { return p.avatar && p.avatar->vertical_motion != 0; });
}

bool valid_player_motion(const Checkpoint& c) {
    for (const auto& p : c.state.players) {
        if (!p.avatar) continue;
        const auto& a = *p.avatar;
        if (!a.stride.active() && !a.has_motion_data() && !a.spin_slot && a.spin_weapon == contracts::ItemStack{}) continue;
        if (c.rules_id != contracts::portal_rules || !gameplay::living::valid(a)) return false;
        const auto& patch = a.spin_weapon.components;
        if (patch.empty()) continue;
        const auto bundle = contracts::BundleRegistry::select_for_replay(c.bundle_id, c.rules_id);
        if (!bundle || patch.protocol() != (*bundle)->protocol) return false;
    }
    return true;
}

void encode_avatar(Writer& w, const gameplay::PlayerAvatar& a, bool travel, bool spawn, bool sleep, bool motion, bool gliding,
                   bool sensors, bool rides, bool attributes) {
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
    if (motion) {
        // The low five bits hold the remaining spin ticks. Other players
        // need only a zero byte when the world carries motion data.
        const auto v = a.recent_motion;
        const bool moved = v != contracts::Vec3{};
        const auto boost = a.spin_motion;
        const bool pending = boost != contracts::Vec3{};
        w.u8(static_cast<std::uint8_t>((a.vertical_motion != 0 ? 128U : 0U) |
                                       (pending ? 64U : 0U) | (moved ? 32U : 0U) | a.spin_ticks));
        if (moved) w.f64(v.x).f64(v.y).f64(v.z);
        if (a.spin_ticks) {
            w.u8(a.spin_slot);
            stack(w, a.spin_weapon);
            if (pending) w.f64(boost.x).f64(boost.y).f64(boost.z);
        }
        if (a.vertical_motion != 0) w.f64(a.vertical_motion);
        if (gliding) {
            // Zero is idle. Store the wear phase plus one for a live glide.
            w.u8(a.glide ? static_cast<std::uint8_t>(a.glide->wear_ticks + 1) : 0);
            if (a.glide) {
                const auto m = a.glide->motion;
                w.f64(m.x).f64(m.y).f64(m.z);
            }
        } else if (a.glide) throw std::invalid_argument("unmarked glide");
    } else if (a.has_motion_data()) throw std::invalid_argument("unmarked player motion");
    if (sensors) {
        w.boolean(a.stride.active());
        if (a.stride.active()) w.f32(a.stride.distance).varint(a.stride.next).boolean(a.stride.wet);
    } else if (a.stride.active()) throw std::invalid_argument("unmarked player stride");
    if (rides) w.i64(std::bit_cast<std::int64_t>(a.vehicle.value));
    else if (a.vehicle.value) throw std::invalid_argument("unmarked player vehicle");
    const auto& life = a.living;
    if (attributes) {
        write_attributes(w, life.attributes);
        w.varint(static_cast<std::int32_t>(life.worn.size()));
        for (const auto& worn : life.worn)
            w.u8(std::to_underlying(worn.slot)).u8(std::to_underlying(gameplay::attributes::key(worn.attribute)))
                .string(worn.modifier.id, contracts::SavedAttributes::max_id).f64(worn.modifier.amount)
                .u8(static_cast<std::uint8_t>(std::to_underlying(worn.modifier.operation) | (worn.silent ? 4 : 0)));
    } else if (life.keeps_attributes()) throw std::invalid_argument("unmarked player attributes");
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
    if (!image.teams.empty()) {
        w.u8(static_cast<std::uint8_t>(image.teams.size()));
        for (const auto& [name, team] : image.teams) {
            text(name);
            for (const auto* label : {&team.display, &team.prefix, &team.suffix}) {
                text(label->text);
                text(label->color);
                w.u8(label->present).u8(label->enabled);
            }
            w.u8(team.color).u8(team.visibility).u8(team.deaths).u8(team.collision);
            w.boolean(team.friendly_fire).boolean(team.see_invisible);
            w.i32(static_cast<std::int32_t>(team.members.size()));
            for (const auto& member : team.members) text(member);
        }
    }
    const bool extended = image.extended();
    const auto label = [&](const contracts::BossTitle& value) {
        text(value.text);
        text(value.color);
        w.u8(value.present).u8(value.enabled);
    };
    const auto format = [&](const contracts::ScoreFormat& value) {
        w.u8(static_cast<std::uint8_t>(value.kind));
        label(value.value);
    };
    w.u8(static_cast<std::uint8_t>(image.objectives.size()));
    for (const auto& def : image.objectives) {
        text(def.name);
        text(def.display);
        w.boolean(def.hearts);
        if (!extended) continue;
        const auto& settings = def.settings;
        text(settings.criterion);
        label(settings.style);
        w.boolean(settings.automatic);
        format(settings.format);
        w.i32(static_cast<std::int32_t>(settings.rows.size()));
        for (const auto& [name, row] : settings.rows) {
            text(name);
            w.boolean(row.enabled).boolean(row.display.has_value());
            if (row.display) label(*row.display);
            format(row.format);
            w.i64(static_cast<std::int64_t>(row.profile.hi)).i64(static_cast<std::int64_t>(row.profile.lo));
        }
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
    if (format.criteria != c.state.scores.image().extended() ||
        format.teams != !c.state.scores.image().teams.empty() || format.scoreboard != !c.state.scores.empty() ||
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
    if (format.spawn_water_ambient != c.state.spawn_water_ambient ||
        (format.spawn_water_ambient && (!format.valid() || c.rules_id != contracts::portal_rules)))
        throw std::invalid_argument("invalid water ambient marker or incompatible rules");
    if (format.spawn_monsters != c.state.spawn_monsters ||
        (format.spawn_monsters && (!format.valid() || c.rules_id != contracts::portal_rules)))
        throw std::invalid_argument("invalid monster spawning marker or incompatible rules");
    if (format.player_motion && (!format.valid() || c.rules_id != contracts::portal_rules || !valid_player_motion(c)))
        throw std::invalid_argument("invalid player motion or incompatible rules");
    if (format.skeletons && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("skeletons require v15");
    if ((format.husks_and_wither_skeletons || format.equipment || format.breezes || format.infected || format.villagers || format.cats || format.witches || format.blazes || format.ghasts || format.wardens || format.endermen || format.slimes || format.iron_golems || format.silverfish) && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("ground mobs require v15");
    if ((format.equipment & equipment_marker(contracts::SpawnerMob::happy_ghast)) && c.bundle_id != "java-1.21.8")
        throw std::invalid_argument("happy ghasts require 1.21.8");
    if (format.deferred_loot && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("deferred loot requires v15");
    if (format.ground_roams && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("ground roams require v15");
    if (format.shoulder_birds != std::ranges::any_of(c.state.players, [](const auto& inv) { return !inv.shoulders.empty(); }) ||
        (format.shoulder_birds && !format.valid())) throw std::invalid_argument("invalid shoulder marker");
    if (format.root_boats != has_root_boats(c.state) || (format.root_boats && !format.valid()))
        throw std::invalid_argument("invalid RootVehicle marker");
    if (format.hero_prices != hero_prices(c.state) || (format.hero_prices && !format.merchants))
        throw std::invalid_argument("invalid hero discounts");
    if (format.merchants != has_merchants(c.state) || (format.merchants && !format.valid()))
        throw std::invalid_argument("invalid merchant payments");
    if (format.statistics != has_statistics(c.state) || !valid_statistics(c) || (format.statistics && !format.valid()))
        throw std::invalid_argument("invalid player statistics");
    if (format.command_names != has_command_names(c.state)) throw std::invalid_argument("player name marker");
    if (format.player_profile != has_profile(c.state) || !valid_profiles(c) || (format.player_profile && !format.valid()))
        throw std::invalid_argument("invalid player profile");
    if (format.knowledge != has_knowledge(c.state) || !valid_knowledge(c) || (format.knowledge && !format.valid()))
        throw std::invalid_argument("invalid player knowledge");
    if ((format.minecarts || format.boat_hulls || format.boat_rides || format.rail_seats) && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("extended minecarts require v15");
    if (format.transit && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("gateway transit requires v15");
    if (c.state.forced_modes != format.forced_modes || (c.state.forced_modes && !c.state.command_blocks))
        throw std::invalid_argument("invalid forced command mode setting");
    if (format.invasions != !c.state.raids.empty() ||
        (format.invasions && (c.rules_id != contracts::portal_rules || !format.valid() || !c.state.raids.valid())))
        throw std::invalid_argument("invalid village raid");
    if (format.patrol_timer != (c.state.patrol_delay != 0) ||
        (format.patrol_timer && (!format.spawn_monsters || !format.valid() || c.state.patrol_delay > 13199)))
        throw std::invalid_argument("invalid patrol timer");
    if (format.difficulty_lock != c.state.difficulty_locked ||
        (format.difficulty_lock && (c.rules_id != contracts::portal_rules || !format.valid())))
        throw std::invalid_argument("invalid difficulty lock");
    if (format.host_rules != (c.state.host_rules != contracts::HostRules{}) ||
        (format.host_rules && (c.rules_id != contracts::portal_rules || !format.valid() || !c.state.host_rules.valid())))
        throw std::invalid_argument("invalid server rules");
    if (format.client_loading != has_loading_client(c.state) ||
        (format.client_loading && (c.rules_id != contracts::portal_rules || !format.valid())))
        throw std::invalid_argument("invalid loading player");
    if (format.darkness != c.state.darkness.has_value() ||
        (format.darkness && (c.rules_id != contracts::portal_rules || !format.valid() || *c.state.darkness > 11)))
        throw std::invalid_argument("invalid darkness");
    if (format.sieges != (c.state.siege != gameplay::SiegeState{}) ||
        (format.sieges && (!format.spawn_monsters || !format.valid() || !c.state.siege.valid())))
        throw std::invalid_argument("invalid zombie siege");
    if (format.insomnia_timer != (c.state.insomnia_delay != 0) ||
        (format.insomnia_timer && (!format.spawn_monsters || !format.valid() || c.state.insomnia_delay > 2380)))
        throw std::invalid_argument("invalid insomnia timer");
    if (format.scheduled_functions != !c.state.schedule.empty() ||
        (format.scheduled_functions && (c.rules_id != contracts::portal_rules || !format.valid())))
        throw std::invalid_argument("invalid function schedule");
    if (format.trader_timer != (c.state.traders != gameplay::TraderSchedule{}) ||
        (format.trader_timer && (c.rules_id != contracts::portal_rules || !format.valid() || !c.state.traders.valid())))
        throw std::invalid_argument("invalid wandering trader schedule");
    if (format.world_border != (c.state.border != contracts::WorldBorder{}) ||
        (format.world_border && (c.rules_id != contracts::portal_rules || !format.valid() || !c.state.border.valid())))
        throw std::invalid_argument("invalid world border");
    if (format.world_spawn != c.state.world_spawn.has_value() ||
        (format.world_spawn && (c.rules_id != contracts::portal_rules || !c.state.world_spawn->valid())))
        throw std::invalid_argument("invalid overworld spawn override");
    if (c.state.command_blocks && !format.programs)
        throw std::invalid_argument("unmarked command block setting");
    if ((format.vaults || format.trials || format.excavations || format.bee_hives || format.pale_hearts) && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("trial cells require v15");
    if (format.conduits && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("conduits require v15");
    if (format.wide_outputs && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("wide comparator outputs require v15");
    if ((format.editors && (!format.valid() || c.rules_id != contracts::portal_rules)) || (!format.editors && !c.state.templates.empty()))
        throw std::invalid_argument("structure blocks require v15");
    if (format.programs && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("command blocks require v15");
    if (format.gateways && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("end gateways require v15");
    if (format.catalysts && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("catalysts require v15");
    if (format.shriekers && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("shriekers require v15");
    if (format.sensors && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("sensors require v15");
    if (format.signs && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("signs require v15");
    if (format.campfires && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("campfires require v15");
    if (format.decorated_pots && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("decorated pots require v15");
    if (format.jukeboxes && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("jukeboxes require v15");
    if (format.item_throwers && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("item thrower requires v15");
    if (format.spiders && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("spiders require v15");
    // The header of a split save keeps the marker of ranked mobs whose
    // columns are written elsewhere.
    if ((has_section_order(c.state) && !format.section_order) ||
        format.extra_equipment != has_extra_equipment(c.state) || !valid_player_extras(c))
        throw std::invalid_argument("invalid section order or equipment");
    if (format.mob_spawners && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("mob spawners require v15");
    if (format.undead_traits && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("undead traits require v15");
    if (format.undead_effects && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("undead effects require v15");
    if (format.fishing && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("fishing lines require v15");
    if (format.clouds && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("creeper clouds require v15");
    if (format.creepers && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("creepers require v15");
    if (format.fish && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("fish require v15");
    if (format.piglins && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("zombified piglins require v15");
    if (format.fireballs && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("fireballs require v15");
    if (format.dragons && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("Dragons require v15");
    if (format.end_crystals && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("End crystals require v15");
    if (format.lightning && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("lightning requires v15");
    if (format.launch_data && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("projectile launch data requires v15");
    if (format.mob_arrows && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("mob arrows require v15");
    if (format.ownerless_throws && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("ownerless throws require v15");
    if (format.projectile_tags && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("projectile tags require v15");
    if (format.tridents && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("tridents require v15");
    if (format.arrow_origins && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("arrow origins require v15");
    if (format.drowned && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("drowned require v15");
    if (format.rockets && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("fireworks require v15");
    if (format.crossbows && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("crossbows require v15");
    if (format.zombies && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("zombies require v15");
    if (format.creature_contact && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("creature contact requires v15");
    if (format.creature_frost && (!format.valid() || c.rules_id != contracts::portal_rules))
        throw std::invalid_argument("creature frost requires v15");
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
    if (format.end_fight != c.state.end_fight.has_value() ||
        (format.end_fight && (!format.valid() || c.rules_id != contracts::portal_rules || !c.state.end_fight->valid())))
        throw std::invalid_argument("invalid End fight");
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
    if (!gameplay::valid_avatars(c.state, players, format.avatar_travel || format.player_motion, format.adventure, format.locator))
        throw std::invalid_argument("invalid checkpoint players");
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
    if (format.editors) {
        w.varint(static_cast<std::int32_t>(s.templates.entries().size()));
        for (const auto& [name, entry] : s.templates.entries())
            w.string(name, contracts::editor::max_text).prefixed_bytes(contracts::editor::encode(*entry.value));
    }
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
    if (format.programs) w.boolean(s.command_blocks);
    if (format.invasions) {
        const auto key = [&](contracts::PlayerKey k) {
            w.i64(std::bit_cast<std::int64_t>(k.hi)).i64(std::bit_cast<std::int64_t>(k.lo));
        };
        w.u16(static_cast<std::uint16_t>(s.raids.marks.size()));
        for (const auto& m : s.raids.marks) {
            key(m.player);
            pos(w, m.origin);
            w.u8(std::to_underlying(m.dimension));
        }
        for (const auto& level : s.raids.levels) {
            w.i32(level.last_id).i32(level.clock).u16(static_cast<std::uint16_t>(level.events.size()));
            for (const auto& r : level.events) {
                w.i32(r.id);
                pos(w, r.center);
                w.boolean(bool(r.spawn));
                if (r.spawn) pos(w, *r.spawn);
                w.i64(r.ticks).u16(r.cooldown).u16(r.post).u16(r.celebration)
                  .u8(r.omen).u8(r.groups).u8(r.waves).u8(std::to_underlying(r.status))
                  .boolean(r.started).boolean(r.active).f32(r.total);
                w.u16(static_cast<std::uint16_t>(r.heroes.size()));
                for (auto id : r.heroes) key(id);
                w.u16(static_cast<std::uint16_t>(r.members.size()));
                for (const auto& m : r.members) {
                    key(m.uuid);
                    w.f32(m.health).u8(m.wave);
                }
            }
        }
    }
    if (format.patrol_timer) w.u16(s.patrol_delay);
    if (format.insomnia_timer) w.u16(s.insomnia_delay);
    if (format.difficulty_lock) w.boolean(true);
    if (format.host_rules) {
        const auto& r = s.host_rules;
        w.boolean(r.hardcore).boolean(r.pvp).boolean(r.nether).i32(r.size).i32(r.chain);
    }
    if (format.darkness) w.u8(*s.darkness);
    if (format.sieges) {
        pos(w, s.siege.spot);
        w.u8(s.siege.left).u8(s.siege.delay).u8(std::to_underlying(s.siege.stage));
    }
    if (format.trader_timer) {
        const auto& t = s.traders;
        w.i32(t.delay).u8(t.chance).u16(t.interval).uuid({t.last.high,t.last.low});
    }
    if (format.world_border) {
        const auto& b = s.border;
        w.f64(b.x).f64(b.z).f64(b.from).f64(b.to).i64(b.duration).i64(b.elapsed).f64(b.damage).f64(b.buffer)
            .i32(b.warning_blocks).i32(b.warning_seconds);
    }
    if (format.scheduled_functions) {
        w.varint(static_cast<std::int32_t>(s.schedule.entries().size()));
        for (const auto& entry : s.schedule.entries())
            w.varlong(entry.due).boolean(entry.tag).string(entry.id, contracts::max_storage_id_bytes);
    }
    if (format.world_spawn) {
        pos(w, s.world_spawn->position);
        w.f32(s.world_spawn->angle);
    }
    if (format.default_mode) w.u8(*s.default_game_mode);
    if (format.end_fight) {
        const auto& fight = *s.end_fight;
        const auto uuid = [&](entity::Uuid id) {
            w.i64(std::bit_cast<std::int64_t>(id.high)).i64(std::bit_cast<std::int64_t>(id.low));
        };
        const bool offerings = fight.summoning() && !fight.find_crystals;
        w.u8(static_cast<std::uint8_t>(fight.needs_scan | fight.killed << 1 | fight.previously_killed << 2 |
              fight.find_crystals << 3 | fight.portal.has_value() << 4 | fight.dragon.has_value() << 5 | offerings << 6));
        if (fight.dragon) uuid(*fight.dragon);
        if (fight.portal) w.i32(fight.portal->x).i32(fight.portal->y).i32(fight.portal->z);
        w.u8(static_cast<std::uint8_t>(fight.gateways.size()));
        for (auto index : fight.gateways) w.u8(index);
        w.u8(fight.audience_clock).u8(fight.crystal_clock).u16(fight.absent_ticks)
            .i32(std::bit_cast<std::int32_t>(fight.crystals));
        if (offerings) {
            w.u16(fight.ritual_tick);
            for (auto id : fight.offerings) uuid(id);
        }
    }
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
        if (format.extra_equipment)
            for (const auto& st : p.extra_equipment) stack(w, st);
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
        if (format.knowledge) w.prefixed_bytes(p.knowledge.bytes());
        if (format.command_names) w.string(p.profile.command_name, 16);
        if (format.player_profile) write_profile(w, p.profile, c.bundle_id == "java-1.21.8");
        if (format.statistics) write_statistics(w, p.statistics);
        if (format.merchants) {
            const auto& m = p.merchant.read();
            w.varlong(std::bit_cast<std::int64_t>(m.target.value));
            if (m.open()) {
                w.u8(m.offer).i32(m.standing);
                if (format.hero_prices) w.u16(m.hero);
                for (const auto& slot : m.payment) stack(w, slot);
            }
        }
        w.varint(p.table_recipe);
        for (const auto& st : p.beacon) stack(w, st);
        if (players) w.boolean(p.avatar.has_value());
        if (p.avatar) {
            if (!players) throw std::invalid_argument("player avatar under legacy rules");
            encode_avatar(w, *p.avatar, format.avatar_travel, format.player_spawn, format.player_sleep, format.player_motion,
                          format.gliding, format.sensors, format.boat_rides, format.player_attributes);
            if (format.walk_effects) write_footsteps(w, p.avatar->footsteps);
            if (format.locator) write_locator(w, p.avatar->locator.read());
            if (format.command_tags) encode_tags(w, p.avatar->labels);
            if (format.client_loading) w.u8(p.avatar->loading);
        }
        if (format.shoulder_birds) {
            w.u8(p.shoulder_mask);
            if (p.shoulder_mask) {
                w.u8(p.shoulder_delay).boolean(p.shoulder_release);
                gameplay::LevelDump attachment;
                attachment.dimension = p.avatar.value().dimension;
                attachment.entities = p.shoulders;
                encode_entities(w, attachment, format);
            }
        }
        if (format.root_boats) {
            if (p.saved_boat.empty()) w.varint(0);
            else {
                gameplay::LevelDump bundle;
                bundle.dimension = p.avatar.value().dimension;
                bundle.entities = p.saved_boat;
                encode_entities(w, bundle, format);
            }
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
        if (format.map_pins) {
            w.varint(static_cast<std::int32_t>(m.banners.size()));
            for (const auto& flag : m.banners) {
                pos(w, flag.pos);
                w.u8(static_cast<std::uint8_t>(flag.dye | (flag.facing << 4))).prefixed_bytes(flag.label.bytes());
            }
            w.varint(static_cast<std::int32_t>(m.frames.size()));
            for (const auto& frame : m.frames) {
                pos(w, frame.pos);
                w.i32(frame.angle).i32(frame.entity).u8(frame.facing);
            }
        }
    }
    w.varint(static_cast<std::int32_t>(c.extras.size()));
    for (const auto& [name, bytes] : c.extras) w.string(name, 256).prefixed_bytes(bytes);
}

// Keep the layout as a single value. A marker added to the checkpoint
// format must not move unrelated column flags by one aggregate slot.
struct BodyReader : detail::CheckpointFormat {
    Reader r;
    std::string error;
    float raised{}; // the health that a saved attribute of this entity allows

    bool stack(contracts::ItemStack& s) {
        if (!get(r.u16(), s.item) || !get(r.u8(), s.count)) return false;
        if (base >= 4 && !get(r.u16(), s.damage)) return false;
        if (base < 6) return true;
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
    // Of the world record only; a column has the marker without them.
    bool templates(contracts::editor::TemplateLibrary& library) {
        std::size_t size{};
        if (!count(size, 2)) return false;
        std::string last;
        for (std::size_t i = 0; i < size; ++i) {
            std::string name;
            protocol::Bytes bytes;
            if (!get(r.string(contracts::editor::max_text), name) || (i && name <= last) ||
                !get(r.prefixed_bytes(2 * contracts::editor::Template::max_bytes), bytes)) return false;
            auto value = contracts::editor::decode_template(bytes);
            last = name;
            if (!value || !library.store(std::move(name), std::make_shared<const contracts::editor::Template>(std::move(*value)))) return false;
        }
        return true;
    }
    bool program(contracts::CommandRecord& record) {
        contracts::CommandMemory cmd;
        protocol::Bytes name, output;
        if (!get(r.string(cmd.max_command), cmd.command) ||
            !get(r.i32(), cmd.success) || !get(r.i64(), cmd.last) ||
            !get(r.prefixed_bytes(cmd.max_component), name) ||
            !get(r.prefixed_bytes(cmd.max_component), output) ||
            !get(r.boolean(), cmd.track) || !get(r.boolean(), cmd.remember) ||
            !get(r.boolean(), cmd.automatic) || !get(r.boolean(), cmd.powered) ||
            !get(r.boolean(), cmd.condition)) return false;
        cmd.name = contracts::Blob(std::move(name));
        cmd.output = contracts::Blob(std::move(output));
        record = contracts::CommandRecord(std::move(cmd));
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
        if (b.base >= 8 && (!b.get(b.r.u8(), ch.load) || !b.get(b.r.u8(), ch.simulation))) return false;
        if (b.base >= 9 && (!b.u64(ch.saved_at) || !b.u64(ch.resumes))) return false;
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
        if (b.structures && !structure_records::read(b.r, s.dimension, ch.pos, ch.structures,
                                                     gameplay::ColumnStructures::max_bytes)) {
            b.error = "invalid structure index";
            return false;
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
        if (level > (b.base >= 8 ? 3 : 2) || generation < 0 ||
            ch.pos.x < -max_chunk || ch.pos.x > max_chunk || ch.pos.z < -max_chunk || ch.pos.z > max_chunk) {
            b.error = "invalid column";
            return false;
        }
        ch.generation = static_cast<std::uint32_t>(generation);
        if (b.base >= 8) {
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
        if (b.wide_outputs && be.kind == gameplay::BlockType::comparator) {
            if (!b.get(b.r.i32(), be.signal)) return false;
        } else {
            std::uint8_t signal{};
            if (!b.get(b.r.u8(), signal)) return false;
            be.signal = signal;
        }
        if (!b.get(b.r.i32(), moving) || !b.get(b.r.u8(), be.progress)
            || !b.get(b.r.u8(), be.motion))
            return false;
        if (b.base >= 3) {
            std::int64_t ticked{};
            if (!b.get(b.r.varlong(), ticked) || ticked < 0) return false;
            be.ticked = static_cast<gameplay::Tick>(ticked);
        }
        if (!be.valid_cooldown(b.pending_hoppers)) return false;
        if (b.base >= 6) {
            auto rest = b.r.rest();
            const auto size = rest.size();
            auto patch = contracts::read_patch(rest);
            if (!patch || !b.r.raw(size - rest.size())) return false;
            be.components = std::move(*patch);
            protocol::Bytes saved;
            if (!b.get(b.r.prefixed_bytes(gameplay::BlockEntity::max_saved_bytes), saved)) return false;
            be.saved = contracts::Blob(std::move(saved));
        }
        if (b.base >= 28) {
            if (!b.get(b.r.i32(), be.lit_time) || !b.get(b.r.i32(), be.lit_total) || !b.get(b.r.i32(), be.cook_time)
                || !b.get(b.r.i32(), be.cook_total))
                return false;
            // A lectern stores the page number here. A loaded book with
            // no pages can have page -1.
            const bool blank = b.base == detail::player_format && be.kind == gameplay::BlockType::lectern &&
                be.slots.size() == 1 && be.slots.front().item == gameplay::items::writable_book &&
                be.slots.front().count == 1 && be.slots.front().components.empty();
            if (be.lit_time < 0 || be.lit_total < 0 || be.cook_time < (blank ? -1 : 0) || be.cook_total < 0) return false;
        }
        if (b.base >= 32) {
            if (!b.get(b.r.u16(), be.disabled) || !b.get(b.r.i32(), be.crafting_ticks)) return false;
            if (be.disabled > 0x1FF || be.crafting_ticks < 0) return false;
        }
        if (b.base >= 39) {
            // A furnace that nobody empties remembers every recipe of the packs.
            std::size_t recipes{};
            if (!b.count(recipes, 2)) return false;
            for (std::size_t k = 0; k < recipes; ++k) {
                std::string id;
                std::int32_t count{};
                if (!b.get(b.r.string(protocol::max_string_units), id) || !b.get(b.r.varint(), count) || count < 1) return false;
                if (!be.recipes_used.empty() && be.recipes_used.back().first >= id) return false; // ascending, once each
                be.recipes_used.emplace_back(std::move(id), count);
            }
        }
        if (b.base >= 43) {
            std::int32_t viewers{};
            if (!b.get(b.r.varint(), viewers) || viewers < 0 ||
                static_cast<std::size_t>(viewers) > b.r.remaining() / 16) return false;
            for (std::int32_t k = 0; k < viewers; ++k) {
                std::int64_t hi{}, lo{};
                if (!b.get(b.r.i64(), hi) || !b.get(b.r.i64(), lo)) return false;
                be.viewers.push_back({static_cast<std::uint64_t>(hi), static_cast<std::uint64_t>(lo)});
            }
        }
        if (b.base >= 53) {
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
                contracts::PassiveSpawner cage;
                if (species <= static_cast<std::uint8_t>(contracts::AnimalSpecies::pig))
                    cage.species = static_cast<contracts::AnimalSpecies>(species);
                else {
                    if (!b.mob_spawners) return false;
                    cage.mob = static_cast<contracts::SpawnerMob>(species);
                    if (cage.spider() && !b.spiders) return false;
                    if (cage.mob == contracts::SpawnerMob::silverfish && !b.silverfish) return false;
                    if (cage.mob == contracts::SpawnerMob::iron_golem && !b.iron_golems) return false;
                    if (cage.slime() && !b.slimes) return false;
                    if (cage.undead_variant() && !b.husks_and_wither_skeletons) return false;
                    if (cage.mob == contracts::SpawnerMob::enderman && !b.endermen) return false;
                    if (cage.mob == contracts::SpawnerMob::blaze && !b.blazes) return false;
                    if (cage.mob == contracts::SpawnerMob::ghast && !b.ghasts) return false;
                    if (cage.mob == contracts::SpawnerMob::witch && !b.witches) return false;
                    if (cage.mob == contracts::SpawnerMob::cat && !b.cats) return false;
                    if (equipment_marker(cage.mob) & ~b.equipment) return false;
                    if (cage.mob == contracts::SpawnerMob::breeze && !b.breezes) return false;
                    if (cage.mob == contracts::SpawnerMob::villager && !b.villagers) return false;
                    if (cage.mob == contracts::SpawnerMob::zombie_villager && !b.infected) return false;
                }
                if (!b.get(b.r.i16(), cage.delay) || !b.get(b.r.i16(), cage.min_delay) || !b.get(b.r.i16(), cage.max_delay) ||
                    !b.get(b.r.i16(), cage.count) || !b.get(b.r.i16(), cage.nearby) ||
                    !b.get(b.r.i16(), cage.activation_range) || !b.get(b.r.i16(), cage.spawn_range)) return false;
                be.spawner = cage;
                if (b.spawner_plans) {
                    std::uint8_t planned{};
                    if (!b.get(b.r.u8(), planned) || planned > 1) return false;
                    if (planned) {
                        const auto bytes = b.r.prefixed_bytes(contracts::trial::max_payload);
                        auto plan = bytes ? contracts::cage_plan::decode(*bytes) : std::nullopt;
                        if (!plan) return false;
                        be.plan = std::move(*plan);
                    }
                }
                if (!be.valid_spawner()) return false;
            }
        }
        if ((b.deferred_loot && be.kind == gameplay::BlockType::chest) ||
            (b.named_loot && be.kind == gameplay::BlockType::barrel) ||
            (b.small_loot && extended_loot_host(be.kind))) {
            std::uint8_t table{};
            if (!b.get(b.r.u8(), table) || table > (b.named_loot ? 2 : 1)) return false;
            if (table) {
                be.loot.table = static_cast<gameplay::DeferredLoot::Table>(table);
                if (!b.get(b.r.i64(), be.loot.seed)) return false;
                if (table == 2 && !b.get(b.r.string(contracts::max_storage_id_bytes), be.loot.key)) return false;
            }
        }
        if (b.jukeboxes && be.kind == gameplay::BlockType::other) {
            std::uint8_t active{};
            if (!b.get(b.r.u8(), active) || active > 1) return false;
            if (active) {
                std::int64_t elapsed{};
                if (!b.get(b.r.i64(), elapsed)) return false;
                be.jukebox_ticks = elapsed;
                if (!be.valid_jukebox()) return false;
            }
        }
        if (b.pale_hearts && be.kind == gameplay::BlockType::other) {
            bool present{};
            if (!b.get(b.r.boolean(), present)) return false;
            if (present) {
                auto& h = be.heart.edit();
                std::int64_t high{}, low{};
                if (!b.get(b.r.i64(), high) || !b.get(b.r.i64(), low) || !b.get(b.r.u16(), h.absent) ||
                    !b.get(b.r.u8(), h.pulse) || !b.get(b.r.u8(), h.check) || !b.get(b.r.u8(), h.power)) return false;
                h.high = std::bit_cast<std::uint64_t>(high);
                h.low = std::bit_cast<std::uint64_t>(low);
                if (!be.valid_heart()) return false;
            }
        }
        if (b.bee_hives && be.kind == gameplay::BlockType::other) {
            bool present{};
            if (!b.get(b.r.boolean(), present)) return false;
            if (present) {
                const auto bytes = b.r.prefixed_bytes(contracts::apiary::max_payload);
                if (!bytes) return false;
                auto hive = contracts::apiary::decode(*bytes);
                if (!hive) return false;
                be.hive = std::move(*hive);
                if (!be.valid_hive() || (be.hive->has_extra() && !b.hive_residents)) return false;
            }
        }
        if (b.excavations && be.kind == gameplay::BlockType::other) {
            bool present{};
            if (!b.get(b.r.boolean(), present)) return false;
            if (present) {
                contracts::Excavation e;
                if (!b.stack(e.item) || !b.get(b.r.string(contracts::max_storage_id_bytes), e.table) ||
                    !b.get(b.r.i64(), e.seed) || !b.get(b.r.u8(), e.strokes)) return false;
                if (e.strokes) {
                    std::uint8_t side{};
                    std::int64_t ready{}, decay{};
                    if (!b.get(b.r.u8(), side) || !b.get(b.r.i64(), ready) || !b.get(b.r.i64(), decay)) return false;
                    e.face = static_cast<contracts::Direction>(side);
                    e.ready = std::bit_cast<std::uint64_t>(ready);
                    e.decay = std::bit_cast<std::uint64_t>(decay);
                }
                be.treasure = contracts::Brushable{std::move(e)};
                if (!be.valid_treasure()) return false;
            }
        }
        if ((b.trials || b.vaults) && be.kind == gameplay::BlockType::other) {
            const auto read_trial = [&](bool vault) {
                bool present{};
                if (!b.get(b.r.boolean(), present)) return false;
                if (!present) return true;
                if (be.trial) return false;
                auto bytes = b.r.prefixed_bytes(contracts::trial::max_payload);
                if (!bytes) return false;
                auto record = contracts::trial::decode(*bytes, vault);
                if (!record) return false;
                be.trial = std::move(*record);
                return be.valid_trial();
            };
            if ((b.vaults && !read_trial(true)) || (b.trials && !read_trial(false))) return false;
        }
        if (b.conduits && be.kind == gameplay::BlockType::other) {
            bool present{};
            if (!b.get(b.r.boolean(), present)) return false;
            if (present) {
                gameplay::conduit::State core{};
                bool target{};
                if (!b.get(b.r.boolean(), core.active) || !b.u64(core.short_after) ||
                    !b.get(b.r.boolean(), target)) return false;
                if (target) {
                    std::int64_t high{}, low{};
                    if (!b.get(b.r.i64(), high) || !b.get(b.r.i64(), low)) return false;
                    core.target = entity::Uuid{std::bit_cast<std::uint64_t>(high), std::bit_cast<std::uint64_t>(low)};
                }
                be.conduit = gameplay::conduit::Record(std::move(core));
                if (!be.valid_conduit()) return false;
            }
        }
        if (b.editors && be.kind == gameplay::BlockType::other) {
            bool present{};
            if (!b.get(b.r.boolean(), present)) return false;
            if (present) {
                const auto bytes = b.r.prefixed_bytes(1u << 20);
                auto record = bytes ? contracts::editor::decode(*bytes) : std::nullopt;
                if (!record) return false;
                be.editor = std::move(*record);
                if (!be.valid_editor()) return false;
            }
        }
        if (b.programs && be.kind == gameplay::BlockType::other) {
            bool active{};
            if (!b.get(b.r.boolean(), active)) return false;
            if (active) {
                if (!b.program(be.program)) return false;
                if (!be.valid_program()) return false;
            }
        }
        if (b.gateways && be.kind == gameplay::BlockType::other) {
            bool active{};
            if (!b.get(b.r.boolean(), active)) return false;
            if (active) {
                auto& g = be.gateway.emplace();
                bool target{};
                if (!b.get(b.r.i64(), g.age) || !b.get(b.r.u8(), g.cooldown) || !b.get(b.r.boolean(), target))
                    return false;
                if (target && (!b.pos(g.exit.emplace()) || !b.get(b.r.boolean(), g.exact))) return false;
                if (!be.valid_gateway()) return false;
            }
        }
        if (b.catalysts && be.kind == gameplay::BlockType::other) {
            std::uint8_t count{};
            if (!b.get(b.r.u8(), count)) return false;
            if (count != 0xff) {
                if (count > 32) return false;
                gameplay::catalyst::Cursors cursors(count);
                for (auto& cursor : cursors) {
                    std::uint8_t faces{};
                    if (!b.pos(cursor.pos) || !b.get(b.r.u16(), cursor.charge) ||
                        !b.get(b.r.u16(), cursor.update_delay) || !b.get(b.r.u16(), cursor.decay_delay) ||
                        !b.get(b.r.u8(), faces)) return false;
                    if (faces != 0xff) cursor.faces = faces;
                }
                using gameplay::catalyst::Record;
                be.catalyst = count ? Record(std::move(cursors)) : Record::idle();
                if (!be.valid_catalyst()) return false;
            }
        }
        if (b.shriekers && be.kind == gameplay::BlockType::other) {
            bool active{};
            if (!b.get(b.r.boolean(), active)) return false;
            if (active) {
                gameplay::vibration::Shrieker record;
                bool pending{};
                if (!b.get(b.r.u8(), record.warning) || !b.get(b.r.boolean(), pending)) return false;
                if (pending) {
                    auto& p = record.pending.emplace();
                    auto& sig = p.signal;
                    protocol::Uuid source{};
                    std::int64_t selection{};
                    if (!b.get(b.r.f64(), sig.origin.x) || !b.get(b.r.f64(), sig.origin.y) ||
                        !b.get(b.r.f64(), sig.origin.z) || !b.get(b.r.uuid(), source) ||
                        !b.get(b.r.f32(), p.distance) || !b.get(b.r.i64(), selection) ||
                        !b.get(b.r.u8(), p.delay)) return false;
                    sig.event = gameplay::vibration::Event::tendrils;
                    sig.source = {source.high, source.low};
                    p.tick = std::bit_cast<std::uint64_t>(selection);
                }
                be.shrieker = gameplay::vibration::ShriekerRecord(std::move(record));
                if (!be.valid_shrieker()) return false;
            }
        }
        if (b.sensors && be.kind == gameplay::BlockType::other) {
            std::uint8_t active{};
            if (!b.get(b.r.u8(), active) || active > 2) return false;
            if (active) {
                gameplay::vibration::Sensor sensor{.calibrated = active == 2};
                bool pending{};
                if (!b.get(b.r.u8(), sensor.last) || !b.get(b.r.boolean(), pending)) return false;
                if (pending) {
                    auto& vibration = sensor.pending.emplace();
                    auto& sig = vibration.signal;
                    protocol::Uuid source{}, owner{};
                    std::uint8_t id{};
                    std::int64_t selection{};
                    if (!b.get(b.r.u8(), id) || !b.get(b.r.f64(), sig.origin.x) || !b.get(b.r.f64(), sig.origin.y) ||
                        !b.get(b.r.f64(), sig.origin.z) || !b.get(b.r.uuid(), source) || !b.get(b.r.uuid(), owner) ||
                        !b.get(b.r.f32(), vibration.distance) || !b.get(b.r.i64(), selection) ||
                        !b.get(b.r.u8(), vibration.delay)) return false;
                    sig.event = static_cast<gameplay::vibration::Event>(id);
                    sig.source = {source.high, source.low};
                    sig.projectile_owner = {owner.high, owner.low};
                    vibration.tick = std::bit_cast<std::uint64_t>(selection);
                }
                be.sensor = gameplay::vibration::SensorRecord(std::move(sensor));
                if (!be.valid_sensor()) return false;
            }
        }
        if (b.signs && be.kind == gameplay::BlockType::other) {
            std::uint8_t active{};
            if (!b.get(b.r.u8(), active) || active > 2) return false;
            if (active) {
                gameplay::SignText sign{.hanging = active == 2};
                std::int64_t hi{}, lo{};
                std::uint8_t waxed{};
                if (!b.get(b.r.u8(), waxed) || waxed > 1 || !b.get(b.r.i64(), hi) || !b.get(b.r.i64(), lo))
                    return false;
                sign.waxed = waxed != 0;
                sign.editor = {std::bit_cast<std::uint64_t>(hi), std::bit_cast<std::uint64_t>(lo)};
                for (auto* side : {&sign.front, &sign.back}) {
                    std::uint8_t glowing{};
                    if (!b.get(b.r.u8(), side->color) || !b.get(b.r.u8(), glowing) || glowing > 1) return false;
                    side->glowing = glowing != 0;
                    for (auto& line : side->lines) if (!b.get(b.r.string(1152), line)) return false;
                }
                be.sign = gameplay::SignRecord(std::move(sign));
                if (!be.valid_sign()) return false;
            }
        }
        if (b.campfires && be.kind == gameplay::BlockType::other) {
            std::uint8_t active{};
            if (!b.get(b.r.u8(), active) || active > 1) return false;
            if (active) {
                auto& clocks = be.campfire.emplace();
                for (auto& t : clocks.progress) if (!b.get(b.r.i32(), t)) return false;
                for (auto& t : clocks.total) if (!b.get(b.r.i32(), t)) return false;
                if (!be.valid_campfire()) return false;
            }
        }
        if (b.decorated_pots && be.kind == gameplay::BlockType::other) {
            std::uint8_t active{};
            if (!b.get(b.r.u8(), active) || active > 1) return false;
            if (active) {
                for (auto& item : be.pot_sherds.emplace()) {
                    std::int16_t value{};
                    if (!b.get(b.r.i16(), value)) return false;
                    item = std::bit_cast<std::uint16_t>(value);
                }
                if (!be.valid_pot()) return false;
            }
        }
        // At the earlier loot tag, a registered pot and an arbitrary
        // registered block still have the same base kind.
        if (!be.valid_loot()) return false;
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
        if (b.base >= static_cast<std::int32_t>(since)) return;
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
    if (b.base < 53) {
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

bool decode_swimming(BodyReader& b, gameplay::FishActivity& m) {
    bool present{};
    if (!b.get(b.r.boolean(), present)) return false;
    if (!present) return true;
    std::uint8_t goal{};
    if (!b.u64(m.leader.value) || !b.pos(m.target) || !b.pos(m.waypoint) ||
        !b.get(b.r.f32(), m.speed) || !b.get(b.r.u8(), goal) || !b.get(b.r.u8(), m.path_ticks) ||
        !b.get(b.r.u8(), m.repath_ticks) || !b.get(b.r.u8(), m.school_delay)) return false;
    m.goal = static_cast<gameplay::FishGoal>(goal);
    return m.present();
}

bool decode_line(BodyReader& b, gameplay::FishingPayload& line) {
    std::uint8_t state{}, flags{};
    protocol::Uuid owner, target;
    std::int64_t entity{};
    if (!b.get(b.r.uuid(), owner) || !b.get(b.r.uuid(), target) || !b.get(b.r.i64(), entity) ||
        !b.get(b.r.f32(), line.yaw) || !b.get(b.r.f32(), line.pitch) || !b.get(b.r.f32(), line.angle) ||
        !b.get(b.r.u16(), line.wait) || !b.get(b.r.u16(), line.approach) || !b.get(b.r.u16(), line.nibble) ||
        !b.get(b.r.u16(), line.ground_ticks) || !b.get(b.r.u8(), line.out_of_water) ||
        !b.get(b.r.u8(), line.luck) || !b.get(b.r.u8(), line.lure) || !b.get(b.r.u8(), state) ||
        !b.get(b.r.boolean(), line.open_water) || !b.get(b.r.u8(), flags) || flags > 3) return false;
    line.left_owner = flags & 1;
    line.submerged = flags & 2;
    line.owner = {owner.high, owner.low};
    line.target_player = {target.high, target.low};
    line.target.value = static_cast<std::uint64_t>(entity);
    line.state = static_cast<gameplay::FishingState>(state);
    return line.valid();
}

bool decode_cloud(BodyReader& b, gameplay::AreaCloudPayload& cloud) {
    bool lingering{};
    if (b.lingering_clouds && !b.get(b.r.boolean(), lingering)) return false;
    std::uint8_t mode{};
    if (b.fireballs && (!b.get(b.r.u8(), mode) || mode > std::to_underlying(gameplay::DragonCloud::perched))) return false;
    cloud.dragon_mode = static_cast<gameplay::DragonCloud>(mode);
    if (!b.get(b.r.u16(), cloud.age) || !b.get(b.r.f32(), cloud.radius)) return false;
    if (lingering) {
        auto& data = cloud.potion.edit();
        protocol::Uuid owner;
        std::int32_t color{};
        std::uint8_t count{};
        if (cloud.dragon_breath() || !b.stack(data.potion) || data.potion.item != gameplay::items::lingering_potion ||
            !b.get(b.r.uuid(), owner) || !b.get(b.r.i32(), color) || !b.get(b.r.u8(), count) || count > 4) return false;
        data.owner = {owner.high, owner.low};
        data.color = std::bit_cast<std::uint32_t>(color);
        cloud.victims.resize(count);
    } else if (cloud.dragon_breath()) {
        std::uint16_t count{};
        protocol::Uuid owner;
        if (!b.get(b.r.uuid(), owner) || !b.get(b.r.u16(), count) || count > b.r.remaining() / 19) return false;
        cloud.dragon_owner = {owner.high, owner.low};
        cloud.victims.resize(count);
    } else {
        std::uint8_t count{};
        if (!decode_effects(b, cloud.effects) || !b.get(b.r.u8(), count) || count > 3) return false;
        cloud.victims.resize(count);
    }
    for (auto& v : cloud.victims) {
        // Two fixed-width words hold a player key or zero and a runtime entity ID.
        protocol::Uuid key;
        if (!b.get(b.r.boolean(), v.player) || !b.get(b.r.uuid(), key) ||
            !b.get(b.r.u16(), v.until)) return false;
        v.high = key.high;
        v.low = key.low;
    }
    return cloud.valid();
}

bool decode_hostile_clocks(BodyReader& b, gameplay::Entity& e, auto& c, std::uint16_t flags, bool follow) {
    std::uint8_t contact{};
    protocol::Uuid target;
    auto& a = c.activity;
    if (!b.get(b.r.f32(), c.yaw) || !b.get(b.r.f32(), c.pitch) || !b.get(b.r.f32(), c.head_yaw) ||
        !b.get(b.r.f32(), c.health) || !b.get(b.r.u8(), c.hurt_time) || !b.get(b.r.u8(), c.death_time) ||
        !b.get(b.r.u8(), c.player_credit) || !b.get(b.r.uuid(), target) || !b.get(b.r.f32(), a.last_hit) ||
        !b.get(b.r.u16(), a.idle_ticks) || !b.get(b.r.u8(), a.attack_delay) || !b.get(b.r.u8(), a.unseen) ||
        !b.get(b.r.u8(), a.search_delay) || !b.get(b.r.u8(), a.waypoint) || !b.get(b.r.u16(), a.arrow_fire) ||
        !b.get(b.r.i32(), e.air) || !b.get(b.r.i32(), e.frozen_ticks) ||
        !b.get(b.r.u8(), contact) || contact > 7) return false;
    c.no_ai = flags & 1;
    c.no_gravity = flags & 2;
    c.persistent = flags & 4;
    c.left_handed = flags & 8;
    c.silent = flags & 16;
    c.invulnerable = flags & 32;
    c.glowing = flags & 64;
    if (follow && !b.get(b.r.f64(), c.follow_bonus.emplace())) return false;
    a.target = {target.high, target.low};
    e.contact = {static_cast<gameplay::CreatureDrag>(contact & 3u), (contact & 4u) != 0};
    return e.contact.valid(e.frozen_ticks);
}

bool decode_doors(BodyReader& b, gameplay::DoorKeeping& m) {
    std::uint8_t count{};
    if (!b.get(b.r.u8(), count) || count > 1 + m.doors.size()) return false;
    if (!count) return true;
    if (!b.get(b.r.u8(), m.wait) || !b.pos(m.ahead.emplace())) return false;
    for (std::size_t i = 0; i + 1 < count; ++i) if (!b.pos(m.doors[i].emplace())) return false;
    return m.valid();
}

bool decode_creeper(BodyReader& b, gameplay::Entity& e, gameplay::CreeperPayload& c, entity::Uuid victim) {
    std::uint16_t flags{}, fuse{};
    if (!b.get(b.r.u16(), flags) || flags > 2047 || !b.get(b.r.u16(), fuse) ||
        !b.get(b.r.u16(), c.swell) || !b.get(b.r.u8(), c.explosion_radius)) return false;
    c.powered = flags & 128;
    c.ignited = flags & 256;
    c.swell_dir = flags & 512 ? 1 : -1;
    c.fuse = std::bit_cast<std::int16_t>(fuse);
    if (!decode_hostile_clocks(b, e, c, flags, (flags & 1024) != 0)) return false;
    c.activity.victim = victim;
    return gameplay::sound_body(c, b.raised, [](const auto& body) { return body.valid(); });
}

bool decode_warden(BodyReader& b, gameplay::WardenState& state) {
    std::uint8_t action{};
    if (!b.get(b.r.u16(), state.dig_cooldown) || !b.get(b.r.u16(), state.sonic_cooldown) ||
        !b.get(b.r.u16(), state.sniff_cooldown) || !b.get(b.r.u8(), state.vibration_cooldown) ||
        !b.get(b.r.u8(), state.projectile_cooldown) || !b.get(b.r.u8(), state.touch_cooldown) ||
        !b.get(b.r.u8(), state.visible_anger) ||
        !b.get(b.r.u8(), action) || !b.get(b.r.u8(), state.action_ticks) ||
        !b.get(b.r.u8(), state.disturbance_ticks)) return false;
    state.action = static_cast<gameplay::WardenAction>(action);
    if (state.disturbance_ticks && (!b.get(b.r.i32(), state.disturbance.x) ||
        !b.get(b.r.i32(), state.disturbance.y) || !b.get(b.r.i32(), state.disturbance.z))) return false;
    std::uint16_t count{};
    if (!b.get(b.r.u16(), count) || count > b.r.remaining() / 17) return false;
    state.suspects.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        protocol::Uuid key{};
        std::uint8_t score{};
        if (!b.get(b.r.uuid(), key) || !b.get(b.r.u8(), score)) return false;
        state.suspects.push_back({{key.high, key.low}, score});
    }
    bool listening{};
    if (!b.get(b.r.boolean(), listening)) return false;
    if (listening) {
        auto& p = state.pending.emplace();
        auto& sig = p.signal;
        protocol::Uuid source{}, owner{};
        std::uint8_t event{};
        std::int64_t tick{};
        if (!b.get(b.r.u8(), event) || !b.get(b.r.f64(), sig.origin.x) || !b.get(b.r.f64(), sig.origin.y) ||
            !b.get(b.r.f64(), sig.origin.z) || !b.get(b.r.uuid(), source) || !b.get(b.r.uuid(), owner) ||
            !b.get(b.r.f32(), p.distance) || !b.get(b.r.i64(), tick) || !b.get(b.r.u8(), p.delay)) return false;
        sig.event = static_cast<gameplay::vibration::Event>(event);
        sig.source = {source.high, source.low};
        sig.projectile_owner = {owner.high, owner.low};
        p.tick = std::bit_cast<std::uint64_t>(tick);
    }
    return state.valid();
}

bool decode_village(BodyReader& b, gameplay::VillageState& v, bool infected) {
    auto& p = v.profile;
    std::uint8_t type{}, job{}, count{}, flags{};
    if (!b.get(b.r.u8(), type) || !b.get(b.r.u8(), job) || !b.get(b.r.u8(), p.data.level) ||
        !b.get(b.r.i32(), p.data.xp) || !b.get(b.r.u8(), count)) return false;
    p.data.type = static_cast<contracts::VillagerType>(type);
    p.data.job = static_cast<contracts::Profession>(job);
    if (!p.data.valid()) return false;
    for (unsigned i = 0; i < count; ++i) {
        auto& offer = p.offers.emplace_back();
        if (!b.stack(offer.buy) || !b.stack(offer.second) || !b.stack(offer.sell) ||
            !b.get(b.r.i32(), offer.uses) || !b.get(b.r.i32(), offer.max_uses) ||
            !b.get(b.r.i32(), offer.xp) || !b.get(b.r.i32(), offer.demand) ||
            !b.get(b.r.i32(), offer.special_price) || !b.get(b.r.f32(), offer.price_multiplier) ||
            !b.get(b.r.boolean(), offer.reward) || !offer.valid()) return false;
    }
    std::uint16_t gossip_count{};
    if (!b.get(b.r.u16(), gossip_count) || gossip_count > 256) return false;
    for (unsigned i = 0; i < gossip_count; ++i) {
        auto& gossip = v.gossips.emplace_back();
        protocol::Uuid key;
        std::uint8_t kind{};
        if (!b.get(b.r.uuid(), key) || !b.get(b.r.u8(), kind) || !b.get(b.r.i32(), gossip.value)) return false;
        gossip.type = static_cast<gameplay::GossipType>(kind);
        gossip.target = {key.high, key.low};
    }
    for (auto& attribute : v.attributes) if (!b.get(b.r.u8(), attribute)) return false;
    if (!b.get(b.r.u8(), flags)) return false;
    if (flags & 128) {
        std::uint8_t extra{};
        if (infected || !b.get(b.r.u8(), extra) || !extra || extra > 63) return false;
        if ((extra & 1) && (!b.u64(v.mate.value) || !v.mate.value)) return false;
        if ((extra & 2) && !b.get(b.r.i64(), v.stock_day.emplace())) return false;
        v.released_work = extra & 4;
        v.returning_home = extra & 8;
        if ((extra & 16) && (!b.get(b.r.u8(), v.skipped_jobs) || !v.skipped_jobs)) return false;
        if ((extra & 32) && (!b.get(b.r.u16(), v.gift_delay) || !v.gift_delay)) return false;
    }
    if ((flags & 64) && (!infected || !b.get(b.r.u8(), v.attack_attribute) || !v.attack_attribute)) return false;
    v.speed_attribute = flags & 1;
    v.cooled = flags & 2;
    v.empty_offers = flags & 4;
    v.empty_gossips = flags & 8;
    v.can_pick_up = flags & 16;
    v.sleeping = flags & 32;
    if (infected) {
        protocol::Uuid key;
        if (!b.get(b.r.i32(), v.curing) || !b.get(b.r.uuid(), key)) return false;
        v.healer = {key.high, key.low};
        return v.valid(true);
    }
    if (!b.get(b.r.u8(), count) || count > 8) return false;
    for (unsigned i = 0; i < count; ++i) if (!b.stack(v.inventory.emplace_back())) return false;
    bool present{};
    for (auto* point : {&v.home, &v.work, &v.meeting, &v.potential_job}) {
        if (!b.get(b.r.boolean(), present)) return false;
        if (!present) continue;
        auto& site = point->emplace();
        auto& cell = site.position;
        std::uint8_t dimension{};
        if (!b.get(b.r.u8(), dimension) || !b.get(b.r.i32(), cell.x) || !b.get(b.r.i32(), cell.y) ||
            !b.get(b.r.i32(), cell.z)) return false;
        site.dimension = static_cast<contracts::DimensionId>(dimension);
    }
    for (auto* clock : {&v.last_work, &v.last_slept, &v.last_woken})
        if (!b.get(b.r.boolean(), present) || (present && !b.get(b.r.i64(), clock->emplace()))) return false;
    return b.get(b.r.i64(), v.restock) && b.get(b.r.i64(), v.decay) && b.get(b.r.i32(), v.age) &&
           b.get(b.r.i32(), v.forced_age) && b.get(b.r.u16(), v.golem_delay) && b.get(b.r.u16(), v.panic) &&
           b.get(b.r.u16(), v.breeding) && b.get(b.r.u16(), v.assignment) && b.get(b.r.u8(), v.food) &&
           b.get(b.r.u8(), v.restocks) && b.get(b.r.u8(), v.promotion) && b.get(b.r.u8(), v.refusal) &&
           b.get(b.r.u8(), v.restored_hurt) && v.valid(false);
}

bool decode_equipment(BodyReader& b, gameplay::EquipmentState& a, contracts::GroundSpecies type) {
    const auto get = [&]<class T>(T& x) -> bool {
        if constexpr (std::same_as<T, contracts::ItemStack>) return b.stack(x);
        else if constexpr (std::same_as<T, contracts::PlayerKey>) {
            protocol::Uuid key{};
            if (!b.get(b.r.uuid(), key)) return false;
            x = {key.high, key.low};
            return true;
        } else if constexpr (std::same_as<T, bool>) return b.get(b.r.boolean(), x);
        else if constexpr (std::same_as<T, std::uint8_t>) return b.get(b.r.u8(), x);
        else if constexpr (std::same_as<T, std::uint16_t>) return b.get(b.r.u16(), x);
        else if constexpr (std::same_as<T, std::uint32_t>) {
            std::int32_t v{};
            if (!b.get(b.r.i32(), v)) return false;
            x = std::bit_cast<std::uint32_t>(v);
            return true;
        } else if constexpr (std::same_as<T, std::int32_t>) return b.get(b.r.i32(), x);
        else if constexpr (std::same_as<T, std::int64_t>) return b.get(b.r.i64(), x);
        else if constexpr (std::same_as<T, float>) return b.get(b.r.f32(), x);
        else if constexpr (std::same_as<T, double>) return b.get(b.r.f64(), x);
        else static_assert(false, "unknown equipment field");
    };
    a.profile = contracts::EquipmentProfile::initial(type);
    if (!contracts::equipment_record(a.profile, get)) return false;
    if (gameplay::uses_aim(type)) {
        gameplay::AimState aim;
        if (!gameplay::aim_record(aim, type, get) || !aim.valid(type)) return false;
        if (aim != gameplay::AimState{}) a.aim.edit() = aim;
    }
    if (contracts::raider_species(type) &&
        (!get(a.casting) || !get(a.warmup) || !get(a.sight) || !get(a.conjure) ||
         !get(a.secondary) || !get(a.primary) || !get(a.last_blind))) return false;
    if (a.casting == 3 && a.warmup && !get(a.wool_target)) return false;
    for (std::size_t i = 0; i < a.rider_fields(); ++i) if (!get(a.riders[i])) return false;
    if (type == contracts::GroundSpecies::happy_ghast) {
        bool goal{};
        if (!get(a.flight_delay) || !get(a.descending) || !get(a.standing_player) || !get(goal)) return false;
        if (goal) {
            auto& point = a.flight_goal.emplace();
            if (!get(point.x) || !get(point.y) || !get(point.z)) return false;
        }
    }
    if (contracts::llama_species(type)) {
        if (!get(a.spit_delay)) return false;
        protocol::Uuid owner{};
        if (a.spit_delay && !b.get(b.r.uuid(), owner)) return false;
        a.spit_target = {owner.high, owner.low};
    }
    if (type == contracts::GroundSpecies::allay) {
        bool present{};
        if (!get(present)) return false;
        if (present) {
            auto& p = a.music.emplace();
            if (!get(p.x) || !get(p.y) || !get(p.z)) return false;
        }
        if (!get(present)) return false;
        if (present) {
            auto& n = a.note.emplace();
            n.signal.event = gameplay::vibration::Event::note_block_play;
            auto& p = n.signal.origin;
            std::int64_t tick{};
            protocol::Uuid source{};
            if (!get(p.x) || !get(p.y) || !get(p.z) || !b.get(b.r.uuid(), source) ||
                !get(tick) || tick < 0 || !get(n.distance) || !get(n.delay)) return false;
            n.signal.source = {source.high, source.low};
            n.tick = static_cast<contracts::Tick>(tick);
        }
    }
    if (!get(a.refuse)) return false;
    return b.u64(a.mate.value) && get(a.admire) && get(a.flee) && get(a.hunting_delay) &&
           get(a.celebration) && get(a.restored_hurt) && get(a.hit_window) && get(a.courtship) &&
           get(a.graze) && get(a.rear) && get(a.mouth) && get(a.dash) && get(a.jump) && get(a.charge) &&
           get(a.cooled) && get(a.dancing) && get(a.charging) && get(a.saddled_jump) && a.valid(type);
}
bool decode_ground_mob(BodyReader& b, gameplay::Entity& e, gameplay::GroundMobPayload& c,
                       gameplay::EntityKind kind) {
    std::uint16_t flags{};
    if (!b.get(b.r.u16(), flags) || flags > 1023) return false;
    c.player_created = flags & 128;
    if (flags & 512) {
        protocol::Uuid victim{};
        if (!b.get(b.r.uuid(), victim) || (!victim.high && !victim.low)) return false;
        c.victim = {victim.high, victim.low};
    }
    if (kind == gameplay::EntityKind::blaze || kind == gameplay::EntityKind::ghast) {
        std::uint8_t memory{};
        if (!b.get(b.r.u8(), memory) || memory & 0xc0 || (memory & 15) > 10) return false;
        auto& a = c.edit_airborne();
        a.restored_hurt = memory & 15;
        a.speed_attribute = memory & 16;
        a.cooled = memory & 32;
    }
    if (kind == gameplay::EntityKind::silverfish) {
        if (!b.get(b.r.u8(), c.wake_ticks)) return false;
    } else if (gameplay::equipped_kind(kind)) {
        auto& gear = c.edit_equipped();
        if (!decode_equipment(b, gear, gameplay::ground_species(kind))) return false;
        if (kind == gameplay::EntityKind::wandering_trader &&
            (!decode_village(b, gear.market.edit(), false) || !b.get(b.r.u8(), gear.drink) ||
             !gear.valid(contracts::GroundSpecies::wandering_trader))) return false;
        if (kind == gameplay::EntityKind::strider &&
            (!b.get(b.r.u16(), gear.boost) || !b.get(b.r.u16(), gear.remaining) ||
             !b.get(b.r.boolean(), gear.shivering) || !gear.valid(contracts::GroundSpecies::strider))) return false;
        if (kind == gameplay::EntityKind::piglin || kind == gameplay::EntityKind::piglin_brute) {
            if (!b.get(b.r.u16(), c.anger_time)) return false;
            if (c.anger_time) {
                protocol::Uuid angry{};
                if (!b.get(b.r.uuid(), angry)) return false;
                c.angry_at = {angry.high, angry.low};
            }
        }
        if (kind == gameplay::EntityKind::skeleton_horse &&
            (!b.u64(gear.jockey.value) || !b.get(b.r.u8(), c.spawn_guard))) return false;
        if (kind == gameplay::EntityKind::ravager && !b.u64(gear.jockey.value)) return false;
        if ((kind == gameplay::EntityKind::piglin || (b.raider_pauses && raider_rests(kind))) &&
            !b.get(b.r.u8(), gear.shot_delay)) return false;
        if (kind == gameplay::EntityKind::piglin || kind == gameplay::EntityKind::hoglin) {
            bool present{};
            if (!b.get(b.r.u8(), gear.repellent_ticks) || !b.get(b.r.boolean(), present)) return false;
            if (present) {
                auto& point = gear.repellent.emplace();
                if (!b.get(b.r.i32(), point.x) || !b.get(b.r.i32(), point.y) || !b.get(b.r.i32(), point.z)) return false;
            }
        }
    } else if (kind == gameplay::EntityKind::villager) {
        if (!decode_village(b, c.edit_villager(), false)) return false;
    } else if (kind == gameplay::EntityKind::breeze) {
        auto& a = c.edit_breeze();
        std::uint8_t memory{};
        if (!b.get(b.r.u8(), memory) || !b.get(b.r.u16(), a.jump_cooldown) ||
            !b.get(b.r.u8(), a.shoot) || !b.get(b.r.u8(), a.charging) || !b.get(b.r.u8(), a.recovering) ||
            !b.get(b.r.u8(), a.shoot_cooldown) || !b.get(b.r.u8(), a.inhaling) || !b.get(b.r.u8(), a.sliding))
            return false;
        a.restored_hurt = memory & 15;
        a.speed_attribute = memory & 16;
        a.cooled = memory & 32;
        a.reversed_attributes = memory & 128;
        if (memory & 64) {
            auto& p = a.landing.emplace();
            if (!b.get(b.r.i32(), p.x) || !b.get(b.r.i32(), p.y) || !b.get(b.r.i32(), p.z)) return false;
        }
    } else if (kind == gameplay::EntityKind::witch) {
        auto& a = c.edit_witch();
        std::uint8_t memory{}, drink{};
        if (!b.get(b.r.u8(), memory) || memory & 0x80 || !b.get(b.r.u8(), drink) ||
            !b.get(b.r.u8(), a.remaining) || !b.get(b.r.u8(), a.next_throw) || !b.get(b.r.u8(), a.seen))
            return false;
        a.restored_hurt = memory & 15;
        a.speed_attribute = memory & 16;
        a.cooled = memory & 32;
        a.can_join_raid = memory & 64;
        a.drink = static_cast<gameplay::WitchDrink>(drink);
    } else if (kind == gameplay::EntityKind::cat) {
        auto& a = c.edit_cat();
        auto& p = a.profile;
        std::uint8_t memory{}, variant{}, traits{};
        if (!b.get(b.r.u8(), memory) || memory & 0xc0 || !b.get(b.r.u8(), variant) ||
            !b.get(b.r.u8(), p.collar) || !b.get(b.r.u8(), traits) || traits & 0x80 ||
            !b.get(b.r.i32(), p.age) || !b.get(b.r.i32(), p.forced_age) || !b.get(b.r.u16(), p.in_love) ||
            !b.get(b.r.u8(), a.courtship) || !b.get(b.r.u8(), a.follow_delay) || !b.get(b.r.u8(), a.flee_ticks))
            return false;
        a.restored_hurt = memory & 15;
        a.speed_attribute = memory & 16;
        a.cooled = memory & 32;
        p.variant = static_cast<contracts::CatVariant>(variant);
        p.sitting = traits & 1;
        a.sitting_pose = traits & 8;
        a.crouching = traits & 16;
        a.sprinting = traits & 32;
        protocol::Uuid key{};
        if (traits & 2) {
            if (!b.get(b.r.uuid(), key)) return false;
            p.owner = contracts::PlayerKey{key.high, key.low};
        }
        if (traits & 4) {
            if (!b.get(b.r.uuid(), key)) return false;
            p.love_cause = contracts::PlayerKey{key.high, key.low};
        }
        if (traits & 64) {
            if (!b.get(b.r.uuid(), key) || (!key.high && !key.low)) return false;
            a.mate = {key.high, key.low};
        }
    } else if (kind == gameplay::EntityKind::blaze) {
        auto& a = c.edit_airborne();
        if (!b.get(b.r.u8(), a.volley) || !b.get(b.r.u8(), a.next_shot) ||
            !b.get(b.r.u8(), a.height_delay) || !b.get(b.r.f32(), a.height_offset)) return false;
    } else if (kind == gameplay::EntityKind::ghast) {
        auto& a = c.edit_airborne();
        std::uint8_t charge{};
        bool steering{};
        if (!b.get(b.r.u8(), a.power) || !b.get(b.r.u8(), charge) ||
            !b.get(b.r.u8(), a.move_delay) || !b.get(b.r.boolean(), steering)) return false;
        a.charge = std::bit_cast<std::int8_t>(charge);
        if (steering) {
            auto& point = a.destination.emplace();
            if (!b.get(b.r.f64(), point.x) || !b.get(b.r.f64(), point.y) || !b.get(b.r.f64(), point.z)) return false;
        }
    } else if (kind == gameplay::EntityKind::warden) {
        if (!decode_warden(b, c.warden.edit())) return false;
    } else if (kind == gameplay::EntityKind::slime || kind == gameplay::EntityKind::magma_cube) {
        std::uint8_t size{};
        if (!b.get(b.r.u8(), size) || !b.get(b.r.u8(), c.slime.jump_delay) ||
            !b.get(b.r.u8(), c.slime.turn_delay)) return false;
        c.slime.size = size & 127;
        c.slime.was_on_ground = size & 128;
    } else {
        if (!b.get(b.r.u16(), c.anger_time)) return false;
        if (c.anger_time) {
            protocol::Uuid angry{};
            if (!b.get(b.r.uuid(), angry)) return false;
            c.angry_at = {angry.high, angry.low};
        }
    }
    if (kind == gameplay::EntityKind::enderman) {
        std::int32_t raw{};
        std::uint8_t bits{};
        auto& state = c.enderman;
        if (!b.get(b.r.i32(), raw) || !b.get(b.r.u8(), state.gaze_ticks) ||
            !b.get(b.r.u8(), state.chase_ticks) || !b.get(b.r.u8(), bits) || (bits >> 2) > 10) return false;
        const auto carried = gameplay::BlockState::decode(static_cast<std::uint32_t>(raw));
        if (!carried) return false;
        state.carried = *carried;
        state.stared = bits & 1;
        state.aggressive = bits & 2;
        state.restored_hurt = bits >> 2;
    }
    return decode_hostile_clocks(b, e, c, flags, (flags & 256) != 0) &&
           gameplay::sound_body(c, b.raised, [&](const auto& body) { return body.valid(kind); });
}

bool decode_spider(BodyReader& b, gameplay::Entity& e, gameplay::SpiderPayload& c, gameplay::EntityKind kind, entity::Uuid victim) {
    std::uint16_t flags{};
    if (!b.get(b.r.u16(), flags) || flags > 511) return false;
    c.climbing = flags & 128;
    if (!decode_hostile_clocks(b, e, c, flags, (flags & 256) != 0)) return false;
    c.activity.victim = victim;
    return gameplay::sound_body(c, b.raised, [&](const auto& body) { return body.valid(kind); });
}

bool decode_fish(BodyReader& b, gameplay::Entity& e, gameplay::FishPayload& f, contracts::FishSpecies species) {
    std::uint16_t fire{};
    std::uint8_t flags{}, contact{};
    if (!b.get(b.r.u8(), flags) || !b.get(b.r.f32(), f.yaw) || !b.get(b.r.f32(), f.pitch) ||
        !b.get(b.r.f32(), f.head_yaw) || !b.get(b.r.f32(), f.health) || !b.get(b.r.f32(), f.last_hit) ||
        !b.get(b.r.u16(), fire) || !b.get(b.r.u16(), f.idle_ticks) ||
        !b.get(b.r.u8(), f.hurt_time) || !b.get(b.r.u8(), f.death_time) ||
        !b.get(b.r.u8(), f.player_credit) || !b.get(b.r.u8(), f.restored_hurt) ||
        !b.get(b.r.i32(), e.air) || !b.get(b.r.i32(), e.frozen_ticks) ||
        !b.get(b.r.u8(), contact) || contact > 31) return false;
    f.speed_attribute = contact & 8;
    f.zero_chances = contact & 16;
    f.fire = std::bit_cast<std::int16_t>(fire);
    f.from_bucket = flags & 1;
    f.no_ai = flags & 2;
    f.no_gravity = flags & 4;
    f.persistent = flags & 8;
    f.left_handed = flags & 16;
    f.silent = flags & 32;
    f.invulnerable = flags & 64;
    f.glowing = flags & 128;
    e.contact = {static_cast<gameplay::CreatureDrag>(contact & 3u), (contact & 4u) != 0};
    if (!e.contact.valid(e.frozen_ticks)) return false;
    if ((species == contracts::FishSpecies::salmon || species == contracts::FishSpecies::tropical_fish) &&
        !b.get(b.r.i32(), f.variant)) return false;
    if (species == contracts::FishSpecies::pufferfish &&
        (!b.get(b.r.u8(), f.puff) || !b.get(b.r.u8(), f.inflate_ticks) || !b.get(b.r.u8(), f.deflate_ticks))) return false;
    bool follow{};
    if (!b.get(b.r.boolean(), follow) || (follow && !b.get(b.r.f64(), f.follow_bonus.emplace()))) return false;
    if (b.fish_activity && !decode_swimming(b, f.activity)) return false;
    return gameplay::sound_body(f, b.raised, [&](const auto& body) { return body.valid(species); });
}

template<class Body>
bool decode_undead(BodyReader& b, gameplay::Entity& e, Body& z, gameplay::EntityKind kind) {
    if (b.undead_archive && kind != gameplay::EntityKind::zombie_villager) {
        if (!b.get(b.r.boolean(), z.cooled)) return false;
        if (kind == gameplay::EntityKind::skeleton && !b.get(b.r.u8(), z.spawn_guard)) return false;
        for (auto& id : z.attributes) {
            if (!b.get(b.r.u8(), id)) return false;
            if (!id) break;
        }
    }
    constexpr bool skeleton = std::is_same_v<Body, gameplay::SkeletonPayload>;
    const bool drowned = kind == gameplay::EntityKind::drowned;
    std::uint8_t flags{}, contact{}, profile{};
    protocol::Uuid target;
    auto& a = z.activity;
    if (!b.get(b.r.u8(), flags) || !b.get(b.r.f32(), z.yaw) || !b.get(b.r.f32(), z.pitch) ||
        !b.get(b.r.f32(), z.head_yaw) || !b.get(b.r.f32(), z.health)) return false;
    if constexpr (skeleton) {
        if (flags & 64) return false;
        z.sheared = flags & 1;
        if (kind == gameplay::EntityKind::skeleton &&
            (!b.get(b.r.i32(), z.in_snow_time) || !b.get(b.r.i32(), z.conversion_time))) return false;
    } else {
        z.baby = flags & 1;
        z.can_break_doors = flags & 64;
        if ((kind == gameplay::EntityKind::zombie || kind == gameplay::EntityKind::husk) &&
            (!b.get(b.r.i32(), z.in_water_time) || !b.get(b.r.i32(), z.conversion_time))) return false;
    }
    if (!b.get(b.r.u8(), z.hurt_time) || !b.get(b.r.u8(), z.death_time) ||
        !b.get(b.r.u8(), z.player_credit) || !b.get(b.r.u8(), z.restored_hurt) || !b.get(b.r.uuid(), target) ||
        !b.get(b.r.f32(), a.last_hit) || !b.get(b.r.u16(), a.idle_ticks) || !b.get(b.r.u8(), a.attack_delay) ||
        !b.get(b.r.u8(), a.unseen) || !b.get(b.r.u8(), a.search_delay) || !b.get(b.r.u8(), a.waypoint) ||
        !b.get(b.r.u16(), a.arrow_fire) || !b.get(b.r.i32(), e.air) || !b.get(b.r.i32(), e.frozen_ticks) ||
        !b.get(b.r.u8(), contact) || contact > 7 || !b.get(b.r.u8(), profile) ||
        profile > (drowned || skeleton ? 63 : 31) || (skeleton && (profile & 16))) return false;
    z.no_ai = flags & 2;
    z.no_gravity = flags & 4;
    z.persistent = flags & 8;
    z.left_handed = flags & 16;
    z.can_pick_up_loot = flags & 32;
    z.aggressive = flags & 128;
    a.target = {target.high, target.low};
    e.contact = {static_cast<gameplay::CreatureDrag>(contact & 3u), (contact & 4u) != 0};
    if (!e.contact.valid(e.frozen_ticks)) return false;
    if (!profile) return true;
    gameplay::UndeadProfile p;
    if (profile & 1) {
        std::uint8_t slots{};
        if (!b.get(b.r.u8(), slots) || !slots || slots > 63) return false;
        for (std::size_t i = 0; i < p.equipment.size(); ++i)
            if ((slots & (1u << i)) && (!b.stack(p.equipment[i]) || p.equipment[i].empty())) return false;
    }
    if (profile & 2) {
        std::uint8_t chances{};
        if (!b.get(b.r.u8(), chances) || !chances || chances > 63) return false;
        for (std::size_t i = 0; i < p.drop_chances.size(); ++i)
            if ((chances & (1u << i)) && (!b.get(b.r.f32(), p.drop_chances[i]) || !p.drop_chances[i])) return false;
    }
    if ((profile & 4) && !b.get(b.r.f64(), p.follow_bonus.emplace())) return false;
    if ((profile & 8) && !b.get(b.r.f64(), p.knockback_bonus.emplace())) return false;
    if ((profile & 16) && !b.get(b.r.f64(), p.reinforcements.emplace())) return false;
    if (profile & 32) {
        if constexpr (skeleton) {
            if (!b.get(b.r.u8(), z.draw) || !b.get(b.r.u8(), z.shot_delay) || !b.get(b.r.u8(), z.sight_ticks) ||
                (!z.draw && !z.shot_delay && !z.sight_ticks)) return false;
        } else if (!b.get(b.r.u8(), z.throw_delay) || !b.get(b.r.u8(), z.sight_ticks) ||
                   (!z.throw_delay && !z.sight_ticks)) return false;
    }
    return z.loadout.set(std::move(p)) && z.loadout.present();
}

bool read_impact(BodyReader& b, gameplay::BlockState& impact) {
    std::int32_t raw{};
    if (!b.get(b.r.i32(), raw)) return false;
    const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(raw));
    if (!state || state->is_air() || state->is_unloaded()) {
        b.error = "invalid projectile impact";
        return false;
    }
    impact = *state;
    return true;
}

bool decode_tags(BodyReader& b, gameplay::EntityTags& out) {
    std::size_t count{};
    if (!b.get(b.r.length(gameplay::EntityTags::max_count, 1), count)) return false;
    std::vector<std::string> names(count);
    auto remaining = gameplay::EntityTags::max_bytes;
    for (auto& name : names) {
        if (!b.get(b.r.string(std::min(remaining, gameplay::EntityTags::max_string)), name) ||
            name.size() > remaining) return false;
        remaining -= name.size();
    }
    auto tags = gameplay::EntityTags::make(std::move(names));
    if (!tags) return false;
    out = std::move(*tags);
    return true;
}

bool decode_riders(BodyReader& b, gameplay::Entity& e) {
    std::uint8_t count{};
    if (!b.get(b.r.u8(), count) || count > gameplay::RiderList::most) return false;
    if (!count) return true;
    auto& seats = e.aboard.edit().seats;
    seats.resize(count);
    for (auto& seat : seats) {
        bool user{};
        std::int64_t hi{}, lo{};
        if (!b.get(b.r.boolean(), user) || !b.get(b.r.i64(), hi) || (user && !b.get(b.r.i64(), lo))) return false;
        if (user) seat.player = {std::bit_cast<std::uint64_t>(hi), std::bit_cast<std::uint64_t>(lo)};
        else seat.creature.value = std::bit_cast<std::uint64_t>(hi);
    }
    return e.aboard.read().valid(e.id);
}

// Duplicates, malformed ids and numbers that are not finite are refused by
// the list itself.
bool read_attributes(BodyReader& b, contracts::SavedAttributes& out) {
    std::uint8_t count{};
    if (!b.get(b.r.u8(), count) || count > contracts::attribute_keys) return false;
    std::vector<contracts::SavedAttribute> entries(count);
    for (auto& entry : entries) {
        std::uint8_t key{}, modifiers{};
        bool base{};
        if (!b.get(b.r.u8(), key) || key >= contracts::attribute_keys || !b.get(b.r.boolean(), base) ||
            (base && !b.get(b.r.f64(), entry.base.emplace())) || !b.get(b.r.u8(), modifiers) ||
            modifiers > contracts::SavedAttributes::max_modifiers) return false;
        entry.key = static_cast<contracts::AttributeKey>(key);
        entry.modifiers.resize(modifiers);
        for (auto& m : entry.modifiers) {
            std::uint8_t operation{};
            if (!b.get(b.r.string(contracts::SavedAttributes::max_id), m.id) || !b.get(b.r.f64(), m.amount) ||
                !b.get(b.r.u8(), operation) || operation > 7 || (operation & 3) == 3) return false;
            m.operation = static_cast<contracts::AttributeOperation>(operation & 3);
            m.derived = operation & 4;
        }
    }
    auto list = contracts::SavedAttributes::make(std::move(entries));
    if (!list) return false;
    out = std::move(*list);
    return true;
}

bool decode_actor_name(BodyReader& b, contracts::ComponentPatch& text) {
    std::int32_t release{};
    protocol::Bytes bytes;
    if (!b.get(b.r.varint(), release) || (release != 769 && release != 772) ||
        !b.get(b.r.prefixed_bytes(1U << 20), bytes)) return false;
    text = contracts::ComponentPatch::make(release,
        {{gameplay::AnimalName::custom_name, std::move(bytes)}}, {}, {});
    return canonical_name(text);
}

bool read_locator(BodyReader& b, gameplay::ActorState<contracts::LocatorSettings>& state, bool player) {
    std::uint8_t mask{};
    if (!b.get(b.r.u8(), mask)) return false;
    if (!mask) return true;
    auto& s = state.edit();
    if (mask > 15 ||
        ((mask & 1) && !b.get(b.r.i32(), s.icon.color.emplace())) ||
        ((mask & 2) && (!b.get(b.r.string(contracts::max_storage_id_bytes), s.icon.style) || s.icon.style.empty())) ||
        ((mask & 4) && !b.get(b.r.f64(), s.transmit.emplace())) ||
        ((mask & 8) && !b.get(b.r.f64(), s.receive.emplace())) || !s.valid(player)) {
        b.error = "invalid locator settings";
        return false;
    }
    return true;
}

bool read_footsteps(BodyReader& b, gameplay::FootstepState& s) {
    bool active{};
    if (!b.get(b.r.boolean(), active)) return false;
    if (!active) return true;
    if (!b.pos(s.cell) || !b.get(b.r.u8(), s.frost) || !b.get(b.r.u8(), s.soul) ||
        !b.get(b.r.boolean(), s.traction) || !s.active() || !s.valid()) {
        b.error = "invalid footstep state";
        return false;
    }
    return true;
}

bool decode_entity_list(BodyReader& b, gameplay::LevelDump& s, std::size_t limit) {
    std::size_t n = 0;
    if (!b.count(n, 55) || n > limit) return false;
    for (std::size_t i = 0; i < n; ++i) {
        gameplay::Entity e;
        gameplay::EntityFields fields;
        auto tag = gameplay::EntityKind::item;
        std::int32_t age{};
        if (!b.u64(e.id.value)) return false;
        if (b.base >= detail::identity_format && !b.uuid(e.uuid)) return false;
        std::uint64_t ticks{};
        if (b.base >= detail::first_entity_kind_format) {
            std::uint8_t kind{};
            if (!b.get(b.r.u8(), kind) || (b.base >= 14 && !b.u64(ticks)) || !b.vec(e.position) || !b.vec(e.velocity)) return false;
            tag = static_cast<gameplay::EntityKind>(kind);
            if (!gameplay::entity_descriptor(tag)) {
                b.error = "unknown entity kind";
                return false;
            }
        } else if (!b.fixed_vec(e.position) || !b.fixed_vec(e.velocity)) {
            return false;
        }
        if (b.leashes) {
            std::uint8_t flags{};
            if (!b.get(b.r.u8(), flags) || flags > 6 || flags == 3 || flags == 4) return false;
            if (flags) {
                auto& link = fields.leash.emplace();
                if (flags & 2) {
                    if (!b.pos(link.fence.emplace()) || !b.get(b.r.u8(), link.fence_age)) return false;
                } else if (!b.uuid(link.holder) || !b.get(b.r.u8(), link.missing)) return false;
                if ((flags & 4) && !b.pos(link.home.emplace())) return false;
                if (!link.valid()) return false;
            }
        }
        b.raised = 0;
        if (b.creature_attributes) {
            if (!read_attributes(b, fields.attributes) ||
                (!fields.attributes.empty() && !b.get(b.r.f32(), fields.raised_health))) return false;
            // The kind decides only when the base is not saved; then this
            // bound is too wide and the finished entity is checked again.
            if (fields.attributes.find(contracts::AttributeKey::max_health))
                b.raised = static_cast<float>(fields.attributes.value(contracts::AttributeKey::max_health, 1024.));
        }
        if (!b.stack(fields.stack) || !b.get(b.r.varint(), age) || !b.u64(e.last_tick) || !b.get(b.r.boolean(), e.on_ground)) return false;
        if (b.voices && !b.u64(e.voice)) return false;
        if (b.egg_visits) {
            using Stage = gameplay::EggVisit::Stage;
            std::uint8_t stage{};
            auto& visit = e.egg_visit;
            if (!b.get(b.r.u8(), stage) || stage > std::to_underlying(Stage::trampling)) return false;
            visit.stage = static_cast<Stage>(stage);
            if (visit.stage == Stage::waiting) {
                if (!b.get(b.r.u16(), visit.turns)) return false;
            } else if (visit.stage != Stage::none) {
                if (!b.pos(visit.nest) || (visit.stage == Stage::going && !b.get(b.r.u16(), visit.turns)) || !b.get(b.r.u8(), visit.steps)) return false;
            }
            if (!visit.valid() || (visit.stage != Stage::none && !tramples_eggs(tag))) return false;
        }
        // Clocks such as the time without sight are valid only together with it.
        entity::Uuid victim{};
        if (b.creature_targets && keeps_target(tag)) {
            bool present{};
            if (!b.get(b.r.boolean(), present) || (present && (!b.uuid(victim) || victim == entity::Uuid{}))) return false;
        }
        gameplay::DoorKeeping doors;
        if (b.open_doors && keeps_doors(tag) && !decode_doors(b, doors)) return false;
        if (b.walk_effects && !read_footsteps(b, e.footsteps)) return false;
        if (b.locator && !read_locator(b, e.locator, false)) return false;
        if (b.command_tags && !decode_tags(b, e.labels)) return false;
        if (b.rider_lists && !decode_riders(b, e)) return false;
        if (std::uint8_t flags{}; b.entity_extras) {
            if (!b.get(b.r.u8(), flags) || (flags & ~gameplay::EntityExtras::kept(tag))) return false;
            if (flags) e.extras.edit().flags = flags;
        }
        if (b.base >= 4 && !b.get(b.r.u16(), fields.pickup_delay)) return false;
        if (b.base >= 15 && !b.u64(e.returns)) return false;
        if (b.base >= 16) {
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
            if (tag == gameplay::EntityKind::falling_block && b.excavations &&
                (!b.get(b.r.boolean(), fields.cancel_drop) || !b.get(b.r.boolean(), fields.drop_item))) return false;
        }
        if (b.base >= 17 && !b.get(b.r.varint(), fields.fuse)) return false;
        if (tag == gameplay::EntityKind::primed_tnt && b.tnt_lighters && !b.uuid(fields.lit_by)) return false;
        if (b.base >= 18 && !b.get(b.r.varint(), fields.health)) return false;
        if (b.base >= 19 && (!b.get(b.r.boolean(), fields.in_ground) || !b.get(b.r.varint(), fields.life) || !b.get(b.r.varint(), fields.fire))) return false;
        if (b.base >= 20 && (!b.get(b.r.u8(), fields.variant) || !b.get(b.r.u8(), fields.status) || !b.get(b.r.f64(), fields.last_dy) || !b.get(b.r.boolean(), fields.in_water))) return false;
        if (b.base >= 21 && (!b.u64(e.piston_tick) || !b.vec(e.piston_push))) return false;
        if (b.transit) {
            bool contact{};
            if (!b.get(b.r.u16(), e.gateway_wait) || !b.get(b.r.boolean(), contact) ||
                (contact && !b.pos(e.gateway_cell.emplace()))) return false;
            if (contact && b.portal_kinds) {
                const auto kind = b.r.u8();
                if (!kind || *kind > std::to_underlying(gameplay::PortalContactKind::gateway)) return false;
                e.contact_kind = static_cast<gameplay::PortalContactKind>(*kind);
            }
        }
        if (b.section_places) {
            std::int32_t turn{};
            if (!b.u64(e.place.tick) || (e.place.tick && (!b.u64(e.place.last) || !b.get(b.r.varint(), turn)))) return false;
            e.place.turn = static_cast<std::uint32_t>(turn);
            if (!e.place.valid()) return false;
        }
        if (b.base >= 23 && (!b.get(b.r.f32(), fields.yaw) || !b.get(b.r.boolean(), fields.flipped))) return false;
        if (tag == gameplay::EntityKind::minecart && b.cart_pitch && !b.get(b.r.f32(), fields.cart_pitch)) return false;
        if (tag == gameplay::EntityKind::minecart && b.rail_seats) {
            auto& seat = fields.ride.seats[0];
            const auto type = b.r.u8();
            if (!type || (*type > 2 && ((*type & 3) != 1 || *type >= 64))) return false;
            if ((*type & 3) == 1) {
                fields.cart_input = *type >> 2;
                const auto hi = b.r.i64(), lo = b.r.i64();
                if (!hi || !lo || (!*hi && !*lo)) return false;
                seat.player = {std::bit_cast<std::uint64_t>(*hi), std::bit_cast<std::uint64_t>(*lo)};
            } else if (*type == 2) {
                const auto id = b.r.i64();
                if (!id || !*id || std::bit_cast<std::uint64_t>(*id) == e.id.value) return false;
                seat.creature = {std::bit_cast<std::uint64_t>(*id)};
            }
        }
        const bool boat = tag == gameplay::EntityKind::boat;
        if (boat) {
            if (b.boat_hulls) {
                auto& h = fields.hull;
                std::uint8_t flags{};
                if (!b.get(b.r.f32(), h.pitch) || !b.get(b.r.u8(), flags) || flags > 63) return false;
                h.invulnerable = flags & 1;
                h.silent = flags & 2;
                h.glowing = flags & 4;
                h.no_gravity = flags & 8;
                h.name_visible = flags & 16;
                h.fresh_fire = flags & 32;
            } else if (fields.yaw != 0) return false; // historical signed zero is retained
            if (b.boat_rides) {
                auto& ride = fields.ride;
                if (!b.get(b.r.u8(), ride.paddles) || !b.get(b.r.u8(), ride.submerged) ||
                    !b.get(b.r.u8(), ride.strokes[0]) || !b.get(b.r.u8(), ride.strokes[1])) return false;
                for (auto& seat : ride.seats) {
                    std::uint8_t type{};
                    if (!b.get(b.r.u8(), type) || type > 2) return false;
                    if (!type) continue;
                    std::int64_t hi{}, lo{};
                    if (!b.get(b.r.i64(), hi)) return false;
                    if (type == 1) {
                        if (!b.get(b.r.i64(), lo) || (!hi && !lo)) return false;
                        seat.player = {std::bit_cast<std::uint64_t>(hi), std::bit_cast<std::uint64_t>(lo)};
                    } else {
                        seat.creature.value = std::bit_cast<std::uint64_t>(hi);
                        if (!seat.creature.value || seat.creature == e.id) return false;
                    }
                }
            }
        }
        if ((b.minecarts && tag == gameplay::EntityKind::minecart) || (boat && b.boat_hulls)) {
            std::uint8_t code{};
            if (!b.get(b.r.u8(), code) || (boat && code && code != 1 && code != 3) ||
                (code == 7 ? !b.command_carts : code > (b.cart_devices ? 6 : 4))) return false;
            if (code) {
                gameplay::CartData data{.type = static_cast<gameplay::CartType>(code - 1)};
                bool named{};
                if (!b.get(b.r.boolean(), data.disabled) || !b.get(b.r.boolean(), data.reversed) ||
                    !b.get(b.r.u8(), data.hurt) || !b.get(b.r.f32(), data.damage) ||
                    !b.get(b.r.boolean(), named) || (named && !decode_actor_name(b, data.name))) return false;
                data.slots.resize(gameplay::CartData::capacity(data.type));
                for (auto& item : data.slots) if (!b.stack(item)) return false;
                if (b.cart_loot && !data.slots.empty()) {
                    bool sealed{};
                    if (!b.get(b.r.boolean(),sealed)) return false;
                    if (sealed) {
                        data.loot.table = gameplay::DeferredLoot::Table::named;
                        if (!b.get(b.r.string(contracts::max_storage_id_bytes),data.loot.key) ||
                            !b.get(b.r.i64(),data.loot.seed)) return false;
                    }
                }
                if (data.type == gameplay::CartType::spawner) {
                    auto& cage = data.cage.emplace();
                    std::uint8_t species{};
                    if (!b.get(b.r.u8(), species) || !b.get(b.r.i16(), cage.delay) ||
                        !b.get(b.r.i16(), cage.min_delay) || !b.get(b.r.i16(), cage.max_delay) ||
                        !b.get(b.r.i16(), cage.count) || !b.get(b.r.i16(), cage.nearby) ||
                        !b.get(b.r.i16(), cage.activation_range) || !b.get(b.r.i16(), cage.spawn_range)) return false;
                    if (species <= static_cast<std::uint8_t>(contracts::AnimalSpecies::pig))
                        cage.species = static_cast<contracts::AnimalSpecies>(species);
                    else cage.mob = static_cast<contracts::SpawnerMob>(species);
                    if (cage.mob == contracts::SpawnerMob::blaze && !b.blazes) return false;
                    if (cage.mob == contracts::SpawnerMob::ghast && !b.ghasts) return false;
                    if (cage.mob == contracts::SpawnerMob::witch && !b.witches) return false;
                    if (cage.mob == contracts::SpawnerMob::cat && !b.cats) return false;
                    if (equipment_marker(cage.mob) & ~b.equipment) return false;
                    if (cage.mob == contracts::SpawnerMob::breeze && !b.breezes) return false;
                    if (cage.mob == contracts::SpawnerMob::villager && !b.villagers) return false;
                    if (cage.mob == contracts::SpawnerMob::zombie_villager && !b.infected) return false;
                }
                if (data.type == gameplay::CartType::furnace) {
                    auto& drive = data.device.emplace<contracts::FurnaceCart>();
                    if (!b.get(b.r.i16(), drive.fuel) || !b.get(b.r.f64(), drive.push_x) ||
                        !b.get(b.r.f64(), drive.push_z) || !b.get(b.r.boolean(), drive.burning) ||
                        !b.get(b.r.f64(), drive.push_y)) return false;
                } else if (data.type == gameplay::CartType::tnt) {
                    auto& bomb = data.device.emplace<contracts::ExplosiveCart>();
                    if (!b.get(b.r.i32(), bomb.fuse) || !b.get(b.r.f32(), bomb.power) ||
                        !b.get(b.r.f32(), bomb.speed_factor)) return false;
                } else if (data.type == gameplay::CartType::command) {
                    auto& card = data.device.emplace<contracts::CommandCart>();
                    if (!b.get(b.r.u8(), card.wait) || !b.program(card.program)) return false;
                }
                if (!data.valid()) return false;
                fields.cart = gameplay::CartRecord(std::move(data));
            }
        }
        if (b.base >= 25 && !b.get(b.r.f64(), e.fall_distance)) return false;
        if (b.base >= 36 && (!b.get(b.r.varint(), fields.experience) || !b.get(b.r.varint(), fields.orbs))) return false;
        if (b.base >= 38) {
            std::int64_t state{};
            if (!b.get(b.r.boolean(), e.seeded) || !b.get(b.r.i64(), state)) return false;
            e.own_random = static_cast<std::uint64_t>(state);
            if (e.own_random >> 48 || (!e.seeded && e.own_random != 0)) {
                b.error = "invalid entity random";
                return false;
            }
        }
        if (tag == gameplay::EntityKind::fishing_bobber &&
            (!b.fishing || !e.seeded || !decode_line(b, fields.fishing.emplace()))) {
            b.error = "invalid or unmarked fishing line";
            return false;
        }
        if (tag == gameplay::EntityKind::eye_of_ender) {
            auto& o = fields.eye.emplace();
            std::uint8_t flags{};
            if (!b.seeker_eyes || !e.seeded || fields.fire < INT16_MIN || fields.fire > INT16_MAX ||
                !b.stack(o.item) || !b.get(b.r.f64(),o.aim.x) || !b.get(b.r.f64(),o.aim.y) ||
                !b.get(b.r.f64(),o.aim.z) || !b.get(b.r.f32(),o.yaw) || !b.get(b.r.f32(),o.pitch) ||
                !b.get(b.r.u8(),flags) || flags > 63 || !decode_tags(b,o.tags)) {
                b.error = "invalid or unmarked eye";
                return false;
            }
            o.fire = static_cast<std::int16_t>(fields.fire);
            o.silent = flags & 1;
            o.invulnerable = flags & 2;
            o.no_gravity = flags & 4;
            o.glowing = flags & 8;
            o.survives = flags & 16;
            o.guided = flags & 32;
            if (!o.valid()) { b.error = "invalid eye flight"; return false; }
        }
        if (gameplay::exhibit_kind(tag)) {
            auto& j = fields.exhibit.emplace();
            const auto bytes = b.r.prefixed_bytes(contracts::Exhibit::limit);
            if (!bytes || !b.exhibitions || !e.seeded || fields.fire < INT16_MIN || fields.fire > INT16_MAX) {
                b.error = "invalid or unmarked exhibit";
                return false;
            }
            auto data = contracts::Exhibit::decode(*bytes);
            if (!data || !b.stack(data->item) || !decode_tags(b,j.tags)) {
                b.error = "invalid exhibit fields";
                return false;
            }
            j.object = std::move(*data);
            j.fire = static_cast<std::int16_t>(fields.fire);
            if (!j.valid(tag)) { b.error = "invalid exhibit"; return false; }
        }
        if (gameplay::hanging_kind(tag)) {
            auto& j = fields.hanging.emplace();
            auto& d = j.object;
            std::uint8_t face{}, flags{};
            if (!b.wall_objects || !e.seeded || fields.fire < INT16_MIN || fields.fire > INT16_MAX ||
                !b.pos(d.cell) || !b.get(b.r.u8(),face) || face > 5 || !b.get(b.r.u8(),d.variant) ||
                !b.get(b.r.u8(),d.rotation) || !b.get(b.r.u8(),flags) || !d.flags(flags) ||
                !b.get(b.r.f32(),d.chance) || !b.get(b.r.u8(),j.support_ticks) ||
                !b.stack(d.item) || !decode_tags(b,j.tags)) {
                b.error = "invalid or unmarked hanging entity";
                return false;
            }
            j.fire = static_cast<std::int16_t>(fields.fire);
            d.face = static_cast<contracts::Direction>(face);
            if (!j.valid(tag)) { b.error = "invalid wall object"; return false; }
        }
        if (tag == gameplay::EntityKind::evoker_fangs) {
            protocol::Uuid owner{};
            auto& j = fields.fangs.emplace();
            std::uint8_t flags{};
            if (!b.fangs || !e.seeded || fields.fire < INT16_MIN || fields.fire > INT16_MAX ||
                !b.get(b.r.uuid(), owner) || !b.get(b.r.i32(), j.warmup) || !b.get(b.r.u8(), j.active) ||
                !b.get(b.r.f32(), j.yaw) || !b.get(b.r.f32(), j.pitch) || !b.get(b.r.u8(), flags) ||
                flags > 15 || !decode_tags(b, j.tags) || !j.valid()) {
                b.error = "invalid or unmarked evoker fangs";
                return false;
            }
            j.fire = static_cast<std::int16_t>(fields.fire);
            j.owner = {owner.high, owner.low};
            j.silent = flags & 1;
            j.invulnerable = flags & 2;
            j.no_gravity = flags & 4;
            j.glowing = flags & 8;
        }
        if (tag == gameplay::EntityKind::ominous_item_spawner) {
            if (fields.fire < INT16_MIN || fields.fire > INT16_MAX) {
                b.error = "invalid ominous item fire";
                return false;
            }
            auto& o = fields.ominous_item.emplace();
            o.fire = static_cast<std::int16_t>(fields.fire);
            std::uint8_t flags{};
            if (!b.ominous_items || !e.seeded || !b.stack(o.item) ||
                !b.get(b.r.i64(), o.after) || !b.get(b.r.f32(), o.yaw) || !b.get(b.r.f32(), o.pitch) ||
                !b.get(b.r.u8(), flags) || flags > 15 || !decode_tags(b, o.tags) || !o.valid()) {
                b.error = "invalid or unmarked ominous item";
                return false;
            }
            o.silent = flags & 1;
            o.invulnerable = flags & 2;
            o.no_gravity = flags & 4;
            o.glowing = flags & 8;
        }
        if (tag == gameplay::EntityKind::area_effect_cloud &&
            (!b.clouds || !e.seeded || !decode_cloud(b, fields.area_cloud.emplace()))) {
            b.error = "invalid or unmarked cloud";
            return false;
        }
        const bool marked = detail::species_marker(tag).in(b);
        if (gameplay::Entity(tag).uses_mob_payload()) {
            if (!marked || !e.seeded || !decode_ground_mob(b, e, fields.mob.emplace(), tag)) {
                b.error = "invalid or unmarked ground mob";
                return false;
            }
            fields.mob_type = tag;
        }
        if (tag == gameplay::EntityKind::spider || tag == gameplay::EntityKind::cave_spider) {
            if (!marked || !e.seeded || !decode_spider(b, e, fields.spider.emplace(), tag, victim)) {
                b.error = "invalid or unmarked spider";
                return false;
            }
            fields.spider_type = tag;
        }
        if (tag == gameplay::EntityKind::creeper &&
            (!marked || !e.seeded || !decode_creeper(b, e, fields.creeper.emplace(), victim))) {
            b.error = "invalid or unmarked creeper";
            return false;
        }
        if (const auto species = gameplay::fish_species(tag); species != contracts::FishSpecies::none) {
            fields.fish_type = species;
            if (!marked || !e.seeded || !decode_fish(b, e, fields.fish.emplace(), species)) {
                b.error = "invalid or unmarked fish";
                return false;
            }
        }
        if (const auto species = gameplay::skeleton_species(tag); species != contracts::SkeletonSpecies::none) {
            fields.skeleton_type = species;
            if (!marked || !e.seeded || !decode_undead(b, e, fields.skeleton.emplace(), tag)) {
                b.error = "invalid or unmarked skeleton";
                return false;
            }
        }
        const bool infected = tag == gameplay::EntityKind::zombie_villager;
        if (infected || tag == gameplay::EntityKind::zombie || tag == gameplay::EntityKind::drowned ||
            tag == gameplay::EntityKind::zombified_piglin || tag == gameplay::EntityKind::husk) {
            const bool piglin = tag == gameplay::EntityKind::zombified_piglin;
            fields.drowned = tag == gameplay::EntityKind::drowned;
            fields.husk = tag == gameplay::EntityKind::husk;
            if (!marked || !e.seeded ||
                !decode_undead(b, e, fields.zombie.emplace(), tag) ||
                (infected && !decode_village(b, fields.infected.emplace().edit(), true))) {
                b.error = "invalid or unmarked zombie family record";
                return false;
            }
            if (piglin) {
                auto& p = fields.piglin.emplace();
                std::uint8_t flags{};
                if (!b.get(b.r.u8(), flags) || flags > 7 || (flags && !(flags & 1))) return false;
                if (flags) {
                    protocol::Uuid target{};
                    if (!b.get(b.r.uuid(), target) || !b.get(b.r.i32(), p.anger_time) ||
                        !b.get(b.r.u8(), p.sound_delay) || !b.get(b.r.u8(), p.alert_delay)) return false;
                    p.angry_at = {target.high, target.low};
                    p.pending = flags & 2;
                    p.angry_speed = flags & 4;
                    if ((!p.pending && !p.anger_time) || !p.valid()) return false;
                }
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
        const bool wind = tag == gameplay::EntityKind::wind_charge || tag == gameplay::EntityKind::breeze_wind_charge;
        const bool spit = tag == gameplay::EntityKind::llama_spit;
        const bool bullet = tag == gameplay::EntityKind::shulker_bullet;
        const bool skull = tag == gameplay::EntityKind::wither_skull;
        if (bullet || skull || spit || wind || tag == gameplay::EntityKind::dragon_fireball || tag == gameplay::EntityKind::small_fireball ||
            tag == gameplay::EntityKind::fireball) {
            auto& f = fields.fireball.emplace();
            protocol::Uuid owner;
            std::uint8_t flags{};
            if (!(bullet || skull ? b.guided : spit ? b.llama_spit : wind ? b.wind_charges : b.fireballs) || !e.seeded || !b.get(b.r.uuid(), owner) || !b.get(b.r.f64(), f.acceleration) ||
                !b.get(b.r.f32(), f.yaw) || !b.get(b.r.f32(), f.pitch) || !b.get(b.r.i16(), f.fire) ||
                !b.get(b.r.u8(), flags) || (flags & 128) ||
                ((skull || tag == gameplay::EntityKind::fireball) && !b.get(b.r.u8(), f.power)) ||
                (bullet && ![&] {
                    auto& g = f.guidance.edit();
                    protocol::Uuid target;
                    if (!b.get(b.r.uuid(), target) || !b.get(b.r.u8(), g.direction) || !b.get(b.r.i32(), g.steps) ||
                        !b.get(b.r.f64(), g.delta.x) || !b.get(b.r.f64(), g.delta.y) || !b.get(b.r.f64(), g.delta.z)) return false;
                    g.target = {target.high, target.low};
                    return g.valid();
                }()) ||
                (!wind && !spit && !skull && !bullet && tag != gameplay::EntityKind::dragon_fireball && !b.stack(f.item)) || !decode_tags(b, f.tags)) {
                b.error = "invalid or unmarked fireball";
                return false;
            }
            f.owner = {owner.high, owner.low};
            f.launched = flags & 1;
            f.left_owner = flags & 2;
            f.in_water = flags & 4;
            f.silent = flags & 8;
            f.invulnerable = flags & 16;
            f.no_gravity = flags & 32;
            f.glowing = flags & 64;
        }
        if (tag == gameplay::EntityKind::ender_dragon) {
            auto& dragon = fields.dragon.emplace().edit();
            const auto read = [&]<class T>(T& value) {
                if constexpr (std::is_same_v<T, float>) return b.get(b.r.f32(), value);
                else if constexpr (std::is_same_v<T, double>) return b.get(b.r.f64(), value);
                else if constexpr (std::is_same_v<T, std::uint64_t>) {
                    std::int64_t word{};
                    if (!b.get(b.r.i64(), word)) return false;
                    value = std::bit_cast<std::uint64_t>(word);
                    return true;
                } else if constexpr (std::is_same_v<T, std::uint16_t>) return b.get(b.r.u16(), value);
                else if constexpr (std::is_same_v<T, std::int32_t>) return b.get(b.r.i32(), value);
                else {
                    static_assert(sizeof(T) == 1);
                    std::uint8_t word{};
                    if (!b.get(b.r.u8(), word)) return false;
                    if constexpr (std::is_same_v<T, bool>) if (word > 1) return false;
                    value = static_cast<T>(word);
                    return true;
                }
            };
            if (!b.dragons || !e.seeded || !gameplay::DragonState::visit(dragon, read) || !dragon.valid()) {
                b.error = "invalid or unmarked dragon";
                return false;
            }
        }
        if (tag == gameplay::EntityKind::end_crystal) {
            auto& gem = fields.crystal.emplace();
            std::uint8_t bits{};
            contracts::BlockPos target{};
            if (!b.end_crystals || !e.seeded || !b.get(b.r.f32(), gem.yaw) || !b.get(b.r.f32(), gem.pitch) ||
                !b.get(b.r.u8(), bits) || (bits & ~7U) ||
                ((bits & 4U) && (!b.get(b.r.i32(), target.x) || !b.get(b.r.i32(), target.y) ||
                                 !b.get(b.r.i32(), target.z)))) {
                b.error = "invalid or unmarked End crystal";
                return false;
            }
            gem.bottom = bits & 1U;
            gem.invulnerable = bits & 2U;
            if (bits & 4U) gem.beam = target;
            if (!gem.valid()) {
                b.error = "invalid End crystal beam or orientation";
                return false;
            }
        }
        if (tag == gameplay::EntityKind::lightning_bolt) {
            auto& bolt = fields.lightning.emplace();
            std::uint8_t stage{};
            if (!b.lightning || !e.seeded || e.velocity != contracts::Vec3{} || !b.get(b.r.f32(), bolt.yaw) ||
                !b.get(b.r.u8(), stage) || stage > 11 || (ticks && stage == 11) ||
                !b.get(b.r.u8(), bolt.flashes) || (b.visual_bolt && !b.get(b.r.boolean(), bolt.visual))) {
                b.error = "invalid or unmarked lightning";
                return false;
            }
            bolt.life = static_cast<std::int8_t>(stage - 9);
        }
        if (tag == gameplay::EntityKind::trident) {
            if (!b.tridents || !e.seeded) {
                b.error = "unmarked trident";
                return false;
            }
            std::uint8_t flags{}, extra{};
            protocol::Uuid owner{};
            std::int16_t life{}, fire{};
            auto& t = fields.trident.emplace();
            if (!b.get(b.r.u8(), flags) ||
                ((flags & 128U) && (!b.get(b.r.u8(), extra) || !extra || (extra & ~3U)))) {
                b.error = "invalid trident flags";
                return false;
            }
            t.ownerless = extra & 1U;
            if ((t.ownerless ? (flags & 64U) != 0 : !b.get(b.r.uuid(), owner)) ||
                !b.get(b.r.f32(), t.yaw) || !b.get(b.r.f32(), t.pitch) ||
                !b.get(b.r.i16(), life) || !b.get(b.r.i16(), fire) ||
                !b.get(b.r.u8(), t.shake) || !b.get(b.r.u8(), t.pickup) ||
                !b.get(b.r.u8(), t.embedded_ticks) || !b.stack(t.projectile)) {
                b.error = "invalid trident payload";
                return false;
            }
            if (flags & 64U) t.mob_owner = {owner.high, owner.low};
            else t.owner = {owner.high, owner.low};
            t.left_owner = flags & 1U;
            t.launched = flags & 2U;
            t.in_ground = flags & 4U;
            t.dealt_damage = flags & 8U;
            t.returning = flags & 16U;
            t.life = life;
            t.fire = fire;
            if ((flags & 32U) && !read_impact(b, t.last_impact)) return false;
            if ((extra & 2U) && (!decode_tags(b, t.tags) || t.tags.values().empty())) return false;
        }
        if (b.projectile_tags && fields.mob && !decode_tags(b, fields.mob->tags)) return false;
        if (b.projectile_tags && fields.spider && !decode_tags(b, fields.spider->tags)) return false;
        if (b.projectile_tags && fields.creeper && !decode_tags(b, fields.creeper->tags)) return false;
        if (b.projectile_tags && fields.fish && !decode_tags(b, fields.fish->tags)) return false;
        if (b.projectile_tags && gameplay::has_separate_tag_slot(tag) &&
            (!gameplay::ordinary_undead_tags(tag) || b.undead_archive) &&
            (tag != gameplay::EntityKind::zombified_piglin || b.tagged_piglins) &&
            !decode_tags(b, fields.projectile_tags)) return false;
        if (tag == gameplay::EntityKind::firework_rocket) {
            if (!b.rockets || !e.seeded) {
                b.error = "unmarked firework";
                return false;
            }
            protocol::Uuid owner;
            auto& r = fields.rocket.emplace();
            if (!b.get(b.r.uuid(), owner) || !b.get(b.r.boolean(), r.angled) || !b.get(b.r.boolean(), r.left_owner) ||
                !b.get(b.r.f32(), r.yaw) || !b.get(b.r.f32(), r.pitch) || !b.get(b.r.i32(), r.life) ||
                !b.get(b.r.i32(), r.lifetime) || !b.get(b.r.u16(), r.explosions) || !b.stack(r.projectile)) return false;
            if (b.launch_data) {
                std::uint8_t bits{};
                if (!b.get(b.r.u8(), bits) || (bits && bits != 1 && bits != 3)) {
                    b.error = "invalid rocket launch flags";
                    return false;
                }
                if (bits) {
                    auto& launch = r.launch.emplace();
                    launch.launched = bits == 3;
                    if (!b.get(b.r.i16(), launch.fire)) return false;
                }
            }
            if (b.attached_rockets && !b.get(b.r.boolean(), r.attached)) return false;
            if (!valid_rocket_charge(r)) {
                b.error = "inconsistent firework explosion list";
                return false;
            }
            r.owner = {owner.high, owner.low};
        }
        const bool splash = tag == gameplay::EntityKind::splash;
        const bool pearl = tag == gameplay::EntityKind::ender_pearl;
        if (splash || pearl || tag == gameplay::EntityKind::egg || tag == gameplay::EntityKind::experience_bottle) {
            const bool egg = tag == gameplay::EntityKind::egg;
            const bool marked = egg ? b.eggs && (b.animal_levels || s.dimension == contracts::DimensionId::overworld)
                                    : pearl ? b.pearls : splash ? b.splashes : b.bottles;
            std::uint8_t flags{};
            if (!marked || !b.get(b.r.u8(), flags) || flags > 127 ||
                ((flags & 64U) && (!splash || !b.lingering_bottles || (flags & 32U)))) {
                b.error = "invalid lingering potion flags";
                return false;
            }
            fields.splash_lingering = flags & 64U;
            flags &= 63U;
            if (((flags & 32U) ? !splash || !b.mob_splashes || (flags & 4U) :
                                 flags > ((b.ownerless_throws || fields.splash_lingering) ? 31U : 3U)) ||
                ((flags & 4U) && !b.ownerless_throws) || (splash && !(flags & 2U))) {
                b.error = "invalid throwable flags or host";
                return false;
            }
            protocol::Uuid owner{};
            auto& shot = (egg ? fields.player_egg : pearl ? fields.player_pearl :
                          splash ? fields.player_splash : fields.player_bottle).emplace();
            shot.ownerless = flags & 4U;
            shot.launched = flags & 8U;
            shot.extinguished = flags & 16U;
            if ((!shot.ownerless && !b.get(b.r.uuid(), owner)) || !b.get(b.r.f32(), shot.yaw) || !b.get(b.r.f32(), shot.pitch))
                return false;
            if (flags & 32U) {
                if (!owner.high && !owner.low) return false;
                fields.throwable_mob = {owner.high, owner.low};
            } else shot.owner = {owner.high, owner.low};
            shot.left_owner = flags & 1U;
            if ((flags & 2U) && (!b.stack(shot.projectile) || shot.projectile.empty())) {
                b.error = "invalid throwable stack";
                return false;
            }
            if (!shot.valid_origin(fields.throwable_mob, fields.splash_lingering)) return false;
            if (splash && !b.lingering_bottles && shot.projectile.item == gameplay::items::lingering_potion)
                return false;
            if (pearl && !b.get(b.r.u8(), fields.pearl_ticket_delay)) return false;
        }
        if (b.snowballs && tag == gameplay::EntityKind::snowball) {
            std::uint8_t flags{};
            if (!b.get(b.r.u8(), flags)) return false;
            if (flags) {
                const bool golem = flags & 64U;
                if (!(flags & 1U) || (golem ? !b.golem_throws || (flags & (8U | 128U)) :
                                               flags > (b.ownerless_throws ? 63U : 7U))) {
                    b.error = "invalid player snowball flags";
                    return false;
                }
                protocol::Uuid owner{};
                auto& ball = fields.player_snowball.emplace();
                ball.ownerless = flags & 8U;
                ball.launched = flags & 16U;
                ball.extinguished = flags & 32U;
                if ((!ball.ownerless && !b.get(b.r.uuid(), owner)) || !b.get(b.r.f32(), ball.yaw) || !b.get(b.r.f32(), ball.pitch))
                    return false;
                if (golem) {
                    fields.throwable_mob = {owner.high, owner.low};
                    if (fields.throwable_mob == entity::Uuid{}) return false;
                } else ball.owner = {owner.high, owner.low};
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
                const auto mask = 15U | (b.arrow_ammo ? 16U : 0U) | (b.crossbows ? 32U : 0U) | (b.arrow_origins ? 192U : 0U);
                if (!(flags & 1U) || (flags & ~mask) || ((flags & 128U) && !(flags & 64U))) {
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
                if (flags & 32U) {
                    std::uint8_t count{};
                    if (!b.stack(shot.weapon) || shot.weapon.item != gameplay::items::crossbow ||
                        !b.get(b.r.u8(), shot.pierce) ||
                        !b.get(b.r.u8(), count) || count > shot.pierce) {
                        b.error = "invalid crossbow state";
                        return false;
                    }
                    shot.pierced.resize(count);
                    for (auto& id : shot.pierced)
                        if (!b.u64(id.value)) return false;
                    if (!b.get(b.r.u8(), count) || count + shot.pierced.size() > shot.pierce) {
                        b.error = "invalid pierced player count";
                        return false;
                    }
                    shot.pierced_players.resize(count);
                    for (auto& player : shot.pierced_players) {
                        protocol::Uuid target;
                        if (!b.get(b.r.uuid(), target)) return false;
                        player = {target.high, target.low};
                    }
                }
                if (flags & 64U) {
                    std::uint8_t history{};
                    if (!b.get(b.r.u8(), history)) return false;
                    shot.has_origin = true;
                    shot.launched = history & 1U;
                    shot.extinguished = history & 4U;
                    shot.ownerless = (history & 8U) != 0;
                    shot.pickup_disabled = (history & 16U) != 0;
                    shot.recorded_air = (history & 64U) != 0;
                    if (b.mob_arrows) {
                        std::uint8_t mob{};
                        if (!b.get(b.r.u8(), mob) || mob > 1) {
                            b.error = "invalid arrow launcher";
                            return false;
                        }
                        shot.mob = mob != 0;
                        if (shot.mob && !b.get(b.r.f64(), fields.arrow_damage)) return false;
                    }
                    if (shot.ownerless && b.launch_data) {
                        std::uint8_t damage{};
                        if (!b.get(b.r.u8(), damage) || damage > 1 ||
                            (damage && (!b.get(b.r.f64(), fields.arrow_damage) || fields.arrow_damage == 2.0))) {
                            b.error = "invalid summoned arrow damage";
                            return false;
                        }
                    }
                    const bool weaponless = history & 32U;
                    if (weaponless ? (!shot.ownerless || (flags & 32U))
                                   : (!(flags & 32U) && (!b.stack(shot.weapon) || shot.weapon.item != gameplay::items::bow))) {
                        b.error = "invalid arrow origin";
                        return false;
                    }
                    if ((history & 2U) && !read_impact(b, shot.last_impact)) return false;
                    if ((history & 128U) && (!b.get(b.r.i32(), fields.spectral_duration) || fields.spectral_duration == 200))
                        return false;
                    // The shot bit is independent of the spectral duration bit
                    // in the history byte. With ammunition the source is known.
                    if (flags & 128U) {
                        if (flags & 16U) shot.copies_data = true;
                        else {
                            auto rest = b.r.rest();
                            const auto size = rest.size();
                            auto patch = contracts::read_patch(rest);
                            if (!patch || patch->empty() || !b.r.raw(size - rest.size())) return false;
                            fields.arrow_data = std::move(*patch);
                        }
                    }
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
            if (b.item_throwers) {
                bool thrown{};
                if (!b.get(b.r.boolean(), thrown)) return false;
                if (thrown) {
                    protocol::Uuid source;
                    if (!b.get(b.r.uuid(), source)) return false;
                    fields.item_thrower = entity::Uuid{source.high, source.low};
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
            if (b.pig_rides && tag == gameplay::EntityKind::pig) {
                gameplay::PigRide ride;
                protocol::Uuid id{};
                if (!b.stack(ride.saddle) || !b.get(b.r.uuid(), id) || !b.get(b.r.u16(), ride.boost) ||
                    !b.get(b.r.u16(), ride.remaining) || !b.get(b.r.f32(), ride.drop) ||
                    !b.get(b.r.boolean(), ride.silent)) return false;
                ride.rider = {id.high, id.low};
                if (!ride.valid()) return false;
                if (ride.active()) payload.pig.edit() = std::move(ride);
            }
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
                if (pig && !b.animal_levels && s.dimension != contracts::DimensionId::overworld) return false;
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
                    if (b.farm_leisure) {
                        auto& l = payload.leisure;
                        std::uint8_t way{};
                        if (!b.get(b.r.u8(), way) || way > std::to_underlying(gameplay::AnimalLeisure::Way::flight) ||
                            !b.get(b.r.u8(), l.company) || !b.get(b.r.u8(), l.left) || !b.get(b.r.u8(), l.panic)) return false;
                        l.way = static_cast<gameplay::AnimalLeisure::Way>(way);
                        if (way && (!b.pos(l.goal) || !b.get(b.r.boolean(), l.under_way) || (l.under_way && !b.pos(l.step)))) return false;
                        if (!l.valid()) return false;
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
        if (b.splash_effects && (fields.endermite || fields.piglin || fields.fish || fields.mob || fields.spider || fields.creeper || (fields.animal && !fields.animal->injury.active())) &&
            !decode_effects(b, fields.splash_effects)) return false;
        if (b.undead_effects && (fields.skeleton || (fields.zombie && !fields.piglin)) &&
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
        if (b.animal_attacker && (fields.animal || fields.endermite || fields.fish || fields.mob || fields.spider || fields.infected || fields.creeper ||
            (b.undead_archive && (fields.zombie || fields.skeleton)))) {
            auto& source = fields.animal_attacker;
            std::uint8_t flags{};
            if (!b.get(b.r.u8(), flags) || flags > 31) return false;
            source.live_769 = (flags & 16) != 0;
            if (source.live_769 && (flags & 6) != 2) return false;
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
        if (b.undead_traits && (fields.zombie || fields.skeleton)) {
            std::uint8_t flags{};
            // Piglin names are represented exclusively by marker 120.
            if (!b.get(b.r.u8(), flags) || flags > (fields.piglin ? 7 : 31)) return false;
            gameplay::UndeadPayload& body = fields.skeleton ?
                static_cast<gameplay::UndeadPayload&>(*fields.skeleton) : *fields.zombie;
            body.silent = (flags & 1) != 0;
            body.glowing = (flags & 2) != 0;
            body.invulnerable = (flags & 4) != 0;
            if ((flags & 8) && !decode_actor_name(b, fields.animal_name.text)) return false;
            fields.animal_name.visible = (flags & 16) != 0;
        }
        if (b.section_order && (fields.zombie || fields.skeleton)) {
            std::int64_t rank{};
            if (!b.get(b.r.i64(), rank)) return false;
            gameplay::UndeadPayload& body = fields.skeleton ?
                static_cast<gameplay::UndeadPayload&>(*fields.skeleton) : *fields.zombie;
            if (rank && !body.can_pick_up_loot) return false;
            body.set_arrival(std::bit_cast<std::uint64_t>(rank));
        }
        if (b.ground_roams && (fields.zombie || fields.skeleton || fields.mob || fields.spider || fields.creeper || fields.endermite)) {
            bool present{};
            if (!b.get(b.r.boolean(), present)) return false;
            if (present) {
                auto& route = fields.roam.emplace();
                std::int32_t started{};
                if (!b.pos(route.goal) || !b.get(b.r.i32(), started) || !b.get(b.r.u8(), route.heading)) return false;
                route.started = std::bit_cast<std::uint32_t>(started);
            }
        }
        if (b.animal_names && (fields.animal || fields.endermite || fields.piglin || fields.fish || fields.mob || fields.spider || fields.creeper)) {
            auto& display = fields.animal_name;
            std::uint8_t flags{};
            if (!b.get(b.r.u8(), flags) || flags > 7 || ((flags & 4) && !(flags & 1))) return false;
            display.visible = (flags & 2) != 0;
            display.persistent = (flags & 4) != 0;
            if ((flags & 1) && !decode_actor_name(b, display.text)) return false;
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
        if (b.creature_frost && (fields.animal || fields.endermite) && !b.get(b.r.i32(), e.frozen_ticks)) return false;
        if (b.creature_contact && (fields.animal || fields.endermite)) {
            std::uint8_t contact{};
            if (!b.get(b.r.u8(), contact) || contact > 7) return false;
            e.contact = {static_cast<gameplay::CreatureDrag>(contact & 3u), (contact & 4u) != 0};
            if (!e.contact.valid(e.frozen_ticks)) return false;
        }
        if (fields.experience < -32768 || fields.orbs < 1) {
            b.error = "invalid experience orb";
            return false;
        }
        if (victim != entity::Uuid{}) {
            auto& activity = fields.skeleton ? fields.skeleton->activity : fields.zombie ? fields.zombie->activity :
                fields.endermite ? fields.endermite->activity : fields.spider ? fields.spider->activity :
                fields.creeper.value().activity;
            activity.victim = victim;
        }
        if (!doors.empty()) {
            if (!fields.mob) return false;
            (tag == gameplay::EntityKind::villager ? fields.mob->edit_villager().doors : fields.mob->edit_equipped().doors) = doors;
        }
        fields.age = age;
        // Before version 14 nothing reset an item's age, which counted every
        // tick since it was spawned.
        if (b.base < 14) ticks = static_cast<std::uint32_t>(std::max(age, 0));
        if (ticks > UINT32_MAX) {
            b.error = "entity tick count out of range";
            return false;
        }
        e.tick_count = static_cast<std::uint32_t>(ticks);
        if (!e.restore_fields(tag, fields)) {
            b.error = "entity state of another kind";
            return false;
        }
        // The limits of a pending visit depend on the species, known only now.
        if (!e.valid_transit()) {
            b.error = "invalid gateway transit";
            return false;
        }
        if (e.kind == gameplay::EntityKind::fishing_bobber && !valid_moving_record(e)) {
            b.error = "invalid fishing line";
            return false;
        }
        if (e.kind == gameplay::EntityKind::eye_of_ender && !valid_moving_record(e)) {
            b.error = "invalid eye state";
            return false;
        }
        if (e.exhibition() && !valid_moving_record(e)) {
            b.error = "invalid exhibit state";
            return false;
        }
        if (e.hanging() && !valid_moving_record(e)) {
            b.error = "invalid hanging entity";
            return false;
        }
        if (e.kind == gameplay::EntityKind::evoker_fangs && !valid_moving_record(e)) {
            b.error = "invalid evoker fangs";
            return false;
        }
        if (e.kind == gameplay::EntityKind::ominous_item_spawner && !valid_moving_record(e)) {
            b.error = "invalid ominous item";
            return false;
        }
        if (e.kind == gameplay::EntityKind::area_effect_cloud && !valid_moving_record(e)) {
            b.error = "invalid cloud";
            return false;
        }
        if (e.uses_mob_payload() && !valid_moving_record(e)) {
            b.error = "invalid ground mob";
            return false;
        }
        if (e.spider_family() && !valid_moving_record(e)) {
            b.error = "invalid spider";
            return false;
        }
        if (e.kind == gameplay::EntityKind::creeper && !valid_moving_record(e)) {
            b.error = "invalid creeper";
            return false;
        }
        if (e.fish_family() && !valid_moving_record(e)) {
            b.error = "invalid fish";
            return false;
        }
        if (e.undead_family() && !valid_moving_record(e)) {
            b.error = "invalid zombie";
            return false;
        }
        if (fields.endermite && !valid_moving_record(e)) {
            b.error = "invalid endermite";
            return false;
        }
        if ((fields.player_egg || fields.player_bottle || fields.player_pearl || fields.player_splash || fields.rocket || fields.trident) &&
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

bool decode_entities(BodyReader& b, gameplay::LevelDump& s) {
    return decode_entity_list(b, s, SIZE_MAX);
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
    if (b.base >= 22) {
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
    if (b.structures && !structure_records::read_pending(b.r, s)) {
        b.error = "invalid pending structures";
        return false;
    }
    return decode_chunks(b, s) && decode_block_entities(b, s) && decode_entities(b, s) && decode_ticks(b, s) &&
           decode_block_events(b, s) && decode_turn_offs(b, s);
}

bool decode_statistics(BodyReader& b, contracts::Statistics& stats, std::int32_t protocol) {
    std::int32_t count{};
    if (!b.get(b.r.varint(), count) || count < 0 || std::cmp_greater(count, contracts::Statistics::max_entries))
        return false;
    std::uint8_t prior{};
    std::string previous;
    for (std::int32_t i = 0; i < count; ++i) {
        std::uint8_t kind{};
        std::string name;
        std::int32_t value{};
        if (!b.get(b.r.u8(), kind) || kind >= contracts::Statistics::groups ||
            !b.get(b.r.string(contracts::Statistics::max_name), name) || !b.get(b.r.i32(), value) ||
            (i && (kind < prior || (kind == prior && name <= previous))) ||
            !stats.set(protocol, static_cast<contracts::StatisticKind>(kind), name, value)) return false;
        previous = std::move(name);
        prior = kind;
    }
    return true;
}

bool decode_profile(BodyReader& b, gameplay::PlayerProfile& p, bool modern) {
    std::uint8_t flags{};
    if (!b.get(b.r.u8(), flags) || (flags & ~(31 | (modern ? 32 : 64)))) return false;
    if ((flags & 1) && !b.get(b.r.i32(), p.score)) return false;
    if ((flags & 2) && (!b.get(b.r.varint(), p.warning_ticks) || !b.get(b.r.varint(), p.warning_cooldown) ||
                        !b.get(b.r.varint(), p.warning_level))) return false;
    p.flying = (flags & 4) != 0;
    if (flags & 8) {
        auto& v = p.entered_nether.emplace();
        if (!b.get(b.r.f64(), v.x) || !b.get(b.r.f64(), v.y) || !b.get(b.r.f64(), v.z)) return false;
    }
    if (flags & 16) {
        gameplay::PlayerArrival cold;
        auto& v = cold.velocity;
        if (!b.get(b.r.f64(), v.x) || !b.get(b.r.f64(), v.y) || !b.get(b.r.f64(), v.z) ||
            !b.get(b.r.i32(), cold.hurt_by) || !b.get(b.r.u8(), cold.hurt_time) ||
            !b.get(b.r.u8(), cold.death_time)) return false;
        p.set_arrival(cold);
    }
    if (flags & (32 | 64)) {
        std::uint8_t mask{};
        if (!b.get(b.r.u8(), mask) || !mask || mask > 3) return false;
        auto& c = p.contact;
        const auto key = [&](std::uint64_t& high, std::uint64_t& low) {
            std::int64_t hi{}, lo{};
            if (!b.get(b.r.i64(), hi) || !b.get(b.r.i64(), lo) || (!hi && !lo)) return false;
            high = std::bit_cast<std::uint64_t>(hi);
            low = std::bit_cast<std::uint64_t>(lo);
            return true;
        };
        if ((mask & 1) && (!key(c.player.hi, c.player.lo) || !b.get(b.r.u8(), c.credit))) return false;
        if ((mask & 2) && (!key(c.attacker.high, c.attacker.low) || !b.get(b.r.i32(), c.elapsed))) return false;
        if (!c.valid()) return false;
    }
    return profile_flags(p, modern) == flags;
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
    if (b.player_motion) {
        std::uint8_t flags{};
        if (!b.get(b.r.u8(), flags) || ((flags & 128U) && !b.vertical_motion) || (flags & 31U) > 20U) return false;
        a.spin_ticks = flags & 31U;
        if ((flags & 32U) && (!b.vec(a.recent_motion) || a.recent_motion == contracts::Vec3{})) return false;
        if (a.spin_ticks && (!b.get(b.r.u8(), a.spin_slot) || !b.stack(a.spin_weapon))) return false;
        if ((flags & 64U) && (a.spin_ticks != 20 || !b.vec(a.spin_motion) || a.spin_motion == contracts::Vec3{}))
            return false;
        if ((flags & 128U) && (!b.get(b.r.f64(), a.vertical_motion) || a.vertical_motion == 0)) return false;
        if (b.gliding) {
            std::uint8_t phase{};
            if (!b.get(b.r.u8(), phase) || phase > 20) return false;
            if (phase) {
                auto& glide = a.glide.emplace();
                glide.wear_ticks = static_cast<std::uint8_t>(phase - 1);
                if (!b.vec(glide.motion)) return false;
            }
        }
    }
    if (b.sensors) {
        bool has_stride{};
        if (!b.get(b.r.boolean(), has_stride)) return false;
        if (has_stride && (!b.get(b.r.f32(), a.stride.distance) || !b.get(b.r.varint(), a.stride.next) ||
                           !b.get(b.r.boolean(), a.stride.wet) || !a.stride.active())) return false;
    }
    if (b.boat_rides) {
        std::int64_t vehicle{};
        if (!b.get(b.r.i64(), vehicle)) return false;
        a.vehicle.value = std::bit_cast<std::uint64_t>(vehicle);
    }
    auto& life = a.living;
    if (b.player_attributes) {
        std::int32_t count{};
        if (!read_attributes(b, life.attributes) || !b.get(b.r.varint(), count) || count < 0 ||
            count > static_cast<std::int32_t>(gameplay::LivingState::max_worn)) return false;
        life.worn.resize(static_cast<std::size_t>(count));
        for (auto& worn : life.worn) {
            std::uint8_t slot{}, key{}, operation{};
            auto& m = worn.modifier;
            if (!b.get(b.r.u8(), slot) || slot >= gameplay::equipment::slot_count || !b.get(b.r.u8(), key) ||
                key >= contracts::attribute_keys || !b.get(b.r.string(contracts::SavedAttributes::max_id), m.id) || m.id.empty() ||
                !b.get(b.r.f64(), m.amount) || !std::isfinite(m.amount) || !b.get(b.r.u8(), operation) || operation > 7 ||
                (operation & 3) == 3) return false;
            const auto attribute = gameplay::attributes::by_key(static_cast<contracts::AttributeKey>(key));
            if (!attribute) return false;
            worn.slot = static_cast<gameplay::equipment::Slot>(slot);
            worn.attribute = *attribute;
            m.operation = static_cast<contracts::AttributeOperation>(operation & 3);
            worn.silent = operation & 4;
        }
    }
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

bool decode_scores(Reader& r, gameplay::ScoreSnapshot& scores, bool teams, bool criteria) {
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
    if (teams) {
        const auto groups = r.u8();
        if (!groups || !*groups || *groups > Board::max_objectives) return false;
        auto budget = Board::max_scores;
        for (unsigned i = 0; i < *groups; ++i) {
            std::string name;
            if (!text(name, Board::max_name_bytes) || (!image.teams.empty() && name <= image.teams.rbegin()->first))
                return false;
            auto& team = image.teams[std::move(name)];
            for (auto* label : {&team.display, &team.prefix, &team.suffix}) {
                if (!text(label->text, contracts::max_boss_text_bytes) || !text(label->color, 12)) return false;
                const auto present = r.u8(), enabled = r.u8();
                if (!present || !enabled) return false;
                label->present = *present;
                label->enabled = *enabled;
            }
            const auto color = r.u8(), visibility = r.u8(), deaths = r.u8(), collision = r.u8();
            const auto damage = r.boolean(), reveal = r.boolean();
            const auto n = r.i32();
            if (!color || !visibility || !deaths || !collision || !damage || !reveal ||
                !n || *n < 0 || static_cast<std::size_t>(*n) > budget) return false;
            team.color = *color;
            team.visibility = *visibility;
            team.deaths = *deaths;
            team.collision = *collision;
            team.friendly_fire = *damage;
            team.see_invisible = *reveal;
            budget -= static_cast<std::size_t>(*n);
            for (int j = 0; j < *n; ++j) {
                std::string member;
                if (!text(member, Board::max_name_bytes) || (!team.members.empty() && member <= *team.members.rbegin()))
                    return false;
                team.members.insert(std::move(member));
            }
        }
    }
    const auto definitions = r.u8();
    if (!definitions || (!teams && !*definitions) || *definitions > Board::max_objectives) return false;
    const auto label = [&](contracts::BossTitle& value, const std::string* shown = nullptr) {
        if (!text(value.text, contracts::max_boss_text_bytes) || !text(value.color, 12)) return false;
        const auto present = r.u8(), enabled = r.u8();
        if (!present || !enabled) return false;
        value.present = *present;
        value.enabled = *enabled;
        return shown ? value.styles(*shown) : value.valid();
    };
    const auto format = [&](contracts::ScoreFormat& value) {
        const auto kind = r.u8();
        if (!kind || !label(value.value)) return false;
        value.kind = static_cast<contracts::ScoreFormat::Kind>(*kind);
        return value.valid();
    };
    auto available = Board::max_scores;
    for (unsigned i = 0; i < *definitions; ++i) {
        auto& def = image.objectives.emplace_back();
        if (!text(def.name, Board::max_name_bytes) || !text(def.display, Board::max_display_bytes)) return false;
        const auto hearts = r.boolean();
        if (!hearts) return false;
        def.hearts = *hearts;
        if (!criteria) continue;
        auto& settings = def.settings;
        if (!text(settings.criterion, Board::max_name_bytes) || !label(settings.style, &def.display)) return false;
        const auto automatic = r.boolean();
        if (!automatic || !format(settings.format)) return false;
        settings.automatic = *automatic;
        const auto count = r.i32();
        if (!count || *count < 0 || static_cast<std::size_t>(*count) > available) return false;
        available -= *count;
        for (int j = 0; j < *count; ++j) {
            std::string name;
            if (!text(name, Board::max_name_bytes) ||
                (!settings.rows.empty() && name <= settings.rows.rbegin()->first)) return false;
            auto& row = settings.rows[std::move(name)];
            const auto enabled = r.boolean(), display = r.boolean();
            if (!enabled || !display || (*display && !label(row.display.emplace())) || !format(row.format)) return false;
            row.enabled = *enabled;
            const auto hi = r.i64(), lo = r.i64();
            if (!hi || !lo) return false;
            row.profile = {static_cast<std::uint64_t>(*hi), static_cast<std::uint64_t>(*lo)};
        }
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
    if (image.extended() != criteria || !Board::restore(image)) return false;
    scores = gameplay::ScoreSnapshot(std::move(image));
    return true;
}

bool decode_body(BodyReader& b, Checkpoint& c) {
    if ((b.base == detail::player_format) != (contracts::has_player_rules(c.rules_id))) return false;
    auto& s = c.state;
    if (b.base >= 7) {
        std::size_t levels = 0;
        if (!b.u64(s.time) || !b.u64(s.next_entity_id)) return false;
        if (b.base >= detail::identity_format && !b.uuid(s.entity_namespace.emplace())) return false;
        if (b.base >= 8 && !b.u64(s.started)) return false;
        if (b.item_portals) {
            bool restart{};
            if (!b.get(b.r.boolean(), restart)) return false;
            if (restart) {
                b.error = "item portal restart intent is not supported";
                return false;
            }
        }
        if (b.scoreboard && !decode_scores(b.r, s.scores, b.teams, b.criteria)) {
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
        if (b.editors && !b.templates(s.templates)) {
            b.error = "malformed structure templates";
            return false;
        }
        if (b.base >= 10) {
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
        if (b.base >= 11 && !b.get(b.r.varlong(), s.day_time)) return false;
        if (b.base >= 12) {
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
        if (b.base >= detail::first_sequence_format) {
            std::uint8_t flags{};
            if (!b.get(b.r.i32(), s.sequence_settings.salt) || !b.get(b.r.u8(), flags)) return false;
            if (flags > 3) {
                b.error = "invalid random sequence settings";
                return false;
            }
            s.sequence_settings.include_world_seed = (flags & 1) != 0;
            s.sequence_settings.include_sequence_id = (flags & 2) != 0;
        }
        if (b.base >= 26) {
            if (!b.get(b.r.u8(), s.difficulty)) return false;
            if (s.difficulty > contracts::max_difficulty) {
                b.error = "invalid difficulty";
                return false;
            }
        }
        if (b.programs && !b.get(b.r.boolean(), s.command_blocks)) return false;
        s.forced_modes = b.forced_modes;
        if (s.forced_modes && !s.command_blocks) return false;
        if (b.invasions) {
            const auto key = [&](contracts::PlayerKey& k) {
                std::int64_t high{}, low{};
                if (!b.get(b.r.i64(), high) || !b.get(b.r.i64(), low)) return false;
                k = {std::uint64_t(high), std::uint64_t(low)};
                return true;
            };
            std::uint16_t n{};
            if (!b.get(b.r.u16(), n)) return false;
            for (unsigned i = 0; i < n; ++i) {
                auto& m = s.raids.marks.emplace_back();
                std::uint8_t dim{};
                if (!key(m.player) || !b.pos(m.origin) || !b.get(b.r.u8(), dim)) return false;
                m.dimension = static_cast<contracts::DimensionId>(dim);
            }
            for (auto& level : s.raids.levels) {
                if (!b.get(b.r.i32(), level.last_id) || !b.get(b.r.i32(), level.clock) ||
                    !b.get(b.r.u16(), n)) return false;
                for (unsigned i = 0; i < n; ++i) {
                    auto& r = level.events.emplace_back();
                    bool spawn{};
                    std::uint8_t status{};
                    std::uint16_t count{};
                    if (!b.get(b.r.i32(), r.id) || !b.pos(r.center) || !b.get(b.r.boolean(), spawn) ||
                        (spawn && !b.pos(r.spawn.emplace())) || !b.get(b.r.i64(), r.ticks) ||
                        !b.get(b.r.u16(), r.cooldown) || !b.get(b.r.u16(), r.post) ||
                        !b.get(b.r.u16(), r.celebration) || !b.get(b.r.u8(), r.omen) ||
                        !b.get(b.r.u8(), r.groups) || !b.get(b.r.u8(), r.waves) ||
                        !b.get(b.r.u8(), status) || !b.get(b.r.boolean(), r.started) ||
                        !b.get(b.r.boolean(), r.active) || !b.get(b.r.f32(), r.total) ||
                        !b.get(b.r.u16(), count)) return false;
                    r.status = static_cast<gameplay::RaidStatus>(status);
                    for (unsigned j = 0; j < count; ++j) if (!key(r.heroes.emplace_back())) return false;
                    if (!b.get(b.r.u16(), count)) return false;
                    for (unsigned j = 0; j < count; ++j) {
                        auto& m = r.members.emplace_back();
                        if (!key(m.uuid) || !b.get(b.r.f32(), m.health) ||
                            !b.get(b.r.u8(), m.wave)) return false;
                    }
                }
            }
            if (s.raids.empty() || !s.raids.valid()) return false;
        }
        if (b.patrol_timer && (!b.spawn_monsters || !b.get(b.r.u16(), s.patrol_delay) ||
                               !s.patrol_delay || s.patrol_delay > 13199)) return false;
        if (b.insomnia_timer && (!b.spawn_monsters || !b.get(b.r.u16(), s.insomnia_delay) ||
                               !s.insomnia_delay || s.insomnia_delay > 2380)) return false;
        if (b.difficulty_lock && (!b.get(b.r.boolean(), s.difficulty_locked) || !s.difficulty_locked)) return false;
        if (b.host_rules) {
            auto& r = s.host_rules;
            if (!b.get(b.r.boolean(), r.hardcore) || !b.get(b.r.boolean(), r.pvp) || !b.get(b.r.boolean(), r.nether) || !b.get(b.r.i32(), r.size) ||
                !b.get(b.r.i32(), r.chain) || !r.valid() || r == contracts::HostRules{}) return false;
        }
        if (b.darkness && (!b.get(b.r.u8(), s.darkness.emplace()) || *s.darkness > 11)) return false;
        if (b.sieges) {
            std::uint8_t stage{};
            if (!b.spawn_monsters || !b.pos(s.siege.spot) || !b.get(b.r.u8(), s.siege.left) ||
                !b.get(b.r.u8(), s.siege.delay) || !b.get(b.r.u8(), stage) || !stage) return false;
            s.siege.stage = static_cast<gameplay::SiegeState::Stage>(stage);
            if (!s.siege.valid()) return false;
        }
        if (b.trader_timer) {
            auto& t = s.traders;
            protocol::Uuid last{};
            if (!b.get(b.r.i32(),t.delay) || !b.get(b.r.u8(),t.chance) || !b.get(b.r.u16(),t.interval) ||
                !b.get(b.r.uuid(),last)) return false;
            t.last = {last.high,last.low};
            if (!t.valid() || t == gameplay::TraderSchedule{}) return false;
        }
        if (b.world_border) {
            auto& border = s.border;
            if (!b.get(b.r.f64(), border.x) || !b.get(b.r.f64(), border.z) || !b.get(b.r.f64(), border.from) ||
                !b.get(b.r.f64(), border.to) || !b.get(b.r.i64(), border.duration) || !b.get(b.r.i64(), border.elapsed) ||
                !b.get(b.r.f64(), border.damage) || !b.get(b.r.f64(), border.buffer) ||
                !b.get(b.r.i32(), border.warning_blocks) || !b.get(b.r.i32(), border.warning_seconds)) return false;
            if (!border.valid() || border == contracts::WorldBorder{}) return false;
        }
        if (b.scheduled_functions) {
            std::size_t count{};
            if (!b.get(b.r.length(contracts::max_scheduled_functions, 1), count) || !count) return false;
            std::vector<gameplay::FunctionSchedule::Entry> entries(count);
            for (auto& entry : entries)
                if (!b.get(b.r.varlong(), entry.due) || !b.get(b.r.boolean(), entry.tag) ||
                    !b.get(b.r.string(contracts::max_storage_id_bytes), entry.id)) return false;
            auto schedule = gameplay::FunctionSchedule::restore(std::move(entries));
            if (!schedule) {
                b.error = "invalid function schedule";
                return false;
            }
            s.schedule = std::move(*schedule);
        }
        if (b.world_spawn) {
            auto& home = s.world_spawn.emplace();
            if (!b.pos(home.position) || !b.get(b.r.f32(), home.angle) || !home.valid()) return false;
        }
        if (b.default_mode) {
            std::uint8_t mode{};
            if (!b.get(b.r.u8(), mode) || mode > 3) {
                b.error = "invalid default game mode";
                return false;
            }
            s.default_game_mode = mode;
        }
        if (b.end_fight) {
            auto& fight = s.end_fight.emplace();
            const auto uuid = [&](entity::Uuid& id) {
                std::int64_t high{}, low{};
                if (!b.get(b.r.i64(), high) || !b.get(b.r.i64(), low)) return false;
                id = {std::bit_cast<std::uint64_t>(high), std::bit_cast<std::uint64_t>(low)};
                return id != entity::Uuid{};
            };
            std::uint8_t bits{}, count{};
            if (!b.get(b.r.u8(), bits) || (bits & 128U) || (bits & 72U) == 72U) {
                b.error = "invalid End fight flags";
                return false;
            }
            fight.needs_scan = bits & 1U;
            fight.killed = bits & 2U;
            fight.previously_killed = bits & 4U;
            fight.find_crystals = bits & 8U;
            if ((bits & 32U) && !uuid(fight.dragon.emplace())) {
                b.error = "invalid dragon identity";
                return false;
            }
            if (bits & 16U) {
                auto& p = fight.portal.emplace();
                if (!b.get(b.r.i32(), p.x) || !b.get(b.r.i32(), p.y) || !b.get(b.r.i32(), p.z)) return false;
            }
            if (!b.get(b.r.u8(), count) || count > 20) {
                b.error = "invalid End gateway count";
                return false;
            }
            fight.gateways.resize(count);
            for (auto& index : fight.gateways) if (!b.get(b.r.u8(), index)) return false;
            std::int32_t crystals{};
            if (!b.get(b.r.u8(), fight.audience_clock) || !b.get(b.r.u8(), fight.crystal_clock) ||
                !b.get(b.r.u16(), fight.absent_ticks) || !b.get(b.r.i32(), crystals)) return false;
            fight.crystals = std::bit_cast<std::uint32_t>(crystals);
            if (bits & 64U) {
                if (!b.get(b.r.u16(), fight.ritual_tick)) return false;
                for (auto& id : fight.offerings) if (!uuid(id)) {
                    b.error = "invalid End crystal offering";
                    return false;
                }
            }
            if (!fight.valid()) {
                b.error = "invalid End fight";
                return false;
            }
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
            if (b.base >= 8) {
                std::size_t presences = 0;
                if (!b.u64(l.last_active)) return false;
                if (b.base >= 13 && !b.u64(l.random)) return false;
                if (b.base >= 27) {
                    std::int32_t state{};
                    if (!b.get(b.r.i32(), state)) return false;
                    l.random_tick = static_cast<std::uint32_t>(state);
                }
                if (b.base >= detail::first_sequence_format) {
                    std::size_t sequences = 0;
                    if (!b.count(sequences, 17)) return false;
                    for (std::size_t q = 0; q < sequences; ++q) {
                        std::string id;
                        std::int64_t low{}, high{};
                        if (!b.get(b.r.string(protocol::max_string_units), id) || !b.get(b.r.i64(), low) || !b.get(b.r.i64(), high)) return false;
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
                        || !(b.base >= 13 ? b.vec(presence.position) : b.fixed_vec(presence.position))
                        || !b.get(b.r.boolean(), presence.spectator) || (b.base >= 50 && !b.get(b.r.u8(), presence.held)))
                        return false;
                    if (b.section_order) {
                        std::int64_t rank{};
                        if (!b.get(b.r.i64(), rank)) return false;
                        presence.arrival = std::bit_cast<std::uint64_t>(rank);
                    }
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
    if (b.base < 9 && s.time < UINT64_MAX)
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
        if (b.base >= 2 && b.base < 8 && !b.get(b.r.u8(), load_radius)) return false;
        if (b.base >= 7) {
            std::uint8_t dimension{};
            if (!b.get(b.r.u8(), dimension)) return false;
            if (!contracts::valid_dimension(dimension)) {
                b.error = "invalid ticket level";
                return false;
            }
            t.dimension = static_cast<contracts::DimensionId>(dimension);
        }
        if (b.base >= 8) {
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
    if (b.base >= 4) {
        if (!b.count(n, 16 + 5 * (contracts::player_slots + 1))) return false;
        for (std::size_t i = 0; i < n; ++i) {
            gameplay::PlayerInventory p;
            std::int64_t hi{}, lo{};
            if (!b.get(b.r.i64(), hi) || !b.get(b.r.i64(), lo) || !b.stack(p.cursor)) return false;
            for (auto& st : p.slots)
                if (!b.stack(st)) return false;
            if (b.extra_equipment)
                for (auto& st : p.extra_equipment)
                    if (!b.stack(st)) return false;
            std::size_t drag = 0;
            if (!b.get(b.r.u8(), p.drag_stage) || !b.get(b.r.u8(), p.drag_type) || !b.count(drag, 2)) return false;
            p.drag_slots.resize(drag);
            for (auto& slot : p.drag_slots)
                if (!b.get(b.r.i16(), slot)) return false;
            if (b.base >= 29)
                for (auto& st : p.table)
                    if (!b.stack(st)) return false;
            if (b.base >= 30) {
                for (auto& st : p.cutter)
                    if (!b.stack(st)) return false;
                if (!b.get(b.r.i16(), p.cutter_recipe)) return false;
            }
            if (b.base >= 31)
                for (auto& st : p.smith)
                    if (!b.stack(st)) return false;
            if (b.base >= 33)
                for (auto& st : p.grind)
                    if (!b.stack(st)) return false;
            if (b.base >= 34) {
                for (auto& st : p.loom)
                    if (!b.stack(st)) return false;
                if (!b.get(b.r.i16(), p.loom_pattern)) return false;
            }
            if (b.base >= 37 && (!b.get(b.r.varint(), p.xp_level) || !b.get(b.r.f32(), p.xp_progress) || !b.get(b.r.varint(), p.xp_total)
                                    || !b.u64(p.xp_ready)))
                return false;
            if (b.base >= 40) {
                for (auto& st : p.anvil)
                    if (!b.stack(st)) return false;
                if (!b.get(b.r.string(256), p.anvil_name) || !b.get(b.r.varint(), p.anvil_cost) || p.anvil_cost < 0) return false;
            }
            if (b.base >= 41) {
                for (auto& st : p.enchant)
                    if (!b.stack(st)) return false;
                for (std::size_t k = 0; k < 3; ++k)
                    if (!b.get(b.r.varint(), p.enchant_costs[k]) || !b.get(b.r.varint(), p.enchant_clues[k])
                        || !b.get(b.r.varint(), p.enchant_clue_levels[k]) || p.enchant_costs[k] < 0 || p.enchant_clues[k] < -1
                        || p.enchant_clue_levels[k] < -1)
                        return false;
                if (!b.get(b.r.i32(), p.xp_seed)) return false;
            }
            if (b.base >= 43) {
                bool viewing{};
                if (!b.get(b.r.boolean(), viewing)) return false;
                if (viewing) {
                    contracts::BlockPos at;
                    if (!b.pos(at)) return false;
                    p.viewing = at;
                }
            }
            if (b.base >= 46)
                for (auto& st : p.ender)
                    if (!b.stack(st)) return false;
            if (b.base >= 49)
                for (auto& st : p.cartography)
                    if (!b.stack(st)) return false;
            if (b.base >= 51) {
                std::size_t known{};
                if (!b.count(known, 1)) return false;
                for (std::size_t k = 0; k < known; ++k) {
                    std::uint64_t r{};
                    // Ascending, each once.
                    if (!b.u64(r) || r > UINT32_MAX || (!p.known_crafting.empty() && r <= p.known_crafting.back())) return false;
                    p.known_crafting.push_back(static_cast<std::uint32_t>(r));
                }
            }
            if (b.knowledge) {
                auto bytes = b.r.prefixed_bytes(contracts::Knowledge::max_bytes);
                if (!bytes) return false;
                auto journal = contracts::Knowledge::read(*bytes);
                if (!journal) return false;
                p.knowledge = std::move(*journal);
            }
            if (b.command_names && (!b.get(b.r.string(16), p.profile.command_name) ||
                (!p.profile.command_name.empty() && !contracts::BindPlayerName::legal(p.profile.command_name)))) return false;
            if (b.player_profile && !decode_profile(b, p.profile, c.bundle_id == "java-1.21.8")) return false;
            if (b.statistics && !decode_statistics(b, p.statistics, c.bundle_id == "java-1.21.8" ? 772 : 769)) return false;
            if (b.merchants) {
                std::uint64_t id{};
                if (!b.u64(id)) return false;
                if (id) {
                    auto& m = p.merchant.edit();
                    m.target.value = id;
                    if (!b.get(b.r.u8(), m.offer) || !b.get(b.r.i32(), m.standing)) return false;
                    if (b.hero_prices && (!b.get(b.r.u16(), m.hero) || m.hero > 256)) return false;
                    for (auto& slot : m.payment) if (!b.stack(slot)) return false;
                }
            }
            if (b.base >= 52 && (!b.get(b.r.varint(), p.table_recipe) || p.table_recipe < -1)) return false;
            if (b.base >= 53)
                for (auto& st : p.beacon)
                    if (!b.stack(st)) return false;
            p.player = {static_cast<std::uint64_t>(hi), static_cast<std::uint64_t>(lo)};
            if (b.base >= detail::player_format) {
                bool present{};
                if (!b.get(b.r.boolean(), present) || (present && !decode_avatar(b, p.avatar.emplace()))) return false;
                if (present && b.walk_effects && !read_footsteps(b, p.avatar->footsteps)) return false;
                if (present && b.locator && !read_locator(b, p.avatar->locator, true)) return false;
                if (present && b.command_tags && !decode_tags(b, p.avatar->labels)) return false;
                if (present && b.client_loading && (!b.get(b.r.u8(), p.avatar->loading) || p.avatar->loading > gameplay::client_loading_turns)) return false;
            }
            if (b.shoulder_birds) {
                if (!b.get(b.r.u8(), p.shoulder_mask) || p.shoulder_mask > 3) return false;
                if (p.shoulder_mask) {
                    gameplay::LevelDump attachment;
                    if (!p.avatar || !b.get(b.r.u8(), p.shoulder_delay) ||
                        !b.get(b.r.boolean(), p.shoulder_release)) return false;
                    attachment.dimension = p.avatar->dimension;
                    if (!decode_entity_list(b, attachment, 2)) return false;
                    p.shoulders = std::move(attachment.entities);
                    if (!p.valid_shoulders()) return false;
                }
            }
            if (b.root_boats) {
                gameplay::LevelDump attachment;
                if (p.avatar) attachment.dimension = p.avatar->dimension;
                if (!decode_entity_list(b, attachment, b.rider_lists ? gameplay::RiderList::most : 2) || (!p.avatar && !attachment.entities.empty())) return false;
                p.saved_boat = std::move(attachment.entities);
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
    if (b.base >= 49) {
        // One-byte ID, two centers, scale, dimension, flags and the pixels.
        // Format 50 added a holder count, which can be a single zero byte.
        const auto min_map_bytes = gameplay::map_pixels + (b.base >= 50 ? 13u : 12u);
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
            if (b.base >= 50) {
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
            if (b.map_pins) {
                std::size_t count{};
                if (!b.count(count, 14) || count > gameplay::map_marker_limit) return false;
                for (std::size_t j = 0; j < count; ++j) {
                    auto& pin = m.banners.emplace_back();
                    if (!b.pos(pin.pos) || !b.get(b.r.u8(), pin.dye)) return false;
                    pin.facing = pin.dye >> 4;
                    pin.dye &= 15;
                    auto label = b.r.prefixed_bytes(gameplay::map_name_limit);
                    if (!label) return false;
                    if (!label->empty()) pin.label = contracts::Blob(std::move(*label));
                }
                if (!b.count(count, 21) || count > gameplay::map_marker_limit) return false;
                for (std::size_t j = 0; j < count; ++j) {
                    auto& frame = m.frames.emplace_back();
                    if (!b.pos(frame.pos) || !b.get(b.r.i32(), frame.angle) || !b.get(b.r.i32(), frame.entity) ||
                        !b.get(b.r.u8(), frame.facing)) return false;
                }
                if (!m.valid_markers()) { b.error = "invalid map attachments"; return false; }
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
    if ((layout.jukeboxes || layout.vaults || layout.trials || layout.conduits || layout.programs || layout.gateways || layout.catalysts || layout.shriekers || layout.sensors || layout.signs || layout.campfires || layout.decorated_pots || layout.deferred_loot) && !column.valid_bound_inventories(true, false))
        throw std::invalid_argument("invalid bound inventory column");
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
        layout.spawn_water_ambient || layout.spawn_monsters || layout.scheduled_functions || layout.command_storage || layout.saved_pearls || layout.end_fight || layout.default_mode || layout.adventure || layout.avatar_travel || layout.player_motion || layout.sparse_sequences || layout.scoreboard || layout.bossbars || layout.boss_order || layout.base != format ||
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
        BodyReader b{layout, Reader(*payload), {}};
        // These fields are restored only from the world record. A column
        // may carry a prerequisite marker without carrying the world data.
        b.scoreboard = b.teams = b.criteria = b.bossbars = b.boss_order = false;
        b.avatar_travel = b.player_spawn = b.player_sleep = b.default_mode = false;
        b.command_storage = b.player_motion = b.vertical_motion = b.gliding = false;
        b.extra_equipment = b.knowledge = b.player_profile = b.statistics = false;
        if (!it->read(b, column) || b.r.remaining()) return std::unexpected("invalid column field " + *tag);
    }
    if (r.remaining() || column.chunks.size() != 1 || column.chunks.front().pos != key.pos)
        return std::unexpected("invalid column table");
    CheckpointFormat actual{format};
    if (auto ok = observe_timers(actual, column); !ok) return std::unexpected(ok.error());
    if ((actual.editors || actual.jukeboxes || actual.vaults || actual.trials || actual.conduits || actual.programs || actual.gateways || actual.catalysts || actual.shriekers || actual.sensors || actual.signs || actual.campfires || actual.decorated_pots || actual.deferred_loot) && !column.valid_bound_inventories(true, false))
        return std::unexpected("invalid bound inventory column");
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
    for (const auto& m : c.state.maps) {
        if (!m.valid_markers()) return std::unexpected("invalid map attachment");
        format.map_pins |= !m.banners.empty() || !m.frames.empty();
    }
    format.spawn_water_ambient = c.state.spawn_water_ambient;
    if (format.spawn_water_ambient && c.rules_id != contracts::portal_rules)
        return std::unexpected("water ambient spawning requires v15");
    format.spawn_monsters = c.state.spawn_monsters;
    if (format.invasions && c.rules_id != contracts::portal_rules) return std::unexpected("raids require v15");
    if (format.spawn_monsters && c.rules_id != contracts::portal_rules)
        return std::unexpected("monster spawning requires v15");
    format.saved_pearls = c.state.has_saved_pearls();
    if (format.saved_pearls && c.rules_id != contracts::portal_rules)
        return std::unexpected("saved pearls require v15");
    format.end_fight = c.state.end_fight.has_value();
    format.editors = !c.state.templates.empty();
    format.programs = c.state.command_blocks;
    format.forced_modes = c.state.forced_modes;
    format.invasions = !c.state.raids.empty();
    format.patrol_timer = c.state.patrol_delay != 0;
    format.insomnia_timer = c.state.insomnia_delay != 0;
    format.client_loading = has_loading_client(c.state);
    format.darkness = c.state.darkness.has_value();
    format.sieges = c.state.siege != gameplay::SiegeState{};
    format.difficulty_lock = c.state.difficulty_locked;
    format.host_rules = c.state.host_rules != contracts::HostRules{};
    format.trader_timer = c.state.traders != gameplay::TraderSchedule{};
    format.world_border = c.state.border != contracts::WorldBorder{};
    if (format.world_border && (c.rules_id != contracts::portal_rules || !c.state.border.valid()))
        return std::unexpected("a world border requires valid v15 state");
    format.scheduled_functions = !c.state.schedule.empty();
    format.world_spawn = c.state.world_spawn.has_value();
    format.boat_rides |= std::ranges::any_of(c.state.players, [](const auto& p) {
        return p.avatar && p.avatar->vehicle.value;
    });
    if (format.end_fight && (c.rules_id != contracts::portal_rules || !c.state.end_fight->valid()))
        return std::unexpected("End fight requires valid v15 state");
    format.default_mode = c.state.default_game_mode.has_value();
    if (format.default_mode && (c.rules_id != contracts::portal_rules || *c.state.default_game_mode > 3))
        return std::unexpected("invalid default game mode");
    format.adventure = has_adventure(c.state);
    if (format.adventure && c.rules_id != contracts::portal_rules)
        return std::unexpected("adventure requires v15");
    format.avatar_travel = has_avatar_travel(c.state);
    format.player_motion = has_player_motion(c.state);
    format.vertical_motion = has_vertical_motion(c.state);
    format.gliding = has_glide(c.state);
    format.sensors |= has_stride(c.state);
    for (const auto& inv : c.state.players) if (inv.avatar) {
        if (!inv.avatar->footsteps.valid()) return std::unexpected("invalid footstep state");
        format.walk_effects |= inv.avatar->footsteps.active();
        if (!inv.avatar->locator.read().valid(true)) return std::unexpected("invalid locator settings");
        format.locator |= inv.avatar->locator.read().active();
        format.player_attributes |= inv.avatar->living.keeps_attributes();
        format.command_tags |= !inv.avatar->labels.values().empty();
    }
    format.section_order = has_section_order(c.state);
    format.extra_equipment = has_extra_equipment(c.state);
    format.statistics = has_statistics(c.state);
    format.merchants = has_merchants(c.state);
    format.hero_prices = hero_prices(c.state);
    if (!observe_root_boats(format, c.state)) return std::unexpected("invalid RootVehicle");
    if (!valid_statistics(c)) return std::unexpected("invalid player statistics");
    format.player_profile = has_profile(c.state);
    format.command_names = has_command_names(c.state);
    if (!valid_profiles(c)) return std::unexpected("invalid player profile");
    format.knowledge = has_knowledge(c.state);
    if (!valid_knowledge(c)) return std::unexpected("invalid player knowledge");
    if (!valid_player_extras(c)) return std::unexpected("invalid section order or equipment");
    if (!valid_player_motion(c)) return std::unexpected("invalid player motion or incompatible rules");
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
    format.teams = !c.state.scores.image().teams.empty();
    format.criteria = c.state.scores.image().extended();
    if (format.scoreboard && (c.rules_id != contracts::portal_rules || !gameplay::Scoreboard::restore(c.state.scores.image())))
        return std::unexpected("invalid or inactive global scoreboard");
    for (const auto& level : c.state.levels) {
        if (auto ok = observe_timers(format, level, &c); !ok) return std::unexpected(ok.error());
        format.sparse_sequences |= has_sparse_sequences(level);
        for (const auto& e : level.entities) {
            if (!e.matches_kind()) return std::unexpected("entity state of another kind");
            if (e.kind == gameplay::EntityKind::fishing_bobber && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive fishing line");
            if (e.kind == gameplay::EntityKind::eye_of_ender && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive ender eye");
            if (e.exhibition() && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive exhibit");
            if (e.hanging() && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive hanging entity");
            if (e.kind == gameplay::EntityKind::evoker_fangs && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive evoker fangs");
            if (e.kind == gameplay::EntityKind::ominous_item_spawner && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive ominous item");
            if (e.kind == gameplay::EntityKind::area_effect_cloud && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive cloud");
            if (e.uses_mob_payload() && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive ground mob");
            if (e.spider_family() && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive spider");
            if (e.kind == gameplay::EntityKind::creeper && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive creeper");
            if (e.fish_family() && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive fish");
            if (e.kind == gameplay::EntityKind::primed_tnt && e.tnt().lit_by != entity::Uuid{} && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive TNT lighter");
            if (e.skeleton_family() && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive skeleton");
            if (e.zombie_family() && c.rules_id != contracts::portal_rules)
                return std::unexpected("inactive zombie");
            // v14 and v15 share base 55. Reject inactive creature state
            // before planning either a snapshot or a column generation.
            if ((e.air != gameplay::damage::max_air || e.frozen_ticks || e.contact.present()) &&
                (c.rules_id != contracts::portal_rules || !e.contact.valid(e.frozen_ticks) ||
                 (!gameplay::animal_species(e.kind) && e.kind != gameplay::EntityKind::endermite &&
                  !e.undead_family() && !e.fish_family() && !e.has_ground_body())))
                return std::unexpected("invalid or inactive creature state");
            if (e.kind == gameplay::EntityKind::item && !e.item().rotation.finite())
                return std::unexpected("invalid item rotation");
            observe(format, e, level.dimension);
        }
    }
    if (format.section_order && !gameplay::valid_avatars(c.state, format.base == detail::player_format,
                                                         format.avatar_travel || format.player_motion, format.adventure, format.locator))
        return std::unexpected("invalid section order");
    if (format.decorated_pots || format.vaults || format.trials || format.conduits || format.programs || format.gateways || format.catalysts || format.minecarts || format.shriekers || format.sensors || format.signs || format.campfires || format.boat_hulls || format.merchants || format.root_boats || format.boat_rides || format.cart_devices || format.lingering_bottles || format.world_spawn || format.lingering_clouds || format.forced_modes || format.small_loot || format.wide_outputs || format.command_carts || format.fangs || format.patrol_timer || format.invasions || format.hero_prices || format.guided || format.golem_throws || format.insomnia_timer || format.shoulder_birds || format.bee_hives || format.trader_timer || format.scheduled_functions || format.difficulty_lock || format.host_rules || format.editors || format.section_places || format.tnt_lighters || format.creature_targets || format.rider_lists || format.entity_extras || format.hive_residents || format.creature_attributes || format.player_attributes || format.open_doors || format.egg_visits || format.farm_leisure || format.voices || format.raider_pauses || format.client_loading || format.darkness || format.sieges || format.portal_kinds || format.spawner_plans || format.world_border || format.command_tags || format.wall_objects || format.exhibitions || format.pale_hearts || format.seeker_eyes || format.cart_loot || (format.cart_pitch && format.base == player_format) || format.rail_seats || format.map_pins || format.locator || format.walk_effects || format.ominous_items || format.mob_splashes || format.wind_charges || format.llama_spit || format.visual_bolt || format.undead_archive || format.leashes || format.excavations || format.equipment || format.breezes || format.infected || format.villagers || format.cats || format.witches || format.ghasts || format.blazes || format.fireballs || format.transit || format.dragons || format.end_crystals || format.husks_and_wither_skeletons || format.wardens || format.endermen || format.slimes || format.iron_golems || format.silverfish || format.deferred_loot || format.ground_roams || format.jukeboxes || format.item_throwers || format.spiders || format.mob_spawners || format.undead_traits || format.undead_effects || format.fishing || format.clouds || format.creepers || format.fish || format.piglins || format.lightning || format.launch_data || format.mob_arrows || format.skeletons || format.ownerless_throws || format.projectile_tags || format.tridents || format.arrow_origins || format.drowned || format.rockets || format.crossbows || format.zombies || format.splashes || format.endermites || format.saved_pearls || format.pearls || format.bottles || format.eggs || format.snowballs || format.item_owners || format.player_arrows || format.animals || format.summoned_items || format.pending_hoppers || format.item_portals || format.item_no_gravity || format.spawners)
        if (auto ok = check_hosts(c, sections); !ok) return std::unexpected(ok.error());
    if ((format.equipment & equipment_marker(contracts::SpawnerMob::happy_ghast)) && c.bundle_id != "java-1.21.8")
        return std::unexpected("happy ghasts require 1.21.8");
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
    for (const auto& m : c.state.maps)
        actual.map_pins |= !m.banners.empty() || !m.frames.empty();
    actual.spawn_water_ambient = c.state.spawn_water_ambient;
    actual.spawn_monsters = c.state.spawn_monsters;
    actual.saved_pearls = c.state.has_saved_pearls();
    actual.end_fight = c.state.end_fight.has_value();
    actual.programs = c.state.command_blocks;
    actual.forced_modes = c.state.forced_modes;
    actual.invasions = !c.state.raids.empty();
    actual.patrol_timer = c.state.patrol_delay != 0;
    actual.insomnia_timer = c.state.insomnia_delay != 0;
    actual.client_loading = has_loading_client(c.state);
    actual.darkness = c.state.darkness.has_value();
    actual.sieges = c.state.siege != gameplay::SiegeState{};
    actual.difficulty_lock = c.state.difficulty_locked;
    actual.host_rules = c.state.host_rules != contracts::HostRules{};
    actual.trader_timer = c.state.traders != gameplay::TraderSchedule{};
    actual.world_border = c.state.border != contracts::WorldBorder{};
    actual.scheduled_functions = !c.state.schedule.empty();
    actual.world_spawn = c.state.world_spawn.has_value();
    actual.boat_rides |= std::ranges::any_of(c.state.players, [](const auto& p) {
        return p.avatar && p.avatar->vehicle.value;
    });
    actual.default_mode = c.state.default_game_mode.has_value();
    actual.adventure = has_adventure(c.state);
    actual.avatar_travel = has_avatar_travel(c.state);
    actual.player_motion = has_player_motion(c.state);
    actual.vertical_motion = has_vertical_motion(c.state);
    actual.gliding = has_glide(c.state);
    actual.sensors |= has_stride(c.state);
    for (const auto& inv : c.state.players)
        actual.walk_effects |= inv.avatar && inv.avatar->footsteps.active();
    for (const auto& inv : c.state.players) {
        actual.locator |= inv.avatar && inv.avatar->locator.read().active();
        actual.player_attributes |= inv.avatar && inv.avatar->living.keeps_attributes();
    }
    for (const auto& inv : c.state.players)
        actual.command_tags |= inv.avatar && !inv.avatar->labels.values().empty();
    actual.section_order = has_section_order(c.state);
    actual.extra_equipment = has_extra_equipment(c.state);
    actual.statistics = has_statistics(c.state);
    actual.merchants = has_merchants(c.state);
    actual.hero_prices = hero_prices(c.state);
    if (!observe_root_boats(actual, c.state)) return std::unexpected("invalid RootVehicle");
    if (!valid_statistics(c)) return std::unexpected("invalid player statistics");
    actual.player_profile = has_profile(c.state);
    actual.command_names = has_command_names(c.state);
    if (!valid_profiles(c)) return std::unexpected("invalid player profile");
    actual.knowledge = has_knowledge(c.state);
    if (!valid_knowledge(c)) return std::unexpected("invalid player knowledge");
    actual.player_spawn = has_player_spawn(c.state);
    actual.player_sleep = has_player_sleep(c.state);
    actual.scoreboard = !c.state.scores.empty();
    actual.teams = !c.state.scores.image().teams.empty();
    actual.criteria = c.state.scores.image().extended();
    actual.command_storage = !c.state.command_storage.empty();
    actual.editors = !c.state.templates.empty();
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
                        actual.fluid_targets != format.fluid_targets || actual.tick_targets != format.tick_targets || actual.scoreboard != format.scoreboard || actual.teams != format.teams ||
                        actual.criteria != format.criteria ||
                        actual.zombies != format.zombies || actual.crossbows != format.crossbows ||
                        actual.rockets != format.rockets ||
                        actual.attached_rockets != format.attached_rockets ||
                        actual.gliding != format.gliding ||
                        actual.cart_devices != format.cart_devices ||
                        actual.fireballs != format.fireballs ||
                        actual.transit != format.transit || actual.dragons != format.dragons ||
                        actual.end_crystals != format.end_crystals ||
                        actual.boat_hulls != format.boat_hulls || actual.boat_rides != format.boat_rides ||
                        actual.world_spawn != format.world_spawn ||
                        actual.forced_modes != format.forced_modes ||
                        actual.small_loot != format.small_loot ||
                        actual.wide_outputs != format.wide_outputs ||
                        actual.command_carts != format.command_carts ||
                        actual.wind_charges != format.wind_charges || actual.llama_spit != format.llama_spit || actual.visual_bolt != format.visual_bolt || actual.undead_archive != format.undead_archive || actual.leashes != format.leashes || actual.excavations != format.excavations ||
                        actual.scheduled_functions != format.scheduled_functions || actual.difficulty_lock != format.difficulty_lock || actual.host_rules != format.host_rules || actual.editors != format.editors || actual.section_places != format.section_places || actual.tnt_lighters != format.tnt_lighters || actual.creature_targets != format.creature_targets || actual.rider_lists != format.rider_lists || actual.entity_extras != format.entity_extras || actual.hive_residents != format.hive_residents || actual.creature_attributes != format.creature_attributes || actual.player_attributes != format.player_attributes || format.player_attributes || actual.open_doors != format.open_doors || format.creature_attributes || format.player_attributes || actual.egg_visits != format.egg_visits || actual.farm_leisure != format.farm_leisure || actual.voices != format.voices || actual.raider_pauses != format.raider_pauses || actual.client_loading != format.client_loading || actual.darkness != format.darkness || actual.sieges != format.sieges || actual.portal_kinds != format.portal_kinds || actual.spawner_plans != format.spawner_plans || actual.world_border != format.world_border || actual.command_tags != format.command_tags ||
                        actual.locator != format.locator || actual.walk_effects != format.walk_effects || actual.map_pins != format.map_pins || actual.rail_seats != format.rail_seats || actual.cart_pitch != format.cart_pitch || actual.cart_loot != format.cart_loot || actual.seeker_eyes != format.seeker_eyes || actual.pale_hearts != format.pale_hearts || actual.exhibitions != format.exhibitions || actual.wall_objects != format.wall_objects || actual.trader_timer != format.trader_timer || format.scheduled_functions || format.command_tags || actual.bee_hives != format.bee_hives || actual.shoulder_birds != format.shoulder_birds || actual.insomnia_timer != format.insomnia_timer || actual.golem_throws != format.golem_throws || actual.guided != format.guided || actual.hero_prices != format.hero_prices || actual.invasions != format.invasions || actual.patrol_timer != format.patrol_timer || actual.fangs != format.fangs || actual.pig_rides != format.pig_rides || actual.tagged_piglins != format.tagged_piglins ||
                        actual.equipment != format.equipment ||
                        actual.breezes != format.breezes ||
                        actual.infected != format.infected || actual.villagers != format.villagers ||
                        actual.ominous_items != format.ominous_items ||
                        actual.lingering_bottles != format.lingering_bottles ||
                        actual.lingering_clouds != format.lingering_clouds ||
                        actual.mob_splashes != format.mob_splashes ||
                        actual.witches != format.witches || actual.cats != format.cats ||
                        actual.blazes != format.blazes || actual.ghasts != format.ghasts ||
                        actual.wardens != format.wardens ||
                        actual.endermen != format.endermen ||
                        actual.slimes != format.slimes || actual.campfires != format.campfires ||
                        actual.decorated_pots != format.decorated_pots || actual.iron_golems != format.iron_golems || actual.silverfish != format.silverfish ||
                        actual.deferred_loot != format.deferred_loot || actual.ground_roams != format.ground_roams ||
                        actual.jukeboxes != format.jukeboxes || actual.item_throwers != format.item_throwers || actual.spiders != format.spiders ||
                        actual.section_order != format.section_order ||
                        actual.extra_equipment != format.extra_equipment ||
                        actual.root_boats != format.root_boats || actual.merchants != format.merchants ||
                        actual.statistics != format.statistics ||
                        actual.husks_and_wither_skeletons != format.husks_and_wither_skeletons ||
                        actual.vaults != format.vaults || actual.trials != format.trials || actual.conduits != format.conduits || actual.programs != format.programs || actual.gateways != format.gateways || actual.catalysts != format.catalysts || actual.minecarts != format.minecarts || actual.shriekers != format.shriekers || actual.sensors != format.sensors || actual.structures != format.structures || actual.signs != format.signs || actual.named_loot != format.named_loot ||
                        actual.player_profile != format.player_profile ||
                        actual.command_names != format.command_names ||
                        actual.knowledge != format.knowledge ||
                        actual.drowned != format.drowned || actual.arrow_origins != format.arrow_origins ||
                        actual.spawn_water_ambient != format.spawn_water_ambient ||
                        actual.spawn_monsters != format.spawn_monsters ||
                        actual.mob_spawners != format.mob_spawners ||
                        actual.undead_traits != format.undead_traits ||
                        actual.undead_effects != format.undead_effects ||
                        actual.fishing != format.fishing ||
                        actual.clouds != format.clouds ||
                        actual.creepers != format.creepers ||
                        actual.fish != format.fish ||
                        actual.fish_activity != format.fish_activity ||
                        actual.piglins != format.piglins ||
                        actual.lightning != format.lightning ||
                        actual.launch_data != format.launch_data ||
                        actual.mob_arrows != format.mob_arrows ||
                        actual.skeletons != format.skeletons ||
                        actual.ownerless_throws != format.ownerless_throws ||
                        actual.projectile_tags != format.projectile_tags || actual.tridents != format.tridents ||
                        actual.vertical_motion != format.vertical_motion ||
                        actual.player_motion != format.player_motion ||
                        actual.creature_contact != format.creature_contact ||
                        actual.creature_frost != format.creature_frost ||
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
                        actual.spawners != format.spawners || actual.adventure != format.adventure || actual.end_fight != format.end_fight || actual.default_mode != format.default_mode ||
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
    // In a split save the header has no access to external columns.
    // Check the shared ranks again with every candidate restored.
    if (format.section_order &&
        !gameplay::valid_avatars(c.state, true, format.avatar_travel || format.player_motion, format.adventure, format.locator))
        return std::unexpected("invalid section order");
    if (format.decorated_pots || format.vaults || format.trials || format.conduits || format.programs || format.gateways || format.catalysts || format.minecarts || format.shriekers || format.sensors || format.signs || format.campfires || format.boat_hulls || format.merchants || format.root_boats || format.boat_rides || format.cart_devices || format.lingering_bottles || format.world_spawn || format.lingering_clouds || format.forced_modes || format.small_loot || format.wide_outputs || format.command_carts || format.fangs || format.patrol_timer || format.invasions || format.hero_prices || format.guided || format.golem_throws || format.insomnia_timer || format.shoulder_birds || format.bee_hives || format.trader_timer || format.scheduled_functions || format.difficulty_lock || format.host_rules || format.editors || format.section_places || format.tnt_lighters || format.creature_targets || format.rider_lists || format.entity_extras || format.hive_residents || format.creature_attributes || format.player_attributes || format.open_doors || format.egg_visits || format.farm_leisure || format.voices || format.raider_pauses || format.client_loading || format.darkness || format.sieges || format.portal_kinds || format.spawner_plans || format.world_border || format.command_tags || format.wall_objects || format.exhibitions || format.pale_hearts || format.seeker_eyes || format.cart_loot || (format.cart_pitch && format.base == player_format) || format.rail_seats || format.map_pins || format.locator || format.walk_effects || format.ominous_items || format.mob_splashes || format.wind_charges || format.llama_spit || format.visual_bolt || format.undead_archive || format.leashes || format.excavations || format.equipment || format.breezes || format.infected || format.villagers || format.cats || format.witches || format.ghasts || format.blazes || format.fireballs || format.transit || format.dragons || format.end_crystals || format.husks_and_wither_skeletons || format.wardens || format.endermen || format.slimes || format.iron_golems || format.silverfish || format.deferred_loot || format.ground_roams || format.jukeboxes || format.item_throwers || format.spiders || format.mob_spawners || format.undead_traits || format.undead_effects || format.fishing || format.clouds || format.creepers || format.fish || format.piglins || format.lightning || format.launch_data || format.mob_arrows || format.skeletons || format.ownerless_throws || format.projectile_tags || format.tridents || format.arrow_origins || format.drowned || format.rockets || format.crossbows || format.zombies || format.splashes || format.endermites || format.saved_pearls || format.pearls || format.bottles || format.eggs || format.snowballs || format.item_owners || format.player_arrows || format.animals || format.summoned_items || format.pending_hoppers || format.item_portals || format.item_no_gravity || format.spawners)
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
                        format.food_follow || format.player_spawn || format.sheared || format.grazing || format.player_sleep || format.landing || format.wild || format.spawners || format.adventure || format.end_fight || format.default_mode || format.player_arrows || format.arrow_injuries || format.arrow_fire || format.arrow_ammo || format.fixed_wounds || format.animal_effects || format.item_owners || format.animal_fractions || format.wool_colors || format.snowballs || format.snow_contact || format.eggs || format.chicken_data || format.animal_levels || format.bottles || format.pearls || format.saved_pearls || format.endermites || format.farm_variants || format.splashes || format.splash_effects || format.inhabited_time || format.player_credit || format.creature_fire || format.restored_hurt || format.animal_attacker || format.animal_profile || format.animal_traits || format.animal_names || format.endermite_traits || format.creature_air || format.fluid_targets || format.creature_frost || format.creature_contact || format.zombies || format.crossbows || format.rockets || format.drowned || format.arrow_origins || format.tridents || format.player_motion || format.spawn_water_ambient || format.spawn_monsters || format.projectile_tags || format.ownerless_throws || format.mob_arrows || format.skeletons || format.launch_data || format.lightning || format.piglins || format.fish || format.creepers || format.clouds || format.fishing || format.undead_effects || format.undead_traits || format.mob_spawners || format.extra_equipment || format.section_order || format.spiders || format.item_throwers || format.jukeboxes || format.ground_roams || format.deferred_loot || format.silverfish || format.iron_golems || format.slimes || format.boat_hulls || format.merchants || format.root_boats || format.boat_rides || format.cart_devices || format.lingering_bottles || format.world_spawn || format.lingering_clouds || format.forced_modes || format.small_loot || format.wide_outputs || format.command_carts || format.fangs || format.patrol_timer || format.invasions || format.hero_prices || format.guided || format.golem_throws || format.insomnia_timer || format.shoulder_birds || format.bee_hives || format.trader_timer || format.scheduled_functions || format.difficulty_lock || format.host_rules || format.editors || format.section_places || format.tnt_lighters || format.creature_targets || format.rider_lists || format.entity_extras || format.hive_residents || format.creature_attributes || format.player_attributes || format.open_doors || format.egg_visits || format.farm_leisure || format.voices || format.raider_pauses || format.client_loading || format.darkness || format.sieges || format.portal_kinds || format.spawner_plans || format.world_border || format.command_tags || format.wall_objects || format.exhibitions || format.pale_hearts || format.seeker_eyes || format.cart_loot || format.cart_pitch || format.rail_seats || format.map_pins || format.locator || format.walk_effects || format.ominous_items || format.mob_splashes || format.wind_charges || format.llama_spit || format.visual_bolt || format.undead_archive || format.leashes || format.excavations || format.equipment || format.breezes || format.infected || format.villagers || format.cats || format.witches || format.ghasts || format.blazes || format.fireballs || format.transit || format.dragons || format.end_crystals || format.wardens || format.endermen || format.husks_and_wither_skeletons || format.vaults || format.trials || format.conduits || format.programs || format.gateways || format.catalysts || format.minecarts || format.shriekers || format.sensors || format.signs || format.campfires || format.decorated_pots || format.knowledge || format.player_profile || format.statistics || format.structures))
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
    if (format.spawn_water_ambient && c.rules_id != contracts::portal_rules)
        return std::unexpected("water ambient spawning requires v15");
    if (format.invasions && c.rules_id != contracts::portal_rules) return std::unexpected("raids require v15");
    if (format.spawn_monsters && c.rules_id != contracts::portal_rules)
        return std::unexpected("monster spawning requires v15");
    if (format.player_motion && c.rules_id != contracts::portal_rules)
        return std::unexpected("player motion requires v15");
    if (format.skeletons && c.rules_id != contracts::portal_rules)
        return std::unexpected("skeletons require v15");
    if ((format.husks_and_wither_skeletons || format.equipment || format.breezes || format.infected || format.villagers || format.cats || format.witches || format.blazes || format.ghasts || format.wardens || format.endermen || format.slimes || format.iron_golems || format.silverfish) && c.rules_id != contracts::portal_rules)
        return std::unexpected("ground mobs require v15");
    if (format.deferred_loot && c.rules_id != contracts::portal_rules)
        return std::unexpected("deferred loot requires v15");
    if (format.ground_roams && c.rules_id != contracts::portal_rules)
        return std::unexpected("ground roams require v15");
    if (format.shoulder_birds && c.rules_id != contracts::portal_rules)
        return std::unexpected("shoulder without entity rules");
    if (format.root_boats && c.rules_id != contracts::portal_rules)
        return std::unexpected("RootVehicle requires v15");
    if (format.merchants && c.rules_id != contracts::portal_rules)
        return std::unexpected("merchant payments require v15");
    if (format.statistics && c.rules_id != contracts::portal_rules)
        return std::unexpected("player statistics require v15");
    if (format.player_profile && c.rules_id != contracts::portal_rules)
        return std::unexpected("player profile requires v15");
    if (format.knowledge && c.rules_id != contracts::portal_rules)
        return std::unexpected("player knowledge requires v15");
    if (format.structures && c.rules_id != contracts::portal_rules)
        return std::unexpected("structures require v15");
    if ((format.minecarts || format.boat_hulls || format.boat_rides || format.rail_seats) && c.rules_id != contracts::portal_rules)
        return std::unexpected("extended minecarts require v15");
    if (format.transit && c.rules_id != contracts::portal_rules)
        return std::unexpected("gateway transit requires v15");
    if ((format.vaults || format.trials) && c.rules_id != contracts::portal_rules)
        return std::unexpected("trial cells require v15");
    if (format.conduits && c.rules_id != contracts::portal_rules)
        return std::unexpected("conduits require v15");
    if (format.wide_outputs && c.rules_id != contracts::portal_rules)
        return std::unexpected("wide comparator outputs require v15");
    if (format.programs && c.rules_id != contracts::portal_rules)
        return std::unexpected("command blocks require v15");
    if (format.gateways && c.rules_id != contracts::portal_rules)
        return std::unexpected("end gateways require v15");
    if (format.catalysts && c.rules_id != contracts::portal_rules)
        return std::unexpected("catalysts require v15");
    if (format.shriekers && c.rules_id != contracts::portal_rules)
        return std::unexpected("shriekers require v15");
    if (format.sensors && c.rules_id != contracts::portal_rules)
        return std::unexpected("sensors require v15");
    if (format.signs && c.rules_id != contracts::portal_rules)
        return std::unexpected("signs require v15");
    if (format.campfires && c.rules_id != contracts::portal_rules)
        return std::unexpected("campfires require v15");
    if (format.decorated_pots && c.rules_id != contracts::portal_rules)
        return std::unexpected("decorated pots require v15");
    if (format.jukeboxes && c.rules_id != contracts::portal_rules)
        return std::unexpected("jukeboxes require v15");
    if (format.item_throwers && c.rules_id != contracts::portal_rules)
        return std::unexpected("item thrower requires v15");
    if (format.spiders && c.rules_id != contracts::portal_rules)
        return std::unexpected("spiders require v15");
    if (format.section_order && c.rules_id != contracts::portal_rules)
        return std::unexpected("section order requires v15");
    if (format.extra_equipment && (c.rules_id != contracts::portal_rules || c.bundle_id != "java-1.21.8"))
        return std::unexpected("extra equipment requires 1.21.8 and v15");
    if (format.mob_spawners && c.rules_id != contracts::portal_rules)
        return std::unexpected("mob spawners require v15");
    if (format.undead_traits && c.rules_id != contracts::portal_rules)
        return std::unexpected("undead traits require v15");
    if (format.undead_effects && c.rules_id != contracts::portal_rules)
        return std::unexpected("undead effects require v15");
    if (format.fishing && c.rules_id != contracts::portal_rules)
        return std::unexpected("fishing lines require v15");
    if (format.clouds && c.rules_id != contracts::portal_rules)
        return std::unexpected("creeper clouds require v15");
    if (format.creepers && c.rules_id != contracts::portal_rules)
        return std::unexpected("creepers require v15");
    if (format.fish && c.rules_id != contracts::portal_rules)
        return std::unexpected("fish require v15");
    if (format.piglins && c.rules_id != contracts::portal_rules)
        return std::unexpected("zombified piglins require v15");
    if (format.spawner_plans && c.rules_id != contracts::portal_rules) return std::unexpected("spawner candidates require v15");
    if (format.difficulty_lock && c.rules_id != contracts::portal_rules) return std::unexpected("a difficulty lock requires v15");
    if (format.host_rules && c.rules_id != contracts::portal_rules) return std::unexpected("server rules require v15");
    if (format.editors && c.rules_id != contracts::portal_rules) return std::unexpected("structure blocks require v15");
    if (format.section_places && c.rules_id != contracts::portal_rules) return std::unexpected("section places require v15");
    if (format.tnt_lighters && c.rules_id != contracts::portal_rules) return std::unexpected("TNT lighters require v15");
    if (format.creature_attributes && c.rules_id != contracts::portal_rules)
        return std::unexpected("creature attributes require v15");
    if (format.player_attributes && c.rules_id != contracts::portal_rules)
        return std::unexpected("player attributes require v15");
    if (format.open_doors && c.rules_id != contracts::portal_rules) return std::unexpected("doors in mind require v15");
    if (format.farm_leisure && c.rules_id != contracts::portal_rules) return std::unexpected("idle farm animals require v15");
    if ((format.creature_targets || format.voices || format.egg_visits) && c.rules_id != contracts::portal_rules)
        return std::unexpected("creature targets and voices require v15");
    if (format.client_loading && c.rules_id != contracts::portal_rules) return std::unexpected("loading players require v15");
    if (format.darkness && c.rules_id != contracts::portal_rules) return std::unexpected("a kept darkness requires v15");
    if (format.raider_pauses && c.rules_id != contracts::portal_rules) return std::unexpected("raider pauses require v15");
    if (format.portal_kinds && c.rules_id != contracts::portal_rules) return std::unexpected("portal contacts require v15");
    if ((format.scheduled_functions || format.command_tags) && c.rules_id != contracts::portal_rules)
        return std::unexpected("scheduled functions and command tags require v15");
    if (format.trader_timer && c.rules_id != contracts::portal_rules)
        return std::unexpected("wandering trader schedule requires v15");
    if (format.pale_hearts && c.rules_id != contracts::portal_rules) return std::unexpected("hearts require v15");
    if (format.rider_lists && c.rules_id != contracts::portal_rules) return std::unexpected("rider lists require v15");
    if (format.entity_extras && c.rules_id != contracts::portal_rules) return std::unexpected("entity extras require v15");
    if ((format.bee_hives || format.hive_residents) && c.rules_id != contracts::portal_rules) return std::unexpected("hives require v15");
    if (format.excavations && c.rules_id != contracts::portal_rules)
        return std::unexpected("excavations require v15");
    if (format.leashes && c.rules_id != contracts::portal_rules)
        return std::unexpected("leashes require v15");
    if (format.undead_archive && c.rules_id != contracts::portal_rules)
        return std::unexpected("undead archive requires v15");
    if (format.visual_bolt && (!format.lightning || c.rules_id != contracts::portal_rules))
        return std::unexpected("visual bolt requires lightning and v15");
    if (format.golem_throws && c.rules_id != contracts::portal_rules)
        return std::unexpected("snow golem throws require v15");
    if (format.guided && c.rules_id != contracts::portal_rules)
        return std::unexpected("guided projectiles require v15");
    if (format.llama_spit && c.rules_id != contracts::portal_rules)
        return std::unexpected("llama spit requires v15");
    if (format.wind_charges && c.rules_id != contracts::portal_rules)
        return std::unexpected("wind charges require v15");
    if (format.fireballs && c.rules_id != contracts::portal_rules)
        return std::unexpected("fireballs require v15");
    if (format.dragons && c.rules_id != contracts::portal_rules)
        return std::unexpected("Dragons require v15");
    if (format.end_crystals && c.rules_id != contracts::portal_rules)
        return std::unexpected("End crystals require v15");
    if (format.lightning && c.rules_id != contracts::portal_rules)
        return std::unexpected("lightning requires v15");
    if (format.launch_data && c.rules_id != contracts::portal_rules)
        return std::unexpected("projectile launch data requires v15");
    if (format.mob_arrows && c.rules_id != contracts::portal_rules)
        return std::unexpected("mob arrows require v15");
    if (format.ownerless_throws && c.rules_id != contracts::portal_rules)
        return std::unexpected("ownerless throws require v15");
    if (format.projectile_tags && c.rules_id != contracts::portal_rules)
        return std::unexpected("projectile tags require v15");
    if (format.tridents && c.rules_id != contracts::portal_rules)
        return std::unexpected("tridents require v15");
    if (format.arrow_origins && c.rules_id != contracts::portal_rules)
        return std::unexpected("arrow origins require v15");
    if (format.drowned && c.rules_id != contracts::portal_rules)
        return std::unexpected("drowned require v15");
    if (format.rockets && c.rules_id != contracts::portal_rules)
        return std::unexpected("fireworks require v15");
    if (format.crossbows && c.rules_id != contracts::portal_rules)
        return std::unexpected("crossbows require v15");
    if (format.zombies && c.rules_id != contracts::portal_rules)
        return std::unexpected("zombies require v15");
    if (format.creature_contact && c.rules_id != contracts::portal_rules)
        return std::unexpected("creature contact requires v15");
    if (format.creature_frost && c.rules_id != contracts::portal_rules)
        return std::unexpected("creature frost requires v15");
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
    if (format.end_fight && c.rules_id != contracts::portal_rules)
        return std::unexpected("End fight requires v15");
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
    BodyReader b{format, Reader(*body), {}};
    if (!decode_body(b, c)) return std::unexpected("checkpoint body: " + b.error);
    if (!valid_player_extras(c)) return std::unexpected("invalid section order or equipment");
    c.state.spawn_monsters = format.spawn_monsters;
    c.state.spawn_water_ambient = format.spawn_water_ambient;
    if (complete)
        if (auto ok = complete_snapshot(c, format, unsupported); !ok) return std::unexpected(ok.error());
    if (!gameplay::valid_avatars(c.state, format.base == detail::player_format, format.avatar_travel || format.player_motion,
                                 format.adventure, format.locator) || (format.player_motion && !valid_player_motion(c)))
        return std::unexpected("invalid checkpoint players");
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
                        format.food_follow || format.player_spawn || format.sheared || format.grazing || format.player_sleep || format.landing || format.wild || format.spawners || format.adventure || format.end_fight || format.default_mode || format.player_arrows || format.arrow_injuries || format.arrow_fire || format.arrow_ammo || format.fixed_wounds || format.animal_effects || format.item_owners || format.animal_fractions || format.wool_colors || format.snowballs || format.snow_contact || format.eggs || format.chicken_data || format.animal_levels || format.bottles || format.pearls || format.saved_pearls || format.endermites || format.farm_variants || format.splashes || format.splash_effects || format.inhabited_time || format.player_credit || format.creature_fire || format.restored_hurt || format.animal_attacker || format.animal_profile || format.animal_traits || format.animal_names || format.endermite_traits || format.creature_air || format.fluid_targets || format.creature_frost || format.creature_contact || format.zombies || format.crossbows || format.rockets || format.drowned || format.arrow_origins || format.tridents || format.player_motion || format.spawn_water_ambient || format.spawn_monsters || format.projectile_tags || format.ownerless_throws || format.mob_arrows || format.skeletons || format.launch_data || format.lightning || format.piglins || format.fish || format.creepers || format.clouds || format.fishing || format.undead_effects || format.undead_traits || format.mob_spawners || format.extra_equipment || format.section_order || format.spiders || format.item_throwers || format.jukeboxes || format.ground_roams || format.deferred_loot || format.silverfish || format.iron_golems || format.slimes || format.boat_hulls || format.merchants || format.root_boats || format.boat_rides || format.cart_devices || format.lingering_bottles || format.world_spawn || format.lingering_clouds || format.forced_modes || format.small_loot || format.wide_outputs || format.command_carts || format.fangs || format.patrol_timer || format.invasions || format.hero_prices || format.guided || format.golem_throws || format.insomnia_timer || format.shoulder_birds || format.bee_hives || format.trader_timer || format.scheduled_functions || format.difficulty_lock || format.host_rules || format.editors || format.section_places || format.tnt_lighters || format.creature_targets || format.rider_lists || format.entity_extras || format.hive_residents || format.creature_attributes || format.player_attributes || format.open_doors || format.egg_visits || format.farm_leisure || format.voices || format.raider_pauses || format.client_loading || format.darkness || format.sieges || format.portal_kinds || format.spawner_plans || format.world_border || format.command_tags || format.wall_objects || format.exhibitions || format.pale_hearts || format.seeker_eyes || format.cart_loot || format.cart_pitch || format.rail_seats || format.map_pins || format.locator || format.walk_effects || format.ominous_items || format.mob_splashes || format.wind_charges || format.llama_spit || format.visual_bolt || format.undead_archive || format.leashes || format.excavations || format.equipment || format.breezes || format.infected || format.villagers || format.cats || format.witches || format.ghasts || format.blazes || format.fireballs || format.transit || format.dragons || format.end_crystals || format.wardens || format.endermen || format.husks_and_wither_skeletons || format.vaults || format.trials || format.conduits || format.programs || format.gateways || format.catalysts || format.minecarts || format.shriekers || format.sensors || format.signs || format.campfires || format.decorated_pots || format.knowledge || format.player_profile || format.statistics || format.structures)) *unsupported = false;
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
