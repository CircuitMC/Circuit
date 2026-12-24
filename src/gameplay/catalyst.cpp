// SPDX-License-Identifier: AGPL-3.0-only
#include "catalyst.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/sculk_spread.hpp>
#include <bit>
#include <numbers>

namespace circuit::gameplay::detail::catalysts {
namespace {
using namespace contracts;
using catalyst::spread::bit;
constexpr std::string_view sides[]{"down","up","north","south","west","east"};

BlockState blooming(BlockState s, bool flag) {
    auto props = registry::properties(s.registry_state());
    for (auto& [k, v] : props) if (k == "bloom") v = flag ? "true" : "false";
    return BlockState::registered(registry::state_of(*registry::block_of(s.registry_state()), props).value());
}

// The live tag omits the masonry allowed during world generation.
bool substrate(RuleContext& ctx, std::uint32_t block, std::string_view name) {
    if (auto* data = ctx.data(); data && data->block_tag_protocol == ctx.bundle().protocol) {
        auto tag = data->block_tags.find("minecraft:sculk_replaceable");
        if (tag != data->block_tags.end()) return std::ranges::binary_search(tag->second, block);
    }
    constexpr std::string_view plain[]{
        "stone","andesite","diorite","granite","deepslate","tuff","dirt","grass_block","coarse_dirt",
        "podzol","rooted_dirt","mycelium","mud","muddy_mangrove_roots","moss_block","pale_moss_block",
        "netherrack","basalt","blackstone","crimson_nylium","warped_nylium","terracotta","sand",
        "red_sand","gravel","soul_sand","soul_soil","calcite","smooth_basalt","clay","dripstone_block",
        "end_stone","red_sandstone","sandstone"
    };
    return std::ranges::find(plain, name) != std::end(plain) ||
           (name.ends_with("_terracotta") && !name.ends_with("_glazed_terracotta"));
}

struct Live {
    RuleContext& ctx;

    int below(int n) { return ctx.random_int(n); }

    BlockState read(BlockPos p) const {
        if (!ctx.world().contains_y(p.y) || !within_border(p)) return BlockState::unloaded_sentinel();
        return ctx.block(p);
    }

    catalyst::Cell cell(BlockPos p) const {
        const auto state = read(p);
        if (state.is_unloaded()) return {.solid = true};
        if (state.is_air()) return {.open = true};
        if (state.is(BlockType::water)) return {.open = state == blocks::water_source(), .water = true};
        const auto raw = physics::registry_state_of(state);
        if (!raw) return {.solid = true};
        const auto id = registry::block_of(*raw);
        if (!id) return {.solid = true};
        const auto name = registry::game_name(*id);
        if (name == "sculk_vein") {
            catalyst::Cell c{.vein = true};
            for (const auto& [key, value] : registry::properties(*raw)) {
                if (value != "true") continue;
                if (key == "waterlogged") c.water = true;
                else for (auto d : all_directions)
                    if (key == sides[std::to_underlying(d)]) c.faces |= bit(d);
            }
            return c;
        }
        const bool solid = std::ranges::all_of(all_directions, [&](auto d) { return registry::face_covered(*raw,d); });
        const bool open = block_replaceable(state) && name != "fire" && name != "soul_fire" && name != "lava";
        return {open, waterlogged(state), substrate(ctx,*id,name), solid, name == "sculk", false,
                name == "sculk_sensor" || name == "sculk_shrieker"};
    }

    bool place(BlockPos p, std::string_view name, unsigned mask = 0, bool wet = false) {
        const auto id = registry::find_block(ctx.bundle().schema.content_release, name);
        if (!id) return false;
        auto props = registry::properties(registry::block(*id).default_state);
        for (auto& [key, value] : props) {
            if (key == "waterlogged") value = wet ? "true" : "false";
            else if (mask) for (auto d : all_directions)
                if (key == sides[std::to_underlying(d)]) value = mask & bit(d) ? "true" : "false";
        }
        auto raw = registry::state_of(*id,props);
        return raw && set_block(ctx,p,BlockState::registered(*raw));
    }

    bool attach(BlockPos p, Direction d) {
        const auto base = read(p.relative(d));
        const auto raw = physics::registry_state_of(base);
        if (!raw || !registry::face_covered(*raw,opposite(d))) return false;
        const auto id = registry::block_of(*raw);
        if (!id || registry::game_name(*id) == "sculk" || catalyst::block(base)) return false;
        const auto here = cell(p);
        if ((!here.open && !here.vein) || (here.faces & bit(d))) return false;
        return place(p,"sculk_vein",here.faces | bit(d),here.water);
    }

    bool trim(BlockPos p, std::uint8_t keep) {
        const auto here = cell(p);
        if (!here.vein) return false;
        if (auto mask = keep & here.faces) return place(p,"sculk_vein",mask,here.water);
        return set_block(ctx,p,here.water ? blocks::water_source() : blocks::air());
    }

    bool convert(BlockPos p) {
        if (!cell(p).replaceable || !place(p,"sculk")) return false;
        sound(p);
        return true;
    }

    bool grow(BlockPos p, bool shrieker) {
        const auto here = cell(p);
        if (!here.open || !ctx.available_block_entity_order()) return false;
        return place(p,shrieker ? "sculk_shrieker" : "sculk_sensor",0,here.water);
    }

    void sound(BlockPos p) { ctx.record(TraceKind::sculk_spread,p); }
    void change(BlockPos p, int amount, std::uint8_t mask) { ctx.record(TraceKind::sculk_charge,p,amount,mask); }
};
} // namespace

bool vein(BlockState s) {
    const auto id = s.is(BlockType::other) ? registry::block_of(s.registry_state()) : std::nullopt;
    return id && registry::game_name(*id) == "sculk_vein";
}

std::optional<BlockState> mount(RuleContext& ctx, BlockPos p, BlockState empty, const contracts::PlayerUse& use) {
    const auto prev = ctx.block(p);
    // Resin and sculk both attach to full faces. Never merge different materials.
    const bool existing = same_block(prev,empty);
    if (!existing && !block_replaceable(prev)) return {};
    const auto base = existing ? prev : empty;
    const auto properties = registry::properties(base.registry_state());
    const auto attach = [&](Direction d) -> std::optional<BlockState> {
        const auto target = p.relative(d);
        if (!ctx.world().contains_y(target.y) || !within_border(target)) return {};
        const auto raw = physics::registry_state_of(ctx.block(target));
        if (!raw || !registry::face_covered(*raw, opposite(d))) return {};
        auto shape = properties;
        for (auto& [key, value] : shape) {
            if (key == sides[std::to_underlying(d)]) {
                if (value == "true") return {};
                value = "true";
            } else if (key == "waterlogged" && !existing)
                value = prev == blocks::water_source() || waterlogged(prev) ? "true" : "false";
        }
        const auto state = registry::state_of(*registry::block_of(base.registry_state()),shape);
        if (!state) return {};
        return BlockState::registered(*state);
    };
    // Touching a support prefers its face. Clicking an existing vein
    // chooses a free supported face in order of the player's view.
    if (p != use.pos) if (auto placed = attach(opposite(use.face))) return placed;
    const auto* inv = ctx.peek_player(use.player);
    const double pitch = inv && inv->avatar ? inv->avatar->pitch * std::numbers::pi / 180. : 0.;
    const double yaw = use.yaw * std::numbers::pi / 180.;
    const double x = -std::sin(yaw)*std::cos(pitch), y = -std::sin(pitch), z = std::cos(yaw)*std::cos(pitch);
    using Axis = std::pair<double,Direction>;
    const auto magnitude = [](double d) { return std::abs(d) < 1e-7 ? 0. : std::abs(d); };
    std::array order{Axis{magnitude(y), y < 0. ? Direction::down : Direction::up},
                     Axis{magnitude(x), x < 0. ? Direction::west : Direction::east},
                     Axis{magnitude(z), z < 0. ? Direction::north : Direction::south}};
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    if (auto placed = attach(use.look)) return placed;
    for (const auto& axis : order) if (auto placed = attach(axis.second)) return placed;
    for (auto i = order.rbegin(); i != order.rend(); ++i) if (auto placed = attach(opposite(i->second))) return placed;
    return {};
}

void support(RuleContext& ctx, BlockPos p, BlockState s, Direction side) {
    const auto backing = ctx.block(p.relative(side));
    if (backing.is_unloaded()) return;
    const auto raw = physics::registry_state_of(backing);
    if (raw && registry::face_covered(*raw,opposite(side))) return;
    auto props = registry::properties(s.registry_state());
    bool removed = false, kept = false, wet = false;
    for (auto& [key, value] : props) if (value == "true") {
        if (key == "waterlogged") wet = true;
        else if (key == sides[std::to_underlying(side)]) value = "false", removed = true;
        else kept = true;
    }
    if (!removed) return;
    if (!kept) set_block(ctx,p,wet ? blocks::water_source() : blocks::air());
    else set_block(ctx,p,BlockState::registered(registry::state_of(*registry::block_of(s.registry_state()),props).value()));
}

void create(RuleContext& ctx, BlockPos p) {
    ctx.create_block_entity(p,BlockType::other);
    ctx.block_entity(p)->catalyst = catalyst::Record::idle();
}

void expire(RuleContext& ctx, BlockPos p, BlockState s) {
    const auto off = blooming(s,false);
    if (s != off) set_block(ctx,p,off);
}

void tick(RuleContext& ctx, BlockPos p) {
    const auto* be = ctx.peek_block_entity(p);
    if (!be || !be->catalyst || be->catalyst->empty()) return;
    auto cursors = *be->catalyst;
    Live access{ctx};
    catalyst::advance(access,p,cursors,false,true);
    // Placement can synchronously dispatch neighbor changes.
    if (catalyst::block(ctx.block(p))) {
        auto* current = ctx.block_entity(p);
        if (current && current->catalyst)
            current->catalyst = cursors.empty() ? catalyst::Record::idle() : catalyst::Record(std::move(cursors));
    }
}

std::optional<BlockPos> nearest(RuleContext& ctx, Vec3 feet) {
    if (ctx.bundle().rules->id != portal_rules) return {};
    const auto cell = block_of(feet);
    std::optional<BlockPos> winner;
    double distance{};
    for (const auto p : ctx.vibration_listeners(cell)) {
        const auto dx = p.x - cell.x, dy = p.y - cell.y, dz = p.z - cell.z;
        if (dx*dx + dy*dy + dz*dz > 64) continue;
        const auto* be = ctx.peek_block_entity(p);
        if (!be || !be->catalyst || !catalyst::block(ctx.block(p))) continue;
        const auto x = p.x + .5 - feet.x, y = p.y + .5 - feet.y, z = p.z + .5 - feet.z;
        const double squared = x*x + y*y + z*z;
        if (!winner || squared < distance) winner = p, distance = squared;
    }
    return winner;
}

void bloom(RuleContext& ctx, BlockPos p, Vec3 feet, int reward) {
    auto* be = ctx.block_entity(p);
    const auto block = ctx.block(p);
    if (!be || !be->catalyst || !catalyst::block(block)) return;
    feet.y += .5;
    const auto source = block_of(feet);
    if (reward > 0 && be->catalyst->size() < 32 && within_border(source) &&
        source.y >= -4096 && source.y < 4096) {
        auto work = *be->catalyst;
        catalyst::seed(work,source,reward);
        be->catalyst = catalyst::Record(std::move(work));
    }
    const auto state = blooming(block,true);
    if (state != block) set_block(ctx,p,state);
    schedule(ctx,TickList::block,p,BlockType::other,8,0);
    ctx.record(TraceKind::catalyst_bloom,p,std::bit_cast<std::uint32_t>(.6f + .4f * ctx.random_float()));
}

bool absorb(RuleContext& ctx, Vec3 feet, int reward) {
    const auto at = nearest(ctx,feet);
    if (!at) return false;
    bloom(ctx,*at,feet,reward);
    return true;
}
} // namespace circuit::gameplay::detail::catalysts
