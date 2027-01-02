// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include "ender_eye.hpp"
// Buckets, as both official servers use them (circuit-clienttest/buckets.js
// and the dispenser traces): what a filled bucket pours into a cell, what an
// empty one takes from it, and a player's use of one along their view.
//
// A cell takes poured water when it holds water as a property (a block with
// a waterlogged property but double slabs and barriers); it stays as it is
// when it already has water, as kelp and seagrass do. Otherwise water and
// lava go into air and into the blocks fluids replace: replaceable blocks
// and those that are not solid (registry::solid), but end portals and end
// gateways. What they replace breaks with its drops first, unless it is a
// fluid. Water poured into a block moves on from it five ticks later
// (waterlogged_flow). An empty bucket takes a water or lava source, a bubble
// column or powder snow, leaving air, or the water of a waterlogged block.
//
// A player's empty bucket follows the view through the fluid sources before
// the block it meets: water and lava sources, waterlogged blocks, bubble
// columns, kelp and seagrass, each filling its cell up to 8/9 of a block, or
// all of it under the same fluid. It takes from the first one the view
// enters, or else from that block. A filled bucket goes into the block met
// when that block holds water as a property, or is kelp or seagrass, and the
// bucket holds water; else, or when the block refuses it, beside it on the
// face met. In survival a poured bucket becomes an empty one; a filled one
// replaces a single empty bucket in the hand, or goes into the inventory
// (where it does not fit, it drops at the player). A creative player keeps
// the empty bucket and gets the filled one unless they have one already.
#include "campfire_use.hpp"
#include "block_ray.hpp"
#include "boat.hpp"
#include <circuit/gameplay/survival.hpp>
#include "fish_bucket.hpp"
#include "container_use.hpp"
#include "statistics.hpp"
#include "internal.hpp"
#include <circuit/gameplay/adventure.hpp>
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <cmath>
#include <numbers>
#include <string>

namespace circuit::gameplay::detail {
namespace {
using contracts::ErrorCode;
using contracts::Vec3;

// A glass bottle searches for dragon-owned clouds even before their
// first damage pulse. The expanded player box must overlap the cloud,
// independent of aim. An unowned cloud cannot supply a bottle.
std::optional<EntityId> breath_in_reach(RuleContext& ctx, const PlayerInventory& inv) {
    const auto pose = ctx.player_pose(inv.player);
    const auto& p = inv.avatar->position;
    const float height = pose == 3 ? .6f : pose == 5 ? 1.5f : 1.8f;
    const auto reach = physics::box_at(p, .6f, height).inflate(2., 2., 2.);
    // The largest radius on the last active tick is just under seven.
    const auto low = contracts::block_of({reach.min_x - 7, reach.min_y - .5, reach.min_z - 7});
    const auto high = contracts::block_of({reach.max_x + 7, reach.max_y, reach.max_z + 7});
    for (auto id : ctx.entities_in_cells(low, high)) {
        const auto* e = ctx.peek_entity(id);
        if (e && e->kind == EntityKind::area_effect_cloud && e->area_cloud().dragon_breath() &&
            reach.intersects(entity_box(*e)) && ctx.find_dragon(e->area_cloud().dragon_owner))
            return id;
    }
    return {};
}

std::string_view name_of(BlockState s) {
    if (!s.is(BlockType::other)) return {};
    const auto block = registry::block_of(s.registry_state());
    return block ? std::string_view(registry::block(*block).name) : std::string_view{};
}

std::string property_of(BlockState s, std::string_view key) {
    if (!s.is(BlockType::other)) return {};
    for (auto& [k, v] : registry::properties(s.registry_state()))
        if (k == key) return std::move(v);
    return {};
}

bool has_water_property(BlockState s) {
    switch (s.type()) {
    case BlockType::coral_fan: case BlockType::coral_wall_fan: case BlockType::chest: case BlockType::ender_chest: case BlockType::trapdoor:
    case BlockType::rail:
        return true;
    case BlockType::other:
        for (const auto& [key, value] : registry::properties(s.registry_state()))
            if (key == "waterlogged") return true;
        return false;
    default: return false;
    }
}
bool water_plant(BlockState s) {
    const auto name = name_of(s);
    return name == "kelp" || name == "kelp_plant" || name == "seagrass" || name == "tall_seagrass";
}
// Blocks a water bucket aims into rather than beside.
bool holds_liquid(BlockState s) { return has_water_property(s) || water_plant(s); }
// Blocks that take poured water as a property.
bool takes_water(BlockState s) {
    if (!has_water_property(s)) return false;
    return name_of(s) != "barrier" && property_of(s, "type") != "double";
}
// Blocks fluids replace.
bool fluid_replaces(BlockState s) {
    if (s.is_air() || s.is(BlockType::water) || is_lava(s)) return true;
    const auto name = name_of(s);
    if (name == "end_portal" || name == "end_gateway") return false;
    const auto state = physics::registry_state_of(s);
    return block_replaceable(s) || (state && !registry::solid(*state));
}

enum class Pour : std::uint8_t { refused, keep, wet, replace };
Pour pour_of(BlockState s, bool lava) {
    if (!lava && takes_water(s)) return waterlogged(s) ? Pour::keep : Pour::wet;
    if (!lava && water_plant(s)) return Pour::keep;
    return fluid_replaces(s) ? Pour::replace : Pour::refused;
}

bool loaded(RuleContext& ctx, BlockPos pos) { return ctx.world().contains_y(pos.y) && !ctx.block(pos).is_unloaded(); }

// What an empty bucket can take from a block: the bucket it fills.
std::optional<std::uint16_t> taken_from(BlockState s) {
    if ((s.is(BlockType::water) && s.level() == 0 && !s.flag()) || name_of(s) == "bubble_column") return items::water_bucket;
    if (is_lava_source(s)) return items::lava_bucket;
    if (name_of(s) == "powder_snow") return items::powder_snow_bucket;
    if (waterlogged(s) && with_water(s, false)) return items::water_bucket;
    return std::nullopt;
}

// A state the view's fluid test meets: a source of water or lava, filling
// its cell up to 8/9 of a block (all of it under the same fluid).
std::optional<double> fluid_height(RuleContext& ctx, BlockPos p, BlockState s) {
    const bool water = (s.is(BlockType::water) && s.level() == 0 && !s.flag()) || waterlogged(s) || water_plant(s)
                    || name_of(s) == "bubble_column";
    if (!water && !is_lava_source(s)) return std::nullopt;
    const auto above = ctx.block(p.relative(Direction::up));
    const bool same = water ? (above.is(BlockType::water) || holds_water_fluid(above)) : is_lava(above);
    return same ? 1.0 : static_cast<double>(8.0f / 9.0f);
}

// Where the segment from `a` to `b` enters the box, as a fraction of it.
std::optional<double> enters(Vec3 a, Vec3 b, Vec3 lo, Vec3 hi) {
    double t0 = 0.0, t1 = 1.0;
    const double from[3]{a.x, a.y, a.z}, d[3]{b.x - a.x, b.y - a.y, b.z - a.z}, low[3]{lo.x, lo.y, lo.z}, high[3]{hi.x, hi.y, hi.z};
    for (int i = 0; i < 3; ++i) {
        if (d[i] == 0.0) {
            if (from[i] < low[i] || from[i] > high[i]) return std::nullopt;
            continue;
        }
        double u = (low[i] - from[i]) / d[i], v = (high[i] - from[i]) / d[i];
        if (u > v) std::swap(u, v);
        t0 = std::max(t0, u);
        t1 = std::min(t1, v);
        if (t0 > t1) return std::nullopt;
    }
    return t0;
}

// Search up to the first solid hit. Powder snow has an empty movement
// shape but a full bucket outline. It can precede a more distant source.
std::optional<BlockPos> fluid_on(RuleContext& ctx, Vec3 a, Vec3 b, bool trace_view, bool snow = false, Vec3* hull = nullptr) {
    const auto cell = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    BlockPos p{cell(a.x), cell(a.y), cell(a.z)};
    const BlockPos last{cell(b.x), cell(b.y), cell(b.z)};
    const double d[3]{b.x - a.x, b.y - a.y, b.z - a.z};
    const double start[3]{a.x, a.y, a.z};
    int step[3];
    double next[3], delta[3];
    for (int i = 0; i < 3; ++i) {
        const std::int32_t c = i == 0 ? p.x : i == 1 ? p.y : p.z;
        step[i] = d[i] > 0 ? 1 : d[i] < 0 ? -1 : 0;
        delta[i] = d[i] != 0 ? std::abs(1.0 / d[i]) : INFINITY;
        next[i] = d[i] > 0 ? (c + 1 - start[i]) / d[i] : d[i] < 0 ? (c - start[i]) / d[i] : INFINITY;
    }
    for (int guard = 0; guard < 256; ++guard) {
        if (trace_view && !contracts::within_border(p)) return std::nullopt;
        if (!ctx.world().contains_y(p.y)) {
            if ((step[1] >= 0 && p.y >= ctx.world().min_y + ctx.world().height) || (step[1] <= 0 && p.y < ctx.world().min_y)) return std::nullopt;
        } else if (const auto s = ctx.block(p); !s.is_unloaded()) {
            const bool powder = snow && s.is(BlockType::other) && name_of(s) == "powder_snow";
            auto h = powder ? std::optional{1.} : fluid_height(ctx, p, s);
            if (hull && !h && (s.is(BlockType::water) || is_lava(s))) {
                const auto above = ctx.block(p.relative(Direction::up));
                const auto height = is_lava(s) ? lava_height(s, above) : gameplay::fluid_height(s, above);
                if (height > 0) h = height;
            }
            if (h) {
                const auto t = enters(a, b, {double(p.x), double(p.y), double(p.z)}, {p.x + 1.0, p.y + *h, p.z + 1.0});
                if (t && (!trace_view || *t < 1.0)) {
                    if (hull) *hull = {a.x + *t * d[0], a.y + *t * d[1], a.z + *t * d[2]};
                    return p;
                }
            }
        } else if (trace_view) return std::nullopt;
        if (p == last) return std::nullopt;
        const int axis = next[0] <= next[1] && next[0] <= next[2] ? 0 : next[1] <= next[2] ? 1 : 2;
        if (next[axis] > 1.0) return std::nullopt;
        (axis == 0 ? p.x : axis == 1 ? p.y : p.z) += step[axis];
        next[axis] += delta[axis];
    }
    return std::nullopt;
}

// The view's direction from yaw and pitch (degrees).
Vec3 view(float yaw, float pitch) {
    const double y = yaw * std::numbers::pi / 180.0, p = pitch * std::numbers::pi / 180.0;
    return {-std::sin(y) * std::cos(p), -std::sin(p), std::cos(y) * std::cos(p)};
}

Direction entry_face(int axis, Vec3 from, Vec3 to) {
    if (axis == 0) return to.x > from.x ? Direction::west : Direction::east;
    if (axis == 1) return to.y > from.y ? Direction::down : Direction::up;
    return to.z > from.z ? Direction::north : Direction::south;
}
} // namespace

std::optional<Vec3> boats::aim(RuleContext& ctx, Vec3 eye, float yaw, float pitch, double reach) {
    const auto dir = view(yaw, pitch);
    Vec3 end{eye.x + reach * dir.x, eye.y + reach * dir.y, eye.z + reach * dir.z};
    const auto hit = first_block(ctx, eye, end, growth::live(ctx) ? RayPurpose::outline : RayPurpose::item);
    if (hit) end = hit->at;
    Vec3 contact;
    if (fluid_on(ctx, eye, end, true, true, &contact)) return contact;
    if (!hit || hit->fraction >= 1. || ctx.block(hit->block).is_unloaded()) return {};
    return end;
}

std::optional<BlockState> with_water(BlockState s, bool wet) {
    switch (s.type()) {
    case BlockType::coral_fan: case BlockType::coral_wall_fan: case BlockType::chest: case BlockType::ender_chest: return s.with_flag(wet);
    case BlockType::trapdoor: return s.with_level(static_cast<std::uint8_t>((s.level() & 1) | (wet ? 2 : 0)));
    case BlockType::rail: return s.with_extra(wet ? 1 : 0);
    case BlockType::other: {
        auto props = registry::properties(s.registry_state());
        bool found = false;
        for (auto& [key, value] : props)
            if (key == "waterlogged") value = wet ? "true" : "false", found = true;
        if (!found) return std::nullopt;
        const auto block = registry::block_of(s.registry_state());
        const auto state = block ? registry::state_of(*block, props) : std::nullopt;
        if (!state) return std::nullopt;
        return BlockState::registered(*state);
    }
    default: return std::nullopt;
    }
}

bool accepts_bucket(BlockState state, bool lava) { return pour_of(state, lava) != Pour::refused; }
bool floods(BlockState state) { return pour_of(state, false) == Pour::wet; }
bool breaks_for_water(BlockState state) {
    return !state.is_air() && !state.is(BlockType::water) && !is_lava(state) &&
           pour_of(state, false) == Pour::replace;
}
std::optional<std::uint16_t> filled_bucket(BlockState state) { return taken_from(state); }

bool pour_fluid(RuleContext& ctx, BlockPos pos, bool lava) {
    if (!loaded(ctx, pos)) return false;
    const auto s = ctx.block(pos);
    switch (pour_of(s, lava)) {
    case Pour::refused: return false;
    case Pour::keep: return true;
    case Pour::wet: {
        // The block's new water moves on its next fluid tick (waterlogged_flow).
        const auto wet = camp::douse(ctx, pos, *with_water(s, true));
        set_block(ctx, pos, wet);
        schedule(ctx, TickList::fluid, pos, wet.type(), 5, 0);
        return true;
    }
    case Pour::replace:
        if (!s.is_air() && !s.is(BlockType::water) && !is_lava(s)) destroy_block(ctx, pos, false);
        set_block(ctx, pos, lava ? lava_source() : blocks::water_source());
        return true;
    }
    return false;
}

std::optional<std::uint16_t> take_fluid(RuleContext& ctx, BlockPos pos) {
    if (!loaded(ctx, pos)) return std::nullopt;
    const auto s = ctx.block(pos);
    const auto filled = taken_from(s);
    if (!filled) return std::nullopt;
    set_block(ctx, pos, waterlogged(s) && !s.is(BlockType::water) ? *with_water(s, false) : blocks::air());
    return filled;
}

std::optional<ItemStack> water_bottle(RuleContext& ctx) {
    contracts::ComponentPatch contents;
    if (const auto* data = ctx.data(); data && data->with_potion) {
        auto result = data->with_potion({}, "minecraft:water");
        if (!result) return {};
        contents = std::move(*result);
    } else {
        // Public tables only. Same single potion_contents value as
        // the two set-slot captures, with no pack-dependent entries.
        const auto schema = ctx.bundle().schema.component_schema;
        if (schema != 769 && schema != 772) return {};
        const std::uint16_t type = schema == 769 ? 41 : 42;
        std::vector<std::byte> value(5);
        value[0] = std::byte{1};
        contents = contracts::ComponentPatch::make(schema, {{type, std::move(value)}}, {}, {});
    }
    return ItemStack{items::potion, 1, 0, std::move(contents)};
}

ItemStack exchange_container(RuleContext& ctx, PlayerInventory& inv, std::uint8_t slot, std::uint8_t selected, ItemStack filled) {
    auto& hand = inv.slots[slot];
    if (hand.count == 1) {
        hand = std::move(filled);
        record_slot(ctx, inv, slot);
        return {};
    }
    --hand.count;
    record_slot(ctx, inv, slot);
    return add_to_player(ctx, inv, std::move(filled), selected);
}

void receive_container(RuleContext& ctx, PlayerInventory& inv, std::uint8_t slot, bool survival, Vec3 eye, ItemStack filled) {
    if (!survival) {
        const auto duplicate = [&](const ItemStack& s) {
            if (s.empty()) return false;
            // Preserve the old bucket check. A water bottle is distinct from other potions.
            return filled.item == items::potion ? s.same_kind(filled) : s.item == filled.item;
        };
        if (std::ranges::none_of(inv.slots, duplicate)) add_to_player(ctx, inv, filled, slot);
        return;
    }
    if (const auto rest = exchange_container(ctx, inv, slot, slot, std::move(filled)); !rest.empty()) {
        const Vec3 at{eye.x, eye.y - 0.3, eye.z};
        spawn_dropped(ctx, {static_cast<std::int32_t>(std::floor(at.x)), static_cast<std::int32_t>(std::floor(at.y)),
                            static_cast<std::int32_t>(std::floor(at.z))},
                      at, {}, rest, 40);
    }
}

std::optional<Surface> surface_in_view(RuleContext& ctx, const contracts::PlayerUseItem& c) {
    const auto d = view(c.yaw, c.pitch);
    Vec3 to{c.eye.x + d.x * c.reach, c.eye.y + d.y * c.reach, c.eye.z + d.z * c.reach};
    std::optional<Surface> block;
    if (const auto contact = first_block(ctx, c.eye, to, growth::live(ctx) ? RayPurpose::outline : RayPurpose::item); contact && contact->fraction < 1.0) {
        if (in_world(ctx.world(), contact->block) && loaded(ctx, contact->block)) block = Surface{contact->block, entry_face(contact->axis, c.eye, to)};
        to = contact->at;
    } else {
        // Where nothing stops the look, the cell it ends in counts: so water
        // is found whose surface lies just out of reach (placing_sights).
        const BlockPos last{static_cast<std::int32_t>(std::floor(to.x)), static_cast<std::int32_t>(std::floor(to.y)), static_cast<std::int32_t>(std::floor(to.z))};
        if (in_world(ctx.world(), last) && loaded(ctx, last)) block = Surface{last, {}};
    }
    const auto water = fluid_on(ctx, c.eye, to, true);
    return water ? Surface{*water, {}} : block;
}

contracts::Result<std::function<void()>> plan_use_item(RuleContext& ctx, const contracts::PlayerUseItem& c,
                                                      std::uint64_t admission) {
    if (c.slot < contracts::hotbar_first || c.slot >= contracts::player_slots) return std::unexpected(ErrorCode::invalid_slot);
    const auto* inventory = ctx.peek_player(c.player);
    const auto held = inventory ? inventory->slots[c.slot] : ItemStack{};
    const auto end = [&](double t) {
        const auto d = view(c.yaw, c.pitch);
        return Vec3{c.eye.x + d.x * t, c.eye.y + d.y * t, c.eye.z + d.z * t};
    };
    if (held.item == items::ender_eye && !held.empty() && c.trace_view && ctx.bundle().rules->id == contracts::portal_rules)
        return eyes::launch(ctx,c,*inventory);
    // A knowledge book is used up outside creative mode, whatever recipes it
    // names (the server gives them; client/knowledge_books).
    if (static const auto knowledge = items::by_name("minecraft:knowledge_book"); knowledge && held.item == *knowledge && !held.empty())
        return [&ctx, c] {
            if (!c.survival) return;
            auto& inv = ctx.player(c.player);
            auto& slot = inv.slots[c.slot];
            if (--slot.count == 0) slot = {};
            record_slot(ctx, inv, c.slot);
        };
    // Armor and the elytra are put on, swapping with what is worn (in
    // creative mode too); in creative mode with nothing worn there, a copy
    // goes on and the hand keeps the piece (client/armor, client/armor3).
    // Outside creative mode a worn piece whose enchantment keeps it on (the
    // curse of binding) stays, and nothing changes (client/ench_curses).
    // Live v15 commands already resolved equipment, including removals.
    if (const auto* worn = equipment::wearable(held.item);
        (!c.trace_view || ctx.bundle().rules->id != contracts::portal_rules) && worn && worn->swappable && !held.empty()) {
        const auto to = equipment::inventory_slot(worn->slot, 0);
        return [&ctx, c, to] {
            auto& inv = ctx.player(c.player);
            if (inv.slots[c.slot] == inv.slots[to]) return;
            if (const auto* data = ctx.data();
                c.survival && data && data->enchanted_with(inv.slots[to].components, &enchantments::Effects::prevent_armor_change))
                return;
            if (!c.survival && inv.slots[to].empty()) {
                inv.slots[to] = inv.slots[c.slot];
                record_slot(ctx, inv, to);
                return;
            }
            std::swap(inv.slots[c.slot], inv.slots[to]);
            record_slot(ctx, inv, c.slot);
            record_slot(ctx, inv, to);
        };
    }
    if (held.item == items::map && !held.empty()) return plan_use_empty_map(ctx, c);
    const bool lava = held.item == items::lava_bucket;
    const bool live = c.trace_view && inventory && inventory->avatar && ctx.bundle().rules->id == contracts::portal_rules;
    const bool bottle = live && held.item == items::glass_bottle;
    const bool release = live && c.fish_bucket && fish_bucket_kind(held.item).has_value();
    const bool egg = live && spawn_egg_kind(held.item).has_value();
    const Collection use{c.player, c.slot, c.survival, c.eye, admission};
    if (held.empty() || (!release && !egg && !bottle && !lava && held.item != items::water_bucket && held.item != items::bucket))
        return std::unexpected(ErrorCode::not_usable);

    if (bottle) {
        if (auto cloud = breath_in_reach(ctx, *inventory)) {
            static const auto breath = items::by_name("minecraft:dragon_breath");
            if (!breath) return std::unexpected(ErrorCode::not_usable);
            auto fill = plan_collection(ctx, use, contracts::block_of(inventory->avatar->position),
                                        contracts::ContainerUse::bottle_breath, {*breath, 1});
            if (!fill) return std::unexpected(fill.error());
            return [&ctx, use, id = *cloud, apply = std::move(*fill)] {
                auto& area = ctx.entity(id)->area_cloud();
                area.radius = std::max(0.f, area.radius - .5f);
                apply();
                statistics::item(ctx, ctx.player(use.player), statistics::used, items::glass_bottle);
            };
        }
    }
    // The block or liquid that stops the view decides, not the cell that changes.
    const auto guarded = [&](BlockPos p) { return c.guard && c.guard->covers(p); };
    const auto permitted = [&](BlockPos p) {
        if (guarded(p)) return false;
        if (!inventory || !inventory->avatar || inventory->avatar->game_mode != 2) return true;
        return c.trace_view && adventure::can_place_on(ctx.bundle(), held, ctx.block(p), ctx.data());
    };
    auto to = end(c.reach);
    auto hit = c.hit;
    if (c.trace_view) {
        // Both releases exclude a face exactly at the interaction distance.
        // Unknown cells end the search, including a search for a fluid source.
        if (const auto contact = first_block(ctx, c.eye, to, growth::live(ctx) ? RayPurpose::outline : RayPurpose::item); contact && contact->fraction < 1.0) {
            if (in_world(ctx.world(), contact->block) && loaded(ctx, contact->block))
                hit = contracts::BlockHit{contact->block, entry_face(contact->axis, c.eye, to)};
            to = contact->at;
        }
    } else if (hit) {
        to = {hit->pos.x + hit->cursor_x, hit->pos.y + hit->cursor_y, hit->pos.z + hit->cursor_z};
    }
    if (egg) {
        // The ray can hit water in other blocks, but the egg requires an
        // actual liquid block. The fluid test already excludes flowing cells.
        const auto source = fluid_on(ctx, c.eye, to, true);
        if (!source || !permitted(*source)) return std::unexpected(ErrorCode::not_usable);
        const auto state = ctx.block(*source);
        if (!state.is(BlockType::water) && !is_lava_source(state)) return std::unexpected(ErrorCode::not_usable);
        return plan_spawn_egg(ctx, c, *source);
    }
    if (bottle) {
        // Both protocols allow a glass bottle even without a placement
        // predicate. A bottle leaves the source and its water ticks alone.
        const auto water = fluid_on(ctx, c.eye, to, true);
        if (!water || guarded(*water) || is_lava(ctx.block(*water))) return std::unexpected(ErrorCode::not_usable);
        auto water_stack = water_bottle(ctx);
        if (!water_stack) return std::unexpected(ErrorCode::not_usable);
        return plan_collection(ctx, use, *water, contracts::ContainerUse::bottle_water, std::move(*water_stack));
    }
    if (held.item == items::bucket) {
        auto target = fluid_on(ctx, c.eye, to, c.trace_view, live);
        if (!target && hit) target = hit->pos;
        if (!target || !loaded(ctx, *target) || !taken_from(ctx.block(*target)) || !permitted(*target))
            return std::unexpected(ErrorCode::not_usable);
        if (live) {
            using enum contracts::ContainerUse;
            const auto filled = *taken_from(ctx.block(*target));
            const auto action = filled == items::water_bucket ? take_water : filled == items::lava_bucket ? take_lava : take_snow;
            return plan_collection(ctx, use, *target, action, {filled, 1});
        }
        return [&ctx, c, at = *target] {
            const auto filled = take_fluid(ctx, at);
            receive_container(ctx, ctx.player(c.player), c.slot, c.survival, c.eye, {*filled, 1});
        };
    }
    if (hit) {
        const auto at = hit->pos;
        const auto beside = at.relative(hit->face);
        // Aimed at a block beyond the world border it does nothing.
        if (!loaded(ctx, at) || !permitted(at) || !ctx.border().contains(at)) return std::unexpected(ErrorCode::not_usable);
        auto target = !lava && holds_liquid(ctx.block(at)) ? at : beside;
        const auto pours = [&](BlockPos p) {
            return (!c.trace_view || contracts::within_border(p)) && loaded(ctx, p) && pour_of(ctx.block(p), lava) != Pour::refused;
        };
        if (!pours(target)) {
            if (target == beside || !pours(beside)) return std::unexpected(ErrorCode::not_usable);
            target = beside;
        }
        if (release) return plan_release(ctx, use, held, target);
        if (live) {
            using enum contracts::ContainerUse;
            const auto action = lava ? pour_lava : ctx.dimension() == contracts::DimensionId::the_nether ? evaporate : pour_water;
            return plan_collection(ctx, use, target, action, {items::bucket, 1});
        }
        return [&ctx, c, target, lava] {
            pour_fluid(ctx, target, lava);
            if (!c.survival) return;
            auto& inv = ctx.player(c.player);
            inv.slots[c.slot] = ItemStack{items::bucket, 1, 0};
            record_slot(ctx, inv, c.slot);
        };
    }
    return std::unexpected(ErrorCode::not_usable);
}

} // namespace circuit::gameplay::detail

namespace circuit::gameplay {
bool takes_poured_water(BlockState s) { return detail::takes_water(s); }
bool fluids_replace(BlockState s) { return detail::fluid_replaces(s); }

std::optional<std::pair<std::string_view, int>> fluid_state(BlockState s) {
    if (s.is(BlockType::water)) {
        if (s.flag()) return std::pair{std::string_view("flowing_water"), 8};
        if (s.level() == 0) return std::pair{std::string_view("water"), 8};
        return std::pair{std::string_view("flowing_water"), 8 - s.level()};
    }
    if (is_lava(s)) {
        const auto level = std::stoi(detail::property_of(s, "level"));
        if (level == 0) return std::pair{std::string_view("lava"), 8};
        return std::pair{std::string_view("flowing_lava"), level >= 8 ? 8 : 8 - level};
    }
    if (detail::holds_water_fluid(s)) return std::pair{std::string_view("water"), 8};
    return std::nullopt;
}
} // namespace circuit::gameplay
