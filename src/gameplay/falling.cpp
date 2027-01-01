// SPDX-License-Identifier: AGPL-3.0-only
#include "entity_travel.hpp"
#include "internal.hpp"
#include "growth.hpp"
#include "animal_environment.hpp"
#include "player_internal.hpp"
#include "scaffolding.hpp"
#include "world_operation.hpp"
#include <algorithm>
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/items.hpp>
#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

// Falling blocks, as both official servers run them (checked against their
// traces; minecraft.wiki "Falling Block", "Anvil"). Sand, red sand, gravel,
// the concrete powders and anvils check two ticks after they are placed or a neighbor
// changes whether the cell below is free (a block that can be replaced:
// air, water, grass, snow and the others of `block_replaceable`); if it is, the
// block becomes air and a falling block 0.98 wide and tall starts at the
// cell's bottom center. Each tick it gains 0.04 downwards, moves, and loses
// 2% of its speed. When it lands (or, for concrete powder, reaches water)
// it becomes its block again where its bottom center is, if that cell can be
// replaced and the cell below cannot; otherwise it breaks and drops its item.
// An anvil may wear as it lands (anvils_falling).
// Concrete powder also becomes concrete at any update, and where a player puts
// it, with water beside or above it; water below does not count, and a command
// puts it down as it is (concrete_wet, concrete_checks).
namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;
constexpr double gravity = 0.04;
// Entity sizes are single-precision (primed TNT, 0.98 wide, stops at
// 0.5099999904632568 beside a block at x = 1 on both official servers).
constexpr double size = static_cast<double>(0.98f);
constexpr std::uint16_t drop_delay = 10;

enum class Gravity : std::uint8_t { none, falls, concrete_powder, anvil };

// Per registry block: whether it falls, and whether it can be replaced.
struct Kinds {
    std::vector<Gravity> gravity;
    std::vector<bool> replaceable;
};
const Kinds& kinds() {
    static const Kinds k = [] {
        // Blocks a falling block (and a placement) replaces, as both
        // official servers report them for every state.
        static constexpr std::array<std::string_view, 29> replaced{
            "air", "cave_air", "void_air", "water", "lava", "bubble_column", "fire", "soul_fire", "light", "structure_void",
            "short_grass", "tall_grass", "fern", "large_fern", "dead_bush", "bush", "short_dry_grass", "tall_dry_grass",
            "seagrass", "tall_seagrass", "vine", "glow_lichen", "resin_clump", "hanging_roots", "crimson_roots", "warped_roots",
            "nether_sprouts", "leaf_litter", "snow"};
        Kinds out;
        const auto count = registry::block_count();
        out.gravity.assign(count, Gravity::none);
        out.replaceable.assign(count, false);
        for (std::uint32_t b = 0; b < count; ++b) {
            auto name = registry::block(b).name;
            if (const auto at = name.find('@'); at != std::string_view::npos) name = name.substr(0, at);
            if (name == "sand" || name == "red_sand" || name == "gravel") out.gravity[b] = Gravity::falls;
            if (name.ends_with("_concrete_powder")) out.gravity[b] = Gravity::concrete_powder;
            if (name == "anvil" || name == "chipped_anvil" || name == "damaged_anvil") out.gravity[b] = Gravity::anvil;
            for (const auto r : replaced)
                if (name == r) out.replaceable[b] = true;
        }
        return out;
    }();
    return k;
}

Gravity gravity_of(BlockState s) {
    if (!s.is(BlockType::other)) return Gravity::none;
    const auto block = registry::block_of(s.registry_state());
    return block ? kinds().gravity[*block] : Gravity::none;
}

// The block a concrete powder becomes in water.
BlockState concrete_of(RuleContext& ctx, BlockState powder) {
    const auto block = registry::block_of(powder.registry_state());
    auto name = std::string(registry::block(*block).name);
    name.resize(name.size() - std::string_view("_powder").size());
    const auto concrete = registry::find_block(ctx.bundle().schema.content_release, name);
    return concrete ? BlockState::registered(registry::block(*concrete).default_state) : powder;
}

// The item a falling block drops: its block's.
ItemStack item_of(BlockState s) {
    const auto block = registry::block_of(s.registry_state());
    if (!block) return {};
    const auto item = items::by_name(std::string("minecraft:") + std::string(registry::block(*block).name));
    return item ? ItemStack{*item, 1} : ItemStack{};
}

// Drops a falling block's item at its position, launched as every new item
// is (from the level random), collectable after 10 ticks.
void drop(RuleContext& ctx, const Entity& e) {
    if (e.falling().cancel_drop || !e.falling().drop_item) return;
    const auto stack = item_of(e.falling().carried);
    if (stack.empty()) return;
    const double vx = ctx.random_double() * 0.2 - 0.1;
    const double vz = ctx.random_double() * 0.2 - 0.1;
    spawn_dropped(ctx, contracts::block_of(e.position), e.position, Vec3{vx, 0.2, vz}, stack, drop_delay);
}

} // namespace


std::optional<BlockState> growth::wet_concrete(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (gravity_of(s) != Gravity::concrete_powder) return std::nullopt;
    // The cell it goes into counts too, whatever water it holds
    // (concrete_columns).
    if (holds_water_fluid(growth::at(ctx, pos))) return concrete_of(ctx, s);
    // Water behind a full face does not reach it (left_cells).
    for (const auto d : contracts::all_directions)
        if (const auto n = growth::at(ctx, pos.relative(d)); d != Direction::down && holds_water_fluid(n) &&
            !(growth::live(ctx) && face_sturdy(ctx, n, contracts::opposite(d))))
            return concrete_of(ctx, s);
    return std::nullopt;
}

BlockState dusted(BlockState s, std::uint8_t stage) {
    const auto block = registry::block_of(s.registry_state());
    const std::array<registry::Property, 1> values{{{"dusted", std::to_string(stage)}}};
    return BlockState::registered(registry::state_of(*block, values).value());
}

bool falls(BlockState s) { return gravity_of(s) != Gravity::none; }

void schedule_fall(RuleContext& ctx, BlockPos pos) {
    // A dragon egg waits five ticks (dragon_egg).
    const bool egg = growth::live(ctx) && growth::dragon_egg(ctx.block(pos));
    schedule(ctx, TickList::block, pos, BlockType::other, egg ? 5 : 2, 0);
}

void tick_falling_block(RuleContext& ctx, BlockPos pos, BlockState s) {
    const bool fragile = ctx.bundle().rules->id == contracts::portal_rules && brushable(s);
    const bool egg = growth::live(ctx) && growth::dragon_egg(s);
    if ((!fragile && !egg && !falls(s)) || pos.y < ctx.world().min_y) return;
    if (fragile) {
        // A partial excavation also needs to check its support. Keep the
        // two-tick gravity cadence even during a long brush cooldown.
        const auto* be = ctx.peek_block_entity(pos);
        if (be && !be->treasure) return;
        if (be && be->treasure->strokes) {
            auto e = *be->treasure;
            if (ctx.now() >= e.decay) {
                e.strokes = e.strokes > 2 ? e.strokes - 2 : 0;
                if (e.strokes) e.decay = ctx.now() + 4;
                else {
                    e.face.reset();
                    e.decay = e.ready = 0;
                }
                ctx.block_entity(pos)->treasure = contracts::Brushable{e};
                const auto next = dusted(s, e.dust());
                if (s != next) {
                    set_block(ctx, pos, next);
                    if (ctx.block(pos) != next) return;
                    s = next;
                }
            }
        }
    }
    // Below the world there is nothing (void air), which a block falls into.
    const auto under = pos.relative(Direction::down);
    if (ctx.world().contains_y(under.y)) {
        const auto below = ctx.block(under);
        if (below.is_unloaded() || !block_replaceable(below)) {
            if (fragile) {
                const auto* be = ctx.peek_block_entity(pos);
                if (be && be->treasure && be->treasure->strokes) schedule_fall(ctx, pos);
            }
            return;
        }
    }
    spawn_falling_block(ctx, pos, s);
}

void spawn_falling_block(RuleContext& ctx, BlockPos pos, BlockState s, BlockState replacement) {
    // The entity exists before the block goes (its id comes first); the
    // official servers report the block change, then the new entity.
    Entity e{EntityKind::falling_block};
    e.position = {static_cast<double>(pos.x) + 0.5, static_cast<double>(pos.y), static_cast<double>(pos.z) + 0.5};
    e.falling().carried = s;
    e.falling().cancel_drop = ctx.bundle().rules->id == contracts::portal_rules && brushable(s);
    // What breaks as the block goes drops its items first (random_cells_a).
    if (growth::live(ctx)) {
        set_block(ctx, pos, replacement);
        record_spawn(ctx, ctx.spawn_entity(e), e);
        return;
    }
    const auto id = ctx.spawn_entity(e);
    set_block(ctx, pos, replacement);
    record_spawn(ctx, id, e);
}

// Whether a creature wears something on its head.
static bool covered(const Entity& body) {
    constexpr auto head = static_cast<std::size_t>(equipment::Slot::head);
    if (body.undead_family()) return !body.undead().loadout.get().equipment[head].empty();
    return body.uses_mob_payload() && !body.mob().equipped().profile.gear[head].empty();
}

// What a landed anvil or the tip of a stalactite does to the creatures and
// players its box overlaps (hurt-1.21.8.txt and hurt-1.21.4.txt, iron golems
// under falls of 3 to 47 blocks): 2 and 6 for each block of the fall past the
// first, at most 40, and a quarter less through anything worn on the head.
// Other blocks, and the other pieces of a stalactite, do
// nothing. Items below were not recorded and stay whole.
static void crush(RuleContext& ctx, BlockState carried, Vec3 at, std::int32_t beyond) {
    const auto n = growth::name_of(carried);
    const bool anvil = gravity_of(carried) == Gravity::anvil;
    if (!anvil && (n != "pointed_dripstone" || growth::value_of(carried, "thickness") != "tip" || growth::value_of(carried, "vertical_direction") != "down")) return;
    contracts::DamageAction action;
    action.amount = static_cast<float>(std::min(beyond, 40) * (anvil ? 2 : 6));
    action.amount = std::min(action.amount, 40.0F);
    action.type = anvil ? "minecraft:falling_anvil" : "minecraft:falling_stalactite";
    const auto full = action.amount;
    const auto strike = [&](const contracts::BoundActor& victim, bool helmet) {
        action.target = victim;
        action.amount = helmet ? full * 0.75F : full;
        if (auto plan = operation::damage(ctx, action); plan && plan->apply) plan->apply();
    };
    const physics::Aabb box{at.x - size / 2, at.y, at.z - size / 2, at.x + size / 2, at.y + size, at.z + size / 2};
    for (const auto target : entities_intersecting(ctx, box))
        if (const auto* body = ctx.peek_entity(target); body && animal::woundable(*body))
            strike({target, body->uuid.high, body->uuid.low, ctx.dimension()}, covered(*body));
    std::vector<contracts::PlayerKey> players;
    for (const auto& p : ctx.presences())
        if (!p.spectator && box.intersects(player::body(p.position, ctx.player_pose(p.player)))) players.push_back(p.player);
    for (const auto& key : players)
        if (const auto* user = ctx.peek_player(key))
            strike({{}, key.hi, key.lo, ctx.dimension()}, !living::equipped(user->slots, 0)[static_cast<std::size_t>(equipment::Slot::head)].empty());
}

void run_falling_block(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    ++e.falling().fall_time;
    const auto start = e.position;
    auto v = e.velocity;
    auto p = e.position;
    v.y -= gravity;
    Vec3 moved{};
    e.on_ground = move_entity(ctx, p, v, size, size, &e, &moved);
    // Landing after a fall of more than a block, an anvil wears one stage
    // by a draw of its own random below 5%, and 5% more for each block
    // beyond the first (the fall less one, rounded up): worn past damaged,
    // it is gone without a trace. The fall is the version's (FallDistance):
    // with the landing move in double precision, or before it in single.
    bool gone = false;
    const bool with_landing = ctx.bundle().rules->falls == contracts::FallDistance::with_landing;
    // Under the newest rules each move counts in single precision, which can
    // take a fall of whole blocks just past them (hurt-1.21.8.txt: the harm of
    // 24 falls).
    const double dropped = with_landing && growth::live(ctx) ? static_cast<double>(static_cast<float>(moved.y)) : moved.y;
    const double before = e.fall_distance;
    const double fallen = with_landing && moved.y < 0.0 ? before - dropped : before;
    std::int32_t beyond = 0; // blocks of the fall past the first, when it lands
    if (e.on_ground && fallen > 0.0)
        beyond = static_cast<std::int32_t>(with_landing ? std::ceil(fallen - 1.0) : std::ceil(static_cast<float>(fallen) - 1.0f));
    if (e.on_ground && fallen > 0.0 && gravity_of(e.falling().carried) == Gravity::anvil) {
        if (beyond > 0) {
            auto r = own_random(e);
            const bool wears = r.next_float() < 0.05f + static_cast<float>(beyond) * 0.05f;
            keep_random(e, r);
            if (wears) {
                if (const auto next = worn_anvil(e.falling().carried)) e.falling().carried = *next;
                else gone = true;
            }
        }
    }
    entity_fell(ctx, e, p, moved, e.on_ground);
    if (growth::live(ctx)) growth::ride_bubbles(ctx, start, p, size, v.y); // falling_bubbles
    // A web or powder snow has ended the fall (snow_catches).
    if (!e.on_ground && moved.y < 0.0 && e.fall_distance > 0.0) e.fall_distance = longer_fall(before, -dropped);
    const auto cell = contracts::block_of(p);
    const auto here = ctx.block(cell);
    const bool in_water = gravity_of(e.falling().carried) == Gravity::concrete_powder &&
        (here.is(BlockType::water) || (growth::live(ctx) && holds_water_fluid(here))); // concrete_columns
    auto carried = e.falling().carried;
    const auto fall_time = e.falling().fall_time;
    e.velocity = v;
    if (p != start) {
        const auto from = contracts::chunk_of(contracts::block_of(start));
        const auto to = contracts::chunk_of(cell);
        if (from != to) ctx.record(TraceKind::entity_changed_chunk, cell, id.value, contracts::pack_chunk(from), contracts::pack_chunk(to));
        ctx.relocate_entity(id, p); // `e` must not be used after relocation.
    }
    // One that lands acts on the blocks it reaches before it goes: a big
    // dripleaf tilts (falling_into_blocks). The others do so after their turn.
    if (const auto* landed = ctx.peek_entity(id); landed->on_ground && ctx.bundle().rules->id == contracts::portal_rules)
        entity_inside(ctx, *landed);
    auto* self = ctx.entity(id);
    // A portal takes it before it slows down or lands.
    if (travel::leaving(ctx, *self, start, p)) return;
    if (beyond > 0 && growth::live(ctx)) {
        crush(ctx, carried, p, beyond);
        self = ctx.entity(id); // drops of what died may have moved the table
    }
    const auto remove = [&](RemovalReason reason) {
        ctx.record(TraceKind::entity_removed, cell, id.value, static_cast<std::uint64_t>(reason));
        ctx.remove_entity(id);
    };
    if (!self->on_ground && !in_water) {
        // No other limit below the world: both official servers let a
        // falling block fall on until its time is up there (falling_void).
        const bool outside = cell.y <= ctx.world().min_y || cell.y > ctx.world().min_y + ctx.world().height - 1;
        if (fall_time > 600 || (fall_time > 100 && outside)) {
            const auto copy = *self;
            remove(RemovalReason::despawned);
            drop(ctx, copy);
            return;
        }
        self->velocity = {self->velocity.x * 0.98, self->velocity.y * 0.98, self->velocity.z * 0.98};
        return;
    }
    if (self->falling().cancel_drop) {
        remove(RemovalReason::despawned);
        if (brushable(carried)) ctx.record(TraceKind::brush_shatter, cell, carried.raw());
        return;
    }
    if (gone) {
        remove(RemovalReason::despawned);
        return;
    }
    // Landed: back to its block where its bottom center is, when that cell
    // can be replaced (snow only with a single layer) and the cell below
    // cannot; otherwise it breaks into its item. Concrete powder sets in water
    // whatever is below (concrete_wet).
    const auto under = cell.relative(Direction::down);
    const auto below = ctx.world().contains_y(under.y) ? ctx.block(under) : blocks::air();
    bool fits = ctx.world().contains_y(cell.y) && block_replaceable(here) && !here.is_unloaded() && !below.is_unloaded()
             && (!block_replaceable(below) || (in_water && growth::live(ctx)));
    if (fits && here.is(BlockType::other)) {
        const auto block = registry::block_of(here.registry_state());
        if (registry::block(*block).name == "snow")
            for (const auto& [key, value] : registry::properties(here.registry_state()))
                if (key == "layers" && value != "1") fits = false;
    }
    if (fits && ctx.bundle().rules->id == contracts::portal_rules && scaffold::present(carried)) {
        if (auto state = scaffold::landing(ctx, cell, carried, here)) carried = *state;
        else fits = false;
    }
    // Pointed dripstone lands only where it stands (dripstone_shapes).
    if (fits && is_pointed_dripstone(carried) && !dripstone_supported(ctx, cell, carried)) fits = false;
    if (fits) {
        // The block, then the entity goes, then the block reacts to its
        // landing: concrete powder in water becomes concrete.
        set_block(ctx, cell, carried);
        remove(RemovalReason::despawned);
        // Water at a side does the same (random machines).
        if (in_water) set_block(ctx, cell, concrete_of(ctx, carried));
        else if (const auto wet = growth::live(ctx) ? growth::wet_concrete(ctx, cell, carried) : std::nullopt) set_block(ctx, cell, *wet);
        return;
    }
    const auto copy = *self;
    remove(RemovalReason::despawned);
    drop(ctx, copy);
}

} // namespace circuit::gameplay::detail

namespace circuit::gameplay {
bool block_replaceable(BlockState s) {
    if (s.is_air() || s.is(BlockType::water)) return true;
    if (!s.is(BlockType::other)) return false;
    const auto block = registry::block_of(s.registry_state());
    return block && detail::kinds().replaceable[*block];
}
} // namespace circuit::gameplay
