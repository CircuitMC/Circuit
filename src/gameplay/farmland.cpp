// SPDX-License-Identifier: AGPL-3.0-only
#include "block_path.hpp"
#include "internal.hpp"
#include "landing_sound.hpp"
#include "precipitation.hpp"
#include "sensor.hpp"
#include "tread.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/entity_height.hpp>
#include <algorithm>
#include <array>
#include <string_view>

// Cacti hurt the items whose boxes reach into their cells (not only their
// shapes), a point of health for each cactus at every move (cactus_damage);
// other entities are not hurt.
// Farmland and what falls on it (both official servers; farmland):
// - an entity counts how far it has fallen while it moves down off the
//   ground, and when a move lands it, the block under its feet (0.2 below
//   them) takes the fall: farmland draws a float from the level random (its
//   trampling check, which only living entities pass), and the count starts
//   again; water resets it;
// - farmland turns to dirt in a block tick after an update from above finds
//   a solid block there (not a fence gate or a moving piston);
// - in a random tick farmland with water up to four blocks away and one
//   above is wet (moisture 7); else it dries a step, and dry farmland turns to
//   dirt unless a crop or stem stands on it (random_ticks).
// Rain can supply the moisture directly. A roof blocks it. Snowfall
// does not water tilled soil.
namespace circuit::gameplay::detail {

bool is_farmland(BlockState s) {
    const auto block = s.is(BlockType::other) ? registry::block_of(s.registry_state()) : std::nullopt;
    return block && registry::game_name(*block) == "farmland";
}

// Items of wool and carpet make no sound on any floor (sensor_blocks).
static bool muffled(const Entity& e) {
    if (e.kind != EntityKind::item) return false;
    const auto* info = items::info(e.item().stack.item);
    if (!info) return false;
    const auto name = info->name;
    return name.ends_with("_wool") || (name.ends_with("_carpet") && !name.ends_with("moss_carpet"));
}

// Whether a box reaches into water, which water_at also finds with its flow.
static bool reaches_water(RuleContext& ctx, const physics::Aabb& entity) {
    const auto box = entity.deflate(0.001);
    const auto low = contracts::block_of({box.min_x, box.min_y, box.min_z}), high = contracts::block_of({box.max_x, box.max_y, box.max_z});
    for (auto x = low.x; x <= high.x; ++x)
        for (auto y = low.y; y <= high.y; ++y)
            for (auto z = low.z; z <= high.z; ++z)
                if (ctx.world().contains_y(y) && (ctx.block({x, y, z}).is(BlockType::water) || holds_water_fluid(ctx.block({x, y, z}))))
                    return water_at(ctx, entity).inside;
    return false;
}

void hear_splash(RuleContext& ctx, const Entity& e, Vec3 position, Vec3 moved) {
    if (ctx.bundle().rules->id != contracts::portal_rules || moved == Vec3{}) return;
    const auto start = entity_box(e).move(position.x - e.position.x - moved.x, position.y - e.position.y - moved.y,
                                          position.z - e.position.z - moved.z);
    if (reaches_water(ctx, start.move(moved.x, moved.y, moved.z)) && !reaches_water(ctx, start))
        vibration::offer(ctx, {vibration::Event::splash, position, e.uuid});
}

namespace {
// The block under the feet of what landed: the column of the block it stands
// on (a fence, wall or gate itself), 0.2 below its feet. And whether that block
// is one of wool or a carpet.
struct Floor {
    BlockPos under;
    bool soft{};
};

Floor landed_on(RuleContext& ctx, const Entity& e, Vec3 position, Vec3 moved) {
    auto at = e;
    at.position = position;
    Floor floor{contracts::block_of(Vec3{position.x, position.y - 0.2, position.z})};
    if (const auto support = supporting_block(ctx, entity_box(at), position, moved)) {
        const auto s = ctx.block(*support);
        floor.soft = vibration::dampens(s);
        const auto connector = s.is(BlockType::other) ? registry::connector(s.registry_state()) : registry::Connector::none;
        const bool tall = s.is(BlockType::fence_gate) || (connector != registry::Connector::none && connector != registry::Connector::pane);
        floor.under = tall ? *support : BlockPos{support->x, floor.under.y, support->z};
    }
    return floor;
}

void hear_landing_on(RuleContext& ctx, const Entity& e, Vec3 position, Floor floor) {
    // From where it is (items_against_shapes).
    if (ctx.bundle().rules->id == contracts::portal_rules && ctx.world().contains_y(floor.under.y) &&
        !vibration::dampens(ctx.block(floor.under)) && !floor.soft && e.kind != EntityKind::boat && !muffled(e))
        vibration::offer(ctx, {vibration::Event::hit_ground, position, e.uuid});
}
} // namespace

void hear_landing(RuleContext& ctx, const Entity& e, Vec3 position, Vec3 moved) {
    if (ctx.bundle().rules->id == contracts::portal_rules) hear_landing_on(ctx, e, position, landed_on(ctx, e, position, moved));
}

void entity_fell(RuleContext& ctx, Entity& e, Vec3 position, Vec3 moved, bool on_ground) {
    hear_splash(ctx, e, position, moved);
    if (!on_ground) {
        if (moved.y < 0.0) e.fall_distance = longer_fall(e.fall_distance, -moved.y);
        // Webs and powder snow end a fall (snow_catches).
        if (caught(ctx, e, position)) e.fall_distance = 0.0;
        return;
    }
    // The newer release also hears the last bit of a fall alone, where the
    // move that lands it is the first one down (sensor_works).
    const bool brief = e.fall_distance <= 0.0 && moved.y < 0.0 && ctx.bundle().protocol == 772 && ctx.bundle().rules->id == contracts::portal_rules;
    if (e.fall_distance > 0.0 || brief) {
        const auto floor = landed_on(ctx, e, position, moved);
        if (!brief && ctx.world().contains_y(floor.under.y) && is_farmland(ctx.block(floor.under))) (void)ctx.random_float(); // the trampling check
        hear_landing_on(ctx, e, position, floor);
    }
    e.fall_distance = 0.0;
}

bool hurt_item(RuleContext& ctx, EntityId id, int amount) {
    auto* e = ctx.entity(id);
    if (!e || amount <= 0 || e->extra(EntityExtras::invulnerable)) return false;
    e->health() -= amount;
    if (e->health() > 0) return false;
    ctx.record(TraceKind::entity_removed, contracts::block_of(e->position), id.value, static_cast<std::uint64_t>(RemovalReason::hurt));
    ctx.remove_entity(id);
    return true;
}

bool cactus_hurts(RuleContext& ctx, EntityId id) {
    auto* e = ctx.entity(id);
    if (!e || e->kind != EntityKind::item) return false;
    const auto box = entity_box(*e).deflate(1.0e-5);
    const auto cell = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    int hits = 0;
    for (auto x = cell(box.min_x); x <= cell(box.max_x); ++x)
        for (auto y = cell(box.min_y); y <= cell(box.max_y); ++y)
            for (auto z = cell(box.min_z); z <= cell(box.max_z); ++z) {
                if (!ctx.world().contains_y(y)) continue;
                const auto s = ctx.block({x, y, z});
                const auto block = s.is(BlockType::other) ? registry::block_of(s.registry_state()) : std::nullopt;
                if (block && registry::game_name(*block) == "cactus") ++hits;
            }
    if (hits && item_resists(ctx, e->item().stack, "minecraft:cactus")) return false;
    return hurt_item(ctx, id, hits);
}

bool keeps_farmland(BlockState above) {
    if (above.is(BlockType::moving_piston) || above.is(BlockType::fence_gate)) return true;
    const auto state = physics::registry_state_of(above);
    return !state || !registry::solid(*state);
}

void farmland_shape_update(RuleContext& ctx, BlockPos pos, Direction d) {
    if (d == Direction::up && !keeps_farmland(ctx.block(pos.relative(d)))) schedule(ctx, TickList::block, pos, BlockType::other, 1, 0);
}

void to_dirt(RuleContext& ctx, BlockPos pos, contracts::PlayerKey treading) {
    const auto dirt = registry::find_block(ctx.bundle().schema.content_release, "dirt");
    set_block(ctx, pos, BlockState::registered(registry::block(*dirt).default_state));
    vibration::block(ctx, vibration::Event::block_change, pos); // sensor_works
    if (ctx.bundle().rules->id == contracts::portal_rules) tread::lift(ctx, pos, treading);
}

void farmland_random_tick(RuleContext& ctx, BlockPos pos, BlockState s) {
    bool wet = climate::rain_at(ctx, pos.relative(Direction::up));
    for (int dx = -4; dx <= 4 && !wet; ++dx)
        for (int dy = 0; dy <= 1 && !wet; ++dy)
            for (int dz = -4; dz <= 4 && !wet; ++dz) {
                const BlockPos q{pos.x + dx, pos.y + dy, pos.z + dz};
                if (ctx.world().contains_y(q.y) && holds_water_fluid(ctx.block(q))) wet = true;
            }
    const auto value = registry::property_value(s.registry_state(), "moisture");
    const int moisture = value ? value->front() - '0' : 0; // 0 through 7
    const auto with_moisture = [&](int m) {
        const std::array props{registry::Property{"moisture", std::to_string(m)}};
        return BlockState::registered(registry::state_of(*registry::block_of(s.registry_state()), props).value());
    };
    if (wet) {
        if (moisture < 7) set_block_quiet(ctx, pos, with_moisture(7));
        return;
    }
    if (moisture > 0) {
        set_block_quiet(ctx, pos, with_moisture(moisture - 1));
        return;
    }
    // The crops and stems that keep it (the block tag maintains_farmland).
    const auto above = ctx.block(pos.relative(Direction::up));
    const auto state = physics::registry_state_of(above);
    const auto block = state ? registry::block_of(*state) : std::nullopt;
    const auto n = block ? registry::game_name(*block) : std::string_view{};
    static constexpr std::array<std::string_view, 10> keeps{"wheat", "carrots", "potatoes", "beetroots", "melon_stem", "pumpkin_stem",
                                                           "attached_melon_stem", "attached_pumpkin_stem", "torchflower_crop", "pitcher_crop"};
    if (std::ranges::find(keeps, n) != keeps.end()) return;
    to_dirt(ctx, pos);
}

void tick_farmland(RuleContext& ctx, BlockPos pos) {
    if (keeps_farmland(ctx.block(pos.relative(Direction::up)))) return;
    to_dirt(ctx, pos);
}

} // namespace circuit::gameplay::detail
