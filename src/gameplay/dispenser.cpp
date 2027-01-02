// SPDX-License-Identifier: AGPL-3.0-only
#include "splash.hpp"
#include "mob_blocks.hpp"
#include "mount.hpp"
#include "leash.hpp"
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/gameplay/bonus_chest.hpp>
// Dispensers and droppers, as both official servers run them (checked
// against their traces; minecraft.wiki "Dispenser", "Dropper").
//
// A neighbor update that finds power at the block or at the block above it
// (which it does not otherwise watch) schedules a tick 4 ticks later and sets
// it triggered, without neighbor updates; one that finds no power clears
// triggered. Placing one next to power does nothing until an update comes.
// The tick picks a slot at random among the slots holding something (each
// next one replaces the pick when an int draw below the count of slots seen
// so far is 0) and dispenses one item from it; an empty one only clicks.
//
// A dropper puts the item into a container in front, at the first slot
// that takes it, or keeps it when none does; otherwise it ejects it, as a
// dispenser ejects items without a use of their own: from 0.7 out of the
// center toward the front, 0.15625 lower (0.125 facing up or down), after
// the two draws every new item makes, at a speed of 0.2 to 0.3 along the
// facing and 0.2 up, each axis spread by the difference of two draws times
// 0.103365. A dispenser primes TNT at the cell in front (unless tntExplodes
// is off: then it keeps it), empties a water bucket into the cell in front
// and fills a bucket from it, and sets a minecart on a rail in front or
// below the cell in front. The legacy player handler tries ordinary
// armor and elytra against a standing player. Current rules additionally
// check the actual pose, empty hands, heads and equippable components.
// Ordinary ejection and equipment placement use level events 1000 and
// 2000 (smoke with the facing index).
// Under v15, a dropper ejecting into the world also sends that pair.
// Dispenser projectiles use sound 1002, 1004 for rockets and 1018 for fire charges.
#include "internal.hpp"
#include "cart_motion.hpp"
#include "boat.hpp"
#include <circuit/gameplay/jukebox.hpp>
#include "egg_dispenser.hpp"
#include "stand.hpp"
#include "fish_bucket.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include "entity_bearing.hpp"
#include "ownerless_projectile.hpp"
#include "wind_charge.hpp"
#include "block_tools.hpp"
#include "player_spawn.hpp"
#include "player_section.hpp"
#include "vessel_use.hpp"
#include <circuit/contracts/dispenser_action.hpp>
#include "firework.hpp"
#include "item_wear.hpp"
#include "shearing.hpp"
#include "sensor.hpp"
#include <algorithm>
#include <circuit/gameplay/equip_use.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/throwable.hpp>
#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay::detail {
namespace {
using contracts::pack_stack;
using contracts::Vec3;
constexpr std::uint32_t dispense_delay = 4;
// Spread of an ejected item's velocity: 0.0172275 per unit of speed, at speed 6.
constexpr double eject_spread = 0.0172275 * 6;

// Current rules handle projectiles, supported buckets, spawn eggs and
// shulker boxes before the legacy keep/eject decision. Unimplemented
// special uses such as other mob buckets retain the item.
enum class Use : std::uint8_t { eject, keep, tnt, water, lava, bucket, minecart, boat, bottle, honeycomb, glowstone, potion, bone_meal, flint, shears, equip };

Use classify(std::string_view name) {
    static constexpr std::array<std::string_view, 29> kept{
        "carved_pumpkin", "brush", "wither_skeleton_skull", "arrow", "spectral_arrow",
        "tipped_arrow", "snowball", "egg", "blue_egg", "brown_egg", "experience_bottle", "splash_potion", "lingering_potion",
        "fire_charge", "firework_rocket", "wind_charge", "armor_stand", "powder_snow_bucket", "cod_bucket",
        "salmon_bucket", "pufferfish_bucket", "tropical_fish_bucket", "axolotl_bucket", "tadpole_bucket", "chest_minecart",
        "furnace_minecart", "tnt_minecart", "hopper_minecart", "command_block_minecart"};
    if (name == "tnt") return Use::tnt;
    if (name == "bone_meal") return Use::bone_meal;
    if (name == "flint_and_steel") return Use::flint;
    if (name == "shears") return Use::shears;
    if (name == "water_bucket") return Use::water;
    if (name == "lava_bucket") return Use::lava;
    if (name == "bucket") return Use::bucket;
    if (name == "minecart") return Use::minecart;
    if (name == "glass_bottle") return Use::bottle;
    if (name == "honeycomb") return Use::honeycomb;
    if (name == "glowstone") return Use::glowstone;
    if (name == "potion") return Use::potion;
    if (name.ends_with("_boat") || name.ends_with("_raft")) return Use::boat;
    if (name.ends_with("_spawn_egg") || name.ends_with("shulker_box")) return Use::keep;
    for (const auto k : kept)
        if (name == k) return Use::keep;
    if (const auto id = items::by_name("minecraft:" + std::string(name)))
        if (const auto* worn = equipment::wearable(*id); worn && worn->swappable) return Use::equip;
    return Use::eject;
}

// A piece of armor put on the first player by key but spectators whose box
// meets the cell in front with the slot it goes in empty. The dispenser's
// tick holds the level's random, so it may change player inventories.
bool legacy_armor(RuleContext& ctx, BlockPos front, const ItemStack& stack) {
    const auto* worn = equipment::wearable(stack.item);
    if (!worn) return false;
    const auto slot = equipment::inventory_slot(worn->slot, 0);
    for (const auto& p : ctx.presences()) {
        if (p.spectator) continue;
        const bool meets = p.position.x + 0.3 > front.x && p.position.x - 0.3 < front.x + 1.0 && p.position.y + 1.8 > front.y
                        && p.position.y < front.y + 1.0 && p.position.z + 0.3 > front.z && p.position.z - 0.3 < front.z + 1.0;
        if (!meets) continue;
        if (const auto* inv = ctx.peek_player(p.player); inv && !inv->slots[slot].empty()) continue;
        auto& inv = ctx.player(p.player);
        auto one = stack;
        one.count = 1;
        inv.slots[slot] = one;
        record_slot(ctx, inv, slot);
        return true;
    }
    return false;
}

// Entity registry ids in the two pinned content tables. Match the raw
// holder list or the pre-resolved data pack tag before choosing a wearer.
bool allowed_wearer(const contracts::EquipEntitySet& set, EntityKind kind, int protocol, const GameData* data) {
    std::int32_t id{};
    switch (kind) {
    case EntityKind::bogged: id = 16; break;
    case EntityKind::camel: id = 19; break;
    case EntityKind::donkey: id = 34; break;
    case EntityKind::mule: id = protocol == 769 ? 83 : 84; break;
    case EntityKind::skeleton_horse: id = protocol == 769 ? 109 : 111; break;
    case EntityKind::zombie_horse: id = protocol == 769 ? 144 : 146; break;
    case EntityKind::llama: id = protocol == 769 ? 75 : 76; break;
    case EntityKind::trader_llama: id = protocol == 769 ? 127 : 129; break;
    case EntityKind::happy_ghast: if (protocol == 772) id = 56; break;
    case EntityKind::horse: id = protocol == 769 ? 63 : 64; break;
    case EntityKind::strider: id = protocol == 769 ? 122 : 124; break;
    case EntityKind::pig: id = protocol == 769 ? 94 : 95; break;
    case EntityKind::drowned: id = 36; break;
    case EntityKind::skeleton: id = protocol == 769 ? 108 : 110; break;
    case EntityKind::stray: id = protocol == 769 ? 121 : 123; break;
    case EntityKind::zombie: id = protocol == 769 ? 143 : 145; break;
    case EntityKind::zombified_piglin: id = protocol == 769 ? 146 : 148; break;
    default: return false;
    }
    if (const auto allowed = set.allows(id)) return *allowed;
    if (!data || set.tag.empty()) return false;
    const auto it = data->equipment_entity_tags.find(set.tag);
    return it != data->equipment_entity_tags.end() && std::ranges::binary_search(it->second, id);
}

enum class Fit { eject, equipped, unsupported };

Fit equip_dispensed(RuleContext& ctx, BlockPos pos, BlockPos front, const ItemStack& stack) {
    const auto protocol = ctx.bundle().protocol;
    const auto allowed = equipment::on_dispense(stack, protocol, ctx.data());
    const auto custom = contracts::equippable(stack.components);
    const bool legacy = protocol == 769 && stack.item == items::saddle;
    const bool ordinary = !contracts::has_equippable(stack.components) &&
                          !contracts::removes_equippable(stack.components);
    const bool saddle = legacy || (ordinary && stack.item == items::saddle);
    const bool chest = ordinary && stack.item == items::chest;
    const bool armor = ordinary && (horse_armor(stack.item) > 0 || mounts::carpet(stack.item) ||
                                     (protocol == 772 && mounts::harness(stack.item)));
    if (!chest && !saddle && !armor && !allowed &&
        (!custom || !custom->dispensable || stack.components.protocol() != protocol)) return Fit::eject;
    const auto target = saddle ? contracts::EquipSlot::saddle : (chest || armor) ? contracts::EquipSlot::body :
                        allowed ? *allowed : custom->slot;
    const auto area = physics::Aabb{0, 0, 0, 1, 1, 1}.move(front.x, front.y, front.z);
    const auto personal = equipment::personal_slot(target);
    if (!personal && protocol == 769 && !saddle && !armor && !chest) return Fit::eject;
    const auto slot_of = [&](const Presence& p) -> std::uint8_t {
        return personal ? equipment::inventory_slot(*personal, p.held) :
            contracts::extra_equipment_first + (target == contracts::EquipSlot::saddle);
    };
    const auto piece = [](auto& inv, std::uint8_t slot) -> auto& {
        return slot >= contracts::extra_equipment_first
            ? inv.extra_equipment[slot - contracts::extra_equipment_first] : inv.slots[slot];
    };
    const auto priority = [](const auto& p) {
        return std::pair{player_section(p.position), arrival_order(p)};
    };
    const auto players = ctx.presences();
    const Presence* wearer{};
    if (allowed && !legacy) for (const auto& p : players) {
        if (p.spectator) continue;
        // Section queries use the original single-precision dimensions.
        const auto shape = player::body({}, ctx.player_pose(p.player));
        if (!physics::box_at(p.position, .6f, static_cast<float>(shape.max_y)).intersects(area)) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->living.health <= 0 ||
            !piece(*inv, slot_of(p)).empty()) continue;
        if (!wearer || priority(p) < priority(*wearer)) wearer = &p;
    }
    // The same section ordering applies across the two kinds of wearer.
    // Item collection after an ordinary ejection is a separate mob action.
    const Entity* mob{};
    for (const auto id : entities_intersecting(ctx, area)) {
        const auto* e = ctx.peek_entity(id);
        if (!e) continue;
        if (!personal && mounts::rideable(e->kind)) {
            if (e->kind == EntityKind::happy_ghast && protocol != 772) continue;
            const unsigned part = target == contracts::EquipSlot::body;
            if (!mounts::adult(*e) ||
                (chest ? (!pack_kind(e->kind) || mounts::columns(*e)) :
                          (!mounts::fits(e->kind, part, stack) || !mounts::equipped(*e, part).empty())) ||
                (equine(e->kind) && !std::get<contracts::MountData>(e->mob().equipped().profile.data).tame) ||
                (!legacy && custom && !allowed_wearer(custom->allowed_entities, e->kind, protocol, ctx.data())))
                continue;
            if (wearer && priority(*wearer) < priority(*e)) continue;
            if (!mob || priority(*e) < priority(*mob)) mob = e;
            continue;
        }
        if (!e->undead_family() || saddle || armor || chest) continue;
        const auto& z = e->undead();
        if (!z.can_pick_up_loot || z.health <= 0 || z.death_time ||
            (personal && !z.loadout.get().equipment[static_cast<unsigned>(*personal)].empty()) ||
            (custom && !allowed_wearer(custom->allowed_entities, e->kind, protocol, ctx.data())))
            continue;
        if (wearer && priority(*wearer) < priority(*e)) continue;
        if (!mob || priority(*e) < priority(*mob)) mob = e;
    }
    auto one = stack;
    one.count = 1;
    if (mob && mounts::rideable(mob->kind)) {
        const unsigned part = target == contracts::EquipSlot::body;
        auto& live = *ctx.entity(mob->id);
        if (chest) return mounts::chest(ctx, live, false) ? Fit::equipped : Fit::eject;
        mounts::equip(ctx, live, part, one);
        if (mounts::mount(live.kind) && live.tick_count <= 20 && (part || protocol == 772))
            mounts::sound(ctx, live, llama_kind(live.kind) ? TraceKind::llama_dress :
                          part ? TraceKind::horse_dress : live.kind == EntityKind::camel ?
                          TraceKind::camel_saddle : TraceKind::horse_saddle);
        return Fit::equipped;
    }
    if (mob) {
        // The undead loadout has six slots. A supported owner of a body
        // or saddle needs a larger record before we can consume the item.
        if (!personal) return Fit::unsupported;
        const auto id = mob->id;
        const auto index = static_cast<unsigned>(*personal);
        auto profile = mob->undead().loadout.get();
        profile.equipment[index] = one;
        profile.drop_chances[index] = 2.f;
        auto& entity = *ctx.entity(id);
        auto& worn = entity.undead();
        if (!worn.loadout.set(std::move(profile))) throw std::logic_error("invalid dispensed mob equipment");
        worn.persistent = true;
        if (!worn.silent) {
            ctx.record(TraceKind::dispensed_equipment, pos, id.value, 0, contracts::mob_equipment_flag | index);
            ctx.attach_equipment({entity.position, std::move(one)});
        }
        return Fit::equipped;
    }
    if (!wearer) return Fit::eject;
    auto& inv = ctx.player(wearer->player);
    const auto slot = slot_of(*wearer);
    piece(inv, slot) = one;
    record_slot(ctx, inv, slot);
    ctx.record(TraceKind::dispensed_equipment, pos, inv.player.hi, inv.player.lo, slot);
    ctx.attach_equipment({wearer->position, std::move(one)});
    return Fit::equipped;
}

// The dispenser's sound and smoke.
void dispensed(RuleContext& ctx, BlockPos pos, Direction facing, int sound = 1000) {
    ctx.record(TraceKind::level_event, pos, sound, 0);
    ctx.record(TraceKind::level_event, pos, 2000, static_cast<std::uint64_t>(facing));
}

Use use_of(std::uint16_t item) {
    static const std::vector<Use> table = [] {
        std::vector<Use> out(static_cast<std::size_t>(items::max_id) + 1, Use::eject);
        for (std::uint16_t id = 1; id <= items::max_id; ++id) {
            auto name = items::info(id)->name;
            if (name.starts_with("minecraft:")) name.remove_prefix(10);
            out[id] = classify(name);
        }
        return out;
    }();
    return item < table.size() ? table[item] : Use::eject;
}

std::string_view registry_name(BlockState s) {
    if (!s.is(BlockType::other)) return {};
    const auto block = registry::block_of(s.registry_state());
    return block ? std::string_view(registry::block(*block).name) : std::string_view{};
}

std::string registry_property(BlockState s, std::string_view key) {
    if (!s.is(BlockType::other)) return {};
    for (auto& [k, v] : registry::properties(s.registry_state()))
        if (k == key) return std::move(v);
    return {};
}

bool loaded_in_world(RuleContext& ctx, BlockPos pos) { return ctx.world().contains_y(pos.y) && !ctx.block(pos).is_unloaded(); }

bool waxable(BlockState s) {
    std::string_view name;
    if (s.is(BlockType::door) || s.is(BlockType::trapdoor)) name = door_kind_name(s.variant());
    else name = registry_name(s);
    return name.find("copper") != std::string_view::npos && !name.starts_with("waxed_") && name.find("ore") == std::string_view::npos
        && name != "raw_copper_block";
}

// Whether the cell in front is one a conditional use acts on.
bool has_target(RuleContext& ctx, Use use, BlockPos front, const ItemStack& stack) {
    if (!loaded_in_world(ctx, front)) return false;
    const auto s = ctx.block(front);
    switch (use) {
    case Use::boat:
        return holds_water_fluid(s) || (s.is_air() && holds_water_fluid(ctx.block(front.relative(Direction::down))));
    case Use::bottle: {
        const auto name = registry_name(s);
        return holds_water_fluid(s) || ((name == "beehive" || name == "bee_nest") && registry_property(s, "honey_level") == "5");
    }
    case Use::honeycomb: return waxable(s);
    case Use::glowstone: return registry_name(s) == "respawn_anchor";
    case Use::potion: {
        const auto name = registry_name(s);
        return !stack.components.empty() && (name == "dirt" || name == "coarse_dirt" || name == "rooted_dirt");
    }
    default: return false;
    }
}

Vec3 center(BlockPos p) { return {p.x + 0.5, p.y + 0.5, p.z + 0.5}; }

// Check before drawing motion or spending an item. A transfer to an
// inventory or an existing wearer needs no new entity.
bool can_dispense_entity(RuleContext& ctx) {
    return ctx.bundle().rules->id != contracts::portal_rules || (ctx.final_ids() && ctx.can_spawn_linked(1));
}

// Ejects one item of `stack` through the front, or the whole stack.
void eject(RuleContext& ctx, BlockPos pos, Direction facing, ItemStack stack, bool whole = false) {
    if (!whole) stack.count = 1;
    const auto o = contracts::offset(facing);
    const auto c = center(pos);
    const Vec3 at{c.x + 0.7 * o.dx, c.y + 0.7 * o.dy, c.z + 0.7 * o.dz};
    const double y = at.y - (o.dy != 0 ? 0.125 : 0.15625);
    (void)ctx.random_double(); // the new item's own velocity, replaced below
    (void)ctx.random_double();
    const double speed = ctx.random_double() * 0.1 + 0.2;
    const auto triangle = [&](double mode) {
        const double a = ctx.random_double();
        const double b = ctx.random_double();
        return mode + eject_spread * (a - b);
    };
    const double vx = triangle(o.dx * speed);
    const double vy = triangle(0.2);
    const double vz = triangle(o.dz * speed);
    spawn_dropped(ctx, contracts::block_of(at), {at.x, y, at.z}, {vx, vy, vz}, stack, 0);
}

void set_slot(RuleContext& ctx, BlockPos pos, std::size_t slot, ItemStack next) {
    auto* be = ctx.block_entity(pos);
    if (!be || slot >= be->slots.size() || be->slots[slot] == next) return;
    if (next.count == 0) next = {};
    const auto before = be->slots[slot];
    be->slots[slot] = next;
    ctx.record(TraceKind::inventory_changed, pos, slot, pack_stack(before), pack_stack(next));
    container_changed(ctx, pos);
}

ItemStack less_one(ItemStack s) {
    s.count = static_cast<std::uint8_t>(s.count - 1);
    return s.count == 0 ? ItemStack{} : s;
}

bool has_room(RuleContext& ctx, BlockPos pos, const ItemStack& remainder) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be) return false;
    const auto limit = std::min(contracts::max_stack_size, items::max_stack(remainder));
    return std::ranges::any_of(be->slots, [&](const ItemStack& s) {
        return s.empty() || (s.same_kind(remainder) && s.count < limit);
    });
}

// A use that leaves `remainder` (an empty bucket, a bucket of water) in
// place of the item it used: in its slot when that was the last item, else
// in the first slot that takes it, else ejected.
void use_with_remainder(RuleContext& ctx, BlockPos pos, Direction facing, std::size_t slot, const ItemStack& used, ItemStack remainder) {
    if (used.count <= 1) {
        set_slot(ctx, pos, slot, remainder);
        return;
    }
    set_slot(ctx, pos, slot, less_one(used));
    const auto* be = ctx.peek_block_entity(pos);
    if (!be) return;
    const auto limit = std::min(contracts::max_stack_size, items::max_stack(remainder));
    for (std::size_t i = 0; i < be->slots.size(); ++i) {
        const auto& s = be->slots[i];
        if (s.empty() || (s.same_kind(remainder) && s.count < limit)) {
            auto next = remainder;
            next.count = static_cast<std::uint8_t>((s.empty() ? 0 : s.count) + 1);
            set_slot(ctx, pos, i, next);
            return;
        }
    }
    eject(ctx, pos, facing, remainder);
    // The ejection has its own event pair before the original operation.
    if (ctx.bundle().rules->id == contracts::portal_rules) dispensed(ctx, pos, facing);
}

// Retain the item whenever the outlet or the required return cannot be
// represented. Ordinary failures instead eject one intact item.
void dispense_container(RuleContext& ctx, BlockPos pos, Direction facing, std::size_t slot,
                        const ItemStack& stack, Use use) {
    using enum contracts::DispenserAction;
    const auto front = pos.relative(facing);
    if (!contracts::within_border(front) || !loaded_in_world(ctx, front)) return;
    const auto target = ctx.block(front);
    const auto can_eject = [&] { return ctx.final_ids() && ctx.can_spawn_linked(1); };
    const auto accepts = [&](const ItemStack& back) {
        return stack.count == 1 || has_room(ctx, pos, back) || can_eject();
    };
    const auto cue = [&](BlockPos origin, contracts::DispenserAction action) {
        ctx.record(TraceKind::dispenser_action, origin, std::to_underlying(action));
    };
    const auto fallback = [&] {
        if (!can_eject()) return;
        eject(ctx, pos, facing, stack);
        set_slot(ctx, pos, slot, less_one(stack));
        dispensed(ctx, pos, facing, use == Use::bottle ? 1001 : 1000);
        if (use == Use::potion || use == Use::water || use == Use::lava || stack.item == items::powder_snow_bucket)
            dispensed(ctx, pos, facing);
    };
    const auto exchange = [&](const ItemStack& back) {
        use_with_remainder(ctx, pos, facing, slot, stack, back);
        dispensed(ctx, pos, facing);
    };
    if (use == Use::bottle) {
        if (full_hive(target)) {
            const ItemStack honey{items::honey_bottle, 1};
            if (!accepts(honey)) return;
            harvest_hive(ctx, front, false);
            return exchange(honey);
        }
        if (!holds_water_fluid(target)) return fallback();
        const auto water = water_bottle(ctx);
        if (!water || !accepts(*water)) return;
        return exchange(*water);
    }
    if (use == Use::potion) {
        const auto change = bottled_mud(ctx, stack, target);
        if (!change) return fallback();
        if (!accepts(change->output)) return;
        cue(pos, mud);
        set_block(ctx, front, change->state);
        return exchange(change->output);
    }
    if (use == Use::honeycomb) {
        const auto waxed = copper_tool(ctx.bundle(), target, true);
        if (!waxed) return fallback();
        set_block(ctx, front, waxed->state);
        ctx.record(TraceKind::level_event, front, 3003, 0);
        set_slot(ctx, pos, slot, less_one(stack));
        return dispensed(ctx, pos, facing);
    }
    if (use == Use::glowstone) {
        if (registry_name(target) != "respawn_anchor") return fallback();
        const auto charged = charged_anchor(target);
        if (!charged) return dispensed(ctx, pos, facing, 1001);
        set_block(ctx, front, *charged);
        cue(front, charge_anchor);
        set_slot(ctx, pos, slot, less_one(stack));
        return dispensed(ctx, pos, facing);
    }
    if (use == Use::bucket) {
        const auto filled = filled_bucket(target);
        if (!filled) return fallback();
        const ItemStack back{*filled, 1};
        if (!accepts(back)) return;
        if (*filled == items::powder_snow_bucket)
            ctx.record(TraceKind::level_event, front, 2001, target.raw());
        (void)take_fluid(ctx, front);
        vibration::block(ctx, vibration::Event::fluid_pickup, front);
        return exchange(back);
    }
    const ItemStack empty{items::bucket, 1};
    if (stack.item == items::powder_snow_bucket) {
        if (!target.is_air()) return fallback();
        const auto id = registry::find_block(ctx.bundle().schema.content_release, "powder_snow");
        if (!id || !accepts(empty)) return;
        set_block(ctx, front, BlockState::registered(registry::block(*id).default_state));
        cue(front, place_snow);
        return exchange(empty);
    }
    const bool lava = use == Use::lava;
    if (!accepts_bucket(target, lava)) return fallback();
    const bool hot = !lava && ctx.dimension() == contracts::DimensionId::the_nether;
    if (fish_bucket_kind(stack.item)) {
        auto release = prepare_release(ctx, stack, front);
        if (!release || !ctx.final_ids()) return;
        const bool overflow = stack.count > 1 && !has_room(ctx, pos, empty);
        const bool broken = !hot && breaks_for_water(target) && !is_fire(target) && !is_soul_fire(target);
        // Direct drops can precede the fish. A mature wheat crop can
        // produce both wheat and seeds, even without loot table data.
        const unsigned drops = broken ? (target.is(BlockType::wheat) ? 2u : 1u) : 0u;
        if (!ctx.can_spawn_linked(1u + overflow + drops)) return;
        if (hot) cue(front, evaporate);
        else {
            if (broken) ctx.record(TraceKind::level_event, front, 2001, target.raw());
            if (!pour_fluid(ctx, front, false)) throw std::logic_error("dispenser lost fish outlet");
        }
        // The release record supplies its own bucket cue and fish call.
        // The empty bucket is exchanged after the spawn, even in the Nether.
        release_fish(ctx, std::move(*release), {});
        return exchange(empty);
    }
    if (!accepts(empty)) return;
    if (hot) cue(front, evaporate);
    else {
        if (!pour_fluid(ctx, front, lava)) return;
        cue(front, lava ? pour_lava : pour_water);
        vibration::block(ctx, vibration::Event::fluid_place, front);
    }
    exchange(empty);
}

void set_boat(RuleContext& ctx, BlockPos pos, Direction facing, std::size_t slot, const ItemStack& stack) {
    const auto front = pos.relative(facing);
    if (!contracts::within_border(front) || !loaded_in_world(ctx, front)) return;
    const auto water = [](BlockState state) { return state.is(BlockType::water) || holds_water_fluid(state); };
    const auto at = ctx.block(front);
    const bool wet = water(at);
    if (!wet && (!at.is_air() || !water(ctx.block(front.relative(Direction::down))))) {
        // Both versions run the default ejection and then the outer
        // boat dispenser effects, including the second click and smoke.
        if (!ctx.can_spawn_linked(1)) return;
        eject(ctx, pos, facing, stack);
    } else {
        const auto step = contracts::offset(facing);
        const auto c = center(pos);
        Entity boat{EntityKind::boat};
        boat.position = {c.x + step.dx * 1.25, c.y + step.dy * 1.125 + (wet ? 1 : 0), c.z + step.dz * 1.25};
        if (!contracts::within_border(boat.position) || !entity_level(ctx, boat.position.y) ||
            !loaded_in_world(ctx, contracts::block_of(boat.position)) || !ctx.can_spawn_linked(1) ||
            !boats::from_item(boat, stack, ctx.bundle().protocol)) return;
        boat.boat().yaw = facing == Direction::north ? 180.f : facing == Direction::south ? 0.f :
                          facing == Direction::west ? 90.f : 270.f;
        record_spawn(ctx, ctx.spawn_entity(boat), boat);
    }
    set_slot(ctx, pos, slot, less_one(stack));
    dispensed(ctx, pos, facing);
}

void set_minecart(RuleContext& ctx, BlockPos pos, Direction facing, std::size_t slot, const ItemStack& stack) {
    if (!can_dispense_entity(ctx)) return;
    const auto front = pos.relative(facing);
    const auto there = ctx.block(front);
    const auto ascending = [](BlockState rail) { return rail.level() >= 2 && rail.level() <= 5; };
    double offset = 0.0;
    if (there.is(BlockType::rail)) {
        offset = ascending(there) ? 0.6 : 0.1;
    } else if (there.is_air() && ctx.block(front.relative(Direction::down)).is(BlockType::rail)) {
        offset = facing != Direction::down && ascending(ctx.block(front.relative(Direction::down))) ? -0.4 : -0.9;
    } else {
        eject(ctx, pos, facing, stack);
        set_slot(ctx, pos, slot, less_one(stack));
        return;
    }
    const auto o = contracts::offset(facing);
    const auto c = center(pos);
    Entity e{EntityKind::minecart};
    const bool live = ctx.bundle().rules->id == contracts::portal_rules;
    if (live && !cart::from_item(e, stack, ctx.bundle().protocol)) return;
    e.position = {c.x + o.dx * 1.125, std::floor(c.y) + o.dy + offset, c.z + o.dz * 1.125};
    if (cart::improved(ctx)) cart::align(ctx, e);
    record_spawn(ctx, ctx.spawn_entity(e), e);
    set_slot(ctx, pos, slot, less_one(stack));
    if (live) dispensed(ctx, pos, facing);
}

std::optional<EntityKind> projectile_kind(std::uint16_t item, int protocol) {
    if (item == items::wind_charge) return EntityKind::wind_charge;
    if (item == items::fire_charge) return EntityKind::small_fireball;
    if (item == items::arrow || item == items::spectral_arrow || item == items::tipped_arrow)
        return EntityKind::arrow;
    if (item == items::snowball) return EntityKind::snowball;
    if (throwable_egg(item, protocol)) return EntityKind::egg;
    if (item == items::experience_bottle) return EntityKind::experience_bottle;
    if (item == items::splash_potion || item == items::lingering_potion) return EntityKind::splash;
    return {};
}

bool dispense_projectile(RuleContext& ctx, BlockPos pos, Direction facing, EntityKind kind, ItemStack single) {
    if (single.damage || (!single.components.empty() && single.components.protocol() != ctx.bundle().protocol))
        return false;
    single.count = 1;
    if (kind == EntityKind::arrow && (single.item == items::tipped_arrow || !single.components.empty())) {
        const auto* data = ctx.data();
        if (!data || !data->arrow_effects_of || !data->arrow_effects_of(single)) return false;
    } else if (kind == EntityKind::splash) {
        if (!potion_dose(ctx.data(), single, single.item == items::lingering_potion)) return false;
    }
    const auto axis = contracts::offset(facing);
    const auto c = center(pos);
    const bool wind = kind == EntityKind::wind_charge;
    const bool charge = wind || kind == EntityKind::small_fireball;
    const Vec3 at = charge ? center(pos.relative(facing)) :
        Vec3{c.x + .7 * axis.dx, c.y + (.7 * axis.dy + .1), c.z + .7 * axis.dz};
    if (!contracts::within_border(at) || !entity_level(ctx, at.y) ||
        !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(at))) ||
        !ctx.final_ids() || !ctx.can_spawn_linked(1)) return false;

    // A solid outlet still launches. The entity turn resolves the impact.
    // The charge starts at the center of the adjacent cell. Its
    // triangular spread is a fit to the observed launch envelope.
    const bool bottle = kind == EntityKind::experience_bottle || kind == EntityKind::splash;
    const float speed = charge ? 1.f : bottle ? 1.375f : 1.1f;
    const double spread = charge ? .11485 : .0172275 * (bottle ? 3 : 6);
    // A charge takes its spread from the level's stream, every other shot
    // from its own random.
    const bool live = ctx.bundle().rules->id == contracts::portal_rules;
    LevelRandom random = live ? beside_level(ctx) : LevelRandom(ctx.random_draws([](LevelRandom& stream) { return stream.next_long(); }));
    const auto draw = [&] { return live && charge ? ctx.random_double() : random.next_double(); };
    const auto component = [&](int face) {
        const double first = draw();
        return speed * (face + spread * (first - draw()));
    };
    const Vec3 v{component(axis.dx), component(axis.dy), component(axis.dz)};
    Entity body(kind);
    body.position = at;
    body.velocity = v;
    const auto yaw = arrow_angle(v.z, v.x);
    const auto pitch = arrow_angle(std::hypot(v.x, v.z), v.y);
    if (wind) {
        body = create_wind_charge(kind, at, v, {}, ctx.bundle());
    } else if (charge) {
        auto& shot = body.fireball();
        shot.item = std::move(single);
        shot.yaw = yaw;
        shot.pitch = pitch;
        if (!body.supports_fireball(ctx.bundle())) return false;
    } else if (!ownerless_projectile(body, single, yaw, pitch)) return false;
    if (entity_payload_fault(body)) return false;
    keep_random(body, random);
    if (wind && !body.has_active_kind(ctx.bundle().rules->id)) return false;
    record_spawn(ctx, ctx.spawn_entity(body), body);
    dispensed(ctx, pos, facing, wind ? 1051 : charge ? 1018 : 1002);
    return true;
}

// A dropper's item into the container in front, or out through the front.
void drop_from(RuleContext& ctx, BlockPos pos, Direction facing, std::size_t slot, const ItemStack& stack) {
    const auto front = pos.relative(facing);
    if (is_container(ctx.block(front).type()) ||
        (ctx.bundle().rules->id == contracts::portal_rules && (jukebox_record(ctx.block(front)) || is_decorated_pot(ctx.block(front))))) {
        if (insert_one(ctx, front, stack, contracts::opposite(facing))) set_slot(ctx, pos, slot, less_one(stack));
        return;
    }
    // A composter takes the item through its top or keeps the dropper from
    // dropping it (composter_inputs).
    if (ctx.block(front).is(BlockType::composter)) {
        if (compost_through(ctx, front, contracts::opposite(facing), stack)) set_slot(ctx, pos, slot, less_one(stack));
        return;
    }
    if (const auto accepted = cart::accept(ctx, front, stack)) {
        if (*accepted) set_slot(ctx, pos, slot, less_one(stack));
        return;
    }
    if (!can_dispense_entity(ctx)) return;
    eject(ctx, pos, facing, stack);
    set_slot(ctx, pos, slot, less_one(stack));
    if (ctx.bundle().rules->id == contracts::portal_rules) dispensed(ctx, pos, facing);
}

// A shulker box occupies the whole outlet. Dropped items, falling
// blocks and spectators can share it, but TNT, vehicles and mobs block it.
bool box_obstructed(RuleContext& ctx, BlockPos front) {
    const auto area = physics::Aabb{0, 0, 0, 1, 1, 1}.move(front.x, front.y, front.z);
    for (const auto& p : ctx.presences())
        if (!p.spectator && player::body(p.position, ctx.player_pose(p.player)).intersects(area)) return true;
    for (auto id : entities_intersecting(ctx, area)) {
        const auto* e = ctx.peek_entity(id);
        if (!e) continue;
        if (animal_species(e->kind) || e->fish_family() || e->undead_family() ||
            e->has_ground_body() || e->kind == EntityKind::endermite ||
            e->kind == EntityKind::minecart || e->kind == EntityKind::boat ||
            e->kind == EntityKind::primed_tnt) return true;
    }
    return false;
}

void dispense_box(RuleContext& ctx, BlockPos pos, Direction facing, std::size_t slot,
                  const ItemStack& stack, std::uint8_t color) {
    const auto front = pos.relative(facing);
    if (!contracts::within_border(front) || !loaded_in_world(ctx, front)) return;
    const auto target = ctx.block(front);
    const bool fits = registry_name(target) == "snow" ? single_snow_layer(target) : block_replaceable(target);
    if (!fits || box_obstructed(ctx, front)) return dispensed(ctx, pos, facing, 1001);

    // Any non-air block below the outlet selects an upward lid. Otherwise
    // the lid faces along the dispenser's axis, including downwards.
    const auto below = front.relative(Direction::down);
    const auto support = ctx.world().contains_y(below.y) ? ctx.block(below) : blocks::air();
    if (support.is_unloaded() || !ctx.available_block_entity_order()) return;
    auto state = blocks::shulker_box(support.is_air() ? facing : Direction::up, color);
    std::optional<ContainerContents> contents;
    if (!stack.components.empty()) {
        const auto placed = item_placement(ctx, state, stack.components);
        if (!placed || !placed->is(BlockType::shulker_box)) return;
        state = *placed;
        contents = prepare_container(ctx, stack, state);
        if (!contents) return;
    }
    set_block(ctx, front, state);
    if (contents) fill_container(ctx, front, *contents);
    vibration::block(ctx, vibration::Event::block_place, front);
    ctx.record(TraceKind::dispenser_action, front, std::to_underlying(contracts::DispenserAction::place_shulker));
    set_slot(ctx, pos, slot, less_one(stack));
    dispensed(ctx, pos, facing);
}

void dispense_from(RuleContext& ctx, BlockPos pos, Direction facing, std::size_t slot, const ItemStack& stack) {
    const auto front = pos.relative(facing);
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        if (boats::item(stack.item)) return set_boat(ctx, pos, facing, slot, stack);
        if (cart::item(stack.item)) return set_minecart(ctx, pos, facing, slot, stack);
        if (fish_bucket_kind(stack.item)) return dispense_container(ctx, pos, facing, slot, stack, Use::water);
        if (const auto color = shulker_box_color(stack.item)) return dispense_box(ctx, pos, facing, slot, stack, *color);
        if (spawn_egg_kind(stack.item)) {
            if (dispense_egg(ctx, front, facing, stack)) {
                vibration::block(ctx, vibration::Event::entity_place, pos);
                set_slot(ctx, pos, slot, less_one(stack));
                dispensed(ctx, pos, facing);
            }
            return;
        }
        if (stack.item == items::armor_stand) {
            if (stand::dispense(ctx, front, facing, stack)) {
                set_slot(ctx, pos, slot, less_one(stack));
                dispensed(ctx, pos, facing);
            }
            return;
        }
        if (stack.item == items::firework_rocket) {
            if (dispense_rocket(ctx, pos, facing, stack)) set_slot(ctx, pos, slot, less_one(stack));
            return;
        }
        if (const auto kind = projectile_kind(stack.item, ctx.bundle().protocol)) {
            if (dispense_projectile(ctx, pos, facing, *kind, stack)) set_slot(ctx, pos, slot, less_one(stack));
            return;
        }
    }
    const auto use = use_of(stack.item);
    const bool current = ctx.bundle().rules->id == contracts::portal_rules;
    const bool special_head = stack.item == items::carved_pumpkin || stack.item == items::wither_skeleton_skull;
    // The older saddle handler never equips a player, even with a
    // replacement component. Other special behaviors also take priority.
    if (current && (use == Use::equip || use == Use::eject || special_head)) {
        if (ctx.chunk_generation(contracts::chunk_of(front))) {
            if (special_head && dispense_head(ctx, front, facing, stack.item == items::wither_skeleton_skull)) {
                set_slot(ctx, pos, slot, less_one(stack));
                dispensed(ctx, pos, facing);
                return;
            }
            const auto result = equip_dispensed(ctx, pos, front, stack);
            if (result == Fit::unsupported) return;
            if (result == Fit::equipped) {
                set_slot(ctx, pos, slot, less_one(stack));
                dispensed(ctx, pos, facing);
                return;
            }
        }
        if (special_head) return dispensed(ctx, pos, facing, 1001);
    }
    if (current && (use == Use::bottle || use == Use::honeycomb || use == Use::potion || use == Use::glowstone ||
                    use == Use::water || use == Use::lava || use == Use::bucket || stack.item == items::powder_snow_bucket)) {
        dispense_container(ctx, pos, facing, slot, stack, use);
        return;
    }
    switch (use) {
    case Use::keep: return;
    case Use::tnt:
        if (can_dispense_entity(ctx) && prime_dispensed(ctx, front)) set_slot(ctx, pos, slot, less_one(stack));
        return;
    case Use::water: case Use::lava:
        if (!pour_fluid(ctx, front, use == Use::lava)) break;
        use_with_remainder(ctx, pos, facing, slot, stack, ItemStack{items::bucket, 1});
        return;
    case Use::bucket:
        if (const auto filled = take_fluid(ctx, front)) {
            use_with_remainder(ctx, pos, facing, slot, stack, ItemStack{*filled, 1});
            return;
        }
        break;
    case Use::minecart: set_minecart(ctx, pos, facing, slot, stack); return;
    // Bone meal acts on the block in front, or stays (bonemeal_dispensers).
    case Use::bone_meal:
        if (loaded_in_world(ctx, front) && dispense_bone_meal(ctx, front)) set_slot(ctx, pos, slot, less_one(stack));
        return;
    // Flint and steel sets fire, lights or primes in front (dispenser_flint);
    // Shears prefer a full hive's honeycomb. Otherwise check the front
    // cell for an eligible sheep or bogged. Either use consumes one durability.
    case Use::flint: case Use::shears: {
        if (!loaded_in_world(ctx, front)) return;
        if (use == Use::flint) {
            if (is_tnt(ctx.block(front)) && !can_dispense_entity(ctx)) return;
            if (!dispense_fire(ctx, front)) {
                if (current) dispensed(ctx, pos, facing, 1001);
                return;
            }
        } else if (full_hive(ctx.block(front))) {
            if (current) {
                if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return;
                ctx.record(TraceKind::dispenser_action, front, std::to_underlying(contracts::DispenserAction::shear_hive));
            }
            harvest_hive(ctx, front);
        } else {
            if (ctx.bundle().rules->id != contracts::portal_rules) return;
            const auto area = physics::Aabb{0, 0, 0, 1, 1, 1}.move(front.x, front.y, front.z);
            auto candidates = entities_intersecting(ctx, area);
            // Break unobserved ties by stable runtime identity.
            std::ranges::sort(candidates);
            if (ctx.bundle().protocol == 772) {
                for (auto id : candidates) {
                    if (!leads::dispense(ctx, front, id)) continue;
                    auto worn = stack;
                    if (item_wear::one(worn)) set_slot(ctx, pos, slot, worn);
                    if (current) dispensed(ctx, pos, facing);
                    return;
                }
            }
            std::optional<Shearing> cut;
            for (auto id : candidates) {
                if (const auto* e = ctx.peek_entity(id)) cut = plan_shearing(ctx, *e, stack);
                if (cut) break;
            }
            if (!cut) {
                dispensed(ctx, pos, facing, 1001);
                return;
            }
            shear(ctx, *cut, {});
        }
        auto worn = stack;
        if (item_wear::one(worn)) set_slot(ctx, pos, slot, worn);
        if (current) dispensed(ctx, pos, facing);
        return;
    }
    case Use::boat: case Use::bottle: case Use::honeycomb: case Use::glowstone: case Use::potion:
        if (has_target(ctx, use, front, stack)) return;
        break;
    case Use::equip:
        // The players in front, wherever the cell is (above the world too).
        if (!current && ctx.chunk_generation(contracts::chunk_of(front)) && legacy_armor(ctx, front, stack)) {
            set_slot(ctx, pos, slot, less_one(stack));
            dispensed(ctx, pos, facing);
            return;
        }
        break;
    case Use::eject: break;
    }
    if (!can_dispense_entity(ctx)) return;
    eject(ctx, pos, facing, stack);
    set_slot(ctx, pos, slot, less_one(stack));
    dispensed(ctx, pos, facing);
}
} // namespace

void eject_from(RuleContext& ctx, BlockPos pos, Direction facing, ItemStack stack, bool whole) { eject(ctx, pos, facing, stack, whole); }

void check_dispenser(RuleContext& ctx, BlockPos pos) {
    const auto s = ctx.block(pos);
    if (!s.is(BlockType::dispenser)) return;
    const bool powered = has_neighbor_signal(ctx, pos) || has_neighbor_signal(ctx, pos.relative(Direction::up));
    if (powered && !s.flag()) {
        schedule(ctx, TickList::block, pos, BlockType::dispenser, dispense_delay, 0);
        set_block_quiet(ctx, pos, s.with_flag(true));
    } else if (!powered && s.flag()) {
        set_block_quiet(ctx, pos, s.with_flag(false));
    }
}

void tick_dispenser(RuleContext& ctx, BlockPos pos, BlockState s) {
    open_bonus(ctx, pos);
    const auto* be = ctx.peek_block_entity(pos);
    if (!be) return;
    std::optional<std::size_t> chosen;
    std::int32_t seen = 1;
    for (std::size_t i = 0; i < be->slots.size(); ++i)
        if (!be->slots[i].empty() && ctx.random_int(seen++) == 0) chosen = i;
    if (!chosen) {
        if (ctx.bundle().rules->id == contracts::portal_rules)
            ctx.record(TraceKind::level_event, pos, 1001, 0);
        // A dispenser with nothing in it is heard, a dropper is not
        // (sensor_sources, sensor_machines).
        if (s.variant() != 1) vibration::block(ctx, vibration::Event::block_activate, pos);
        return;
    }
    const auto stack = be->slots[*chosen];
    if (s.variant() == 1) drop_from(ctx, pos, s.facing(), *chosen, stack);
    else dispense_from(ctx, pos, s.facing(), *chosen, stack);
}

} // namespace circuit::gameplay::detail
