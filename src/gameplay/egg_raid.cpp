// SPDX-License-Identifier: AGPL-3.0-only
#include "egg_raid.hpp"
#include "ground_walk.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/rules.hpp>

// Everything here is read from the recordings of creatures/egg_hunt.
namespace circuit::gameplay::detail::egg_raid {
namespace {
using namespace contracts;
constexpr int across = 23, height = 3;
constexpr std::uint16_t first_look = 40, next_look = 21;
constexpr std::uint8_t last_step = 61;
// While it goes: the way ended, and it waits for the next try, or it lost the
// way in the air and lands first.
constexpr std::uint8_t at_end = 1, landing = 2;
constexpr std::uint16_t next_way = 40;

// The raw states of the block, so that a search compares numbers only.
struct Eggs {
    std::uint32_t first{1}, last{};
    explicit Eggs(RuleContext& ctx) {
        if (const auto id = registry::find_block(ctx.bundle().schema.content_release, "turtle_egg")) {
            const auto info = registry::block(*id);
            first = BlockState::registered(info.first_state).raw();
            last = BlockState::registered(info.first_state + info.state_count - 1).raw();
        }
    }
    [[nodiscard]] bool operator()(BlockState s) const noexcept { return s.raw() >= first && s.raw() <= last && s.is(BlockType::other); }
};

bool open_above(RuleContext& ctx, BlockPos nest) {
    return ctx.block({nest.x, nest.y + 1, nest.z}).is_air() && ctx.block({nest.x, nest.y + 2, nest.z}).is_air();
}

// The place of a step among 0, 1, -1, 2, -2 and so on.
constexpr unsigned turn_of(int step) noexcept { return step > 0 ? 2U * static_cast<unsigned>(step) - 1 : 2U * static_cast<unsigned>(-step); }

// The layers count from the floor below its feet up and down in turn, each in
// squares that grow. So a nest on the floor wins against a nearer one on a
// step. The cells are read section by section, and only sections that tick
// randomly, as eggs do.
std::optional<BlockPos> find(RuleContext& ctx, Vec3 feet) {
    const Eggs eggs(ctx);
    const auto cell = block_of(feet);
    const BlockPos base{cell.x, cell.y - 1, cell.z};
    const auto& world = ctx.world();
    const int low = std::max(base.y - height, world.min_y), high = std::min(base.y + height, world.min_y + world.height - 1);
    std::optional<BlockPos> best;
    unsigned first = ~0U;
    for (int cx = (base.x - across) >> 4; cx <= (base.x + across) >> 4; ++cx)
        for (int cz = (base.z - across) >> 4; cz <= (base.z + across) >> 4; ++cz)
            for (int sy = low >> 4; low <= high && sy <= high >> 4; ++sy) {
                const int section = sy - (world.min_y >> 4);
                if (!ctx.section_ticks_randomly({cx, cz}, section) || !ctx.section_may_hold({cx, cz}, section, eggs.first, eggs.last)) continue;
                for (int y = std::max(low, sy * 16); y <= std::min(high, sy * 16 + 15); ++y)
                    for (int z = std::max(base.z - across, cz * 16); z <= std::min(base.z + across, cz * 16 + 15); ++z)
                        for (int x = std::max(base.x - across, cx * 16); x <= std::min(base.x + across, cx * 16 + 15); ++x) {
                            const BlockPos at{x, y, z};
                            if (!eggs(ctx.block(at))) continue;
                            const int dx = x - base.x, dz = z - base.z;
                            const auto ring = static_cast<unsigned>(std::max(std::abs(dx), std::abs(dz)));
                            const auto order = turn_of(y - base.y) << 24 | ring << 16 | turn_of(dx) << 8 | turn_of(dz);
                            if (order < first && open_above(ctx, at)) {
                                first = order;
                                best = at;
                            }
                        }
            }
    return best;
}

// It cannot plan a way in the air, except in the turn of its birth.
bool steady(RuleContext& ctx, const Entity& e) {
    return e.on_ground || e.tick_count <= 1 || ctx.block(block_of(e.position)).is(BlockType::water);
}

void wait(Entity& e, std::uint16_t turns) { e.egg_visit = {{}, turns, 0, EggVisit::Stage::waiting}; }
} // namespace

void leave(Entity& e) {
    if (e.egg_visit.stage > EggVisit::Stage::waiting) wait(e, next_look);
}

std::optional<Vec3> turn(RuleContext& ctx, Entity& e) {
    using enum EggVisit::Stage;
    auto& visit = e.egg_visit;
    if (visit.stage == none) wait(e, e.kind == EntityKind::drowned && ctx.bundle().protocol == 772 ? 1 : first_look);
    if (visit.stage == waiting) {
        if (visit.turns && --visit.turns) return {};
        if (!steady(ctx, e)) return {};
        // After its first look it starts on every second turn only.
        if (e.tick_count > first_look && (e.tick_count + e.id.value) % 2) return {};
        const auto nest = ctx.game_rule("mobGriefing") ? find(ctx, e.position) : std::nullopt;
        if (!nest) {
            auto random = own_random(e);
            wait(e, static_cast<std::uint16_t>(200 + random.next_int(200)));
            keep_random(e, random);
            return {};
        }
        visit = {*nest, 0, 0, going};
    }
    const auto nest = visit.nest;
    const auto eggs = ctx.block(nest);
    if (!ctx.game_rule("mobGriefing") || !Eggs(ctx)(eggs) || !open_above(ctx, nest)) {
        leave(e);
        return {};
    }
    // It counts as there over the nest within 1.14 blocks of the middle of the
    // cell above.
    const double x = nest.x + .5 - e.position.x, y = nest.y + 1.5 - e.position.y, z = nest.z + .5 - e.position.z;
    const auto cell = block_of(e.position);
    if (cell.x != nest.x || cell.z != nest.z || x * x + y * y + z * z >= 1.14 * 1.14) {
        if (visit.stage == trampling) visit = {nest, 0, at_end, going};
        // It looks for the way again every 40 turns, which ends the last one.
        if (visit.turns == 0) {
            visit.steps = steady(ctx, e) ? 0 : landing;
            if (!visit.steps) cancel_roam(e);
        }
        visit.turns = (visit.turns + 1) % next_way;
        return Vec3{nest.x + .5, static_cast<double>(nest.y), nest.z + .5};
    }
    if (visit.stage != trampling) {
        cancel_roam(e);
        visit = {nest, 0, 0, trampling};
    }
    const auto step = visit.steps++;
    e.velocity.y = step % 2 ? .3 : -.3;
    if (step % 6 == 0) play_block_sound(ctx, nest, SoundEvent::zombie_destroy_egg, eggs, free_pitch(ctx, nest, .9f, 1.1f));
    if (step == last_step) {
        set_block(ctx, nest, blocks::air());
        play_block_sound(ctx, nest, SoundEvent::turtle_egg_break, eggs, free_pitch(ctx, nest, .9f, 1.1f));
        wait(e, next_look);
    }
    return {};
}

void walk(RuleContext& ctx, Entity& e, GroundWalker walker, float& yaw, Vec3& velocity) {
    auto& visit = e.egg_visit;
    if (visit.steps == at_end) return;
    const bool grounded = e.on_ground;
    if (!walk_middles(ctx, e, walker, {visit.nest.x, visit.nest.y + 1, visit.nest.z}, yaw, velocity) ||
        (visit.steps == landing && grounded)) visit.steps = at_end;
}

} // namespace circuit::gameplay::detail::egg_raid
