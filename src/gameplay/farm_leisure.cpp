// SPDX-License-Identifier: AGPL-3.0-only
#include "farm_leisure.hpp"
#include "ground_walk.hpp"
#include "internal.hpp"
#include <circuit/gameplay/animal.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::leisure {
namespace {
using contracts::BlockPos;
using contracts::Vec3;
using Way = AnimalLeisure::Way;

// Draws of this animal and tick alone: its own stream decides about eggs,
// wool and young ones and is left as it is.
class Draws {
public:
    Draws(const Entity& e, contracts::Tick now)
        : state_(e.uuid.high ^ (e.uuid.low * 0x9e3779b97f4a7c15ULL) ^ (e.id.value << 32) ^ (now * 0xd1342543de82ef95ULL)) {}
    std::uint32_t below(std::uint32_t n) {
        auto z = state_ += 0x9e3779b97f4a7c15ULL;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z ^= z >> 31;
        return static_cast<std::uint32_t>(((z >> 32) * n) >> 32);
    }

private:
    std::uint64_t state_;
};

double apart(Vec3 a, Vec3 b) noexcept {
    const double x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x * x + y * y + z * z;
}

GroundWalker walker(const Entity& e, float factor) {
    const auto size = *animal::dimensions(*animal_species(e.kind), e.animal().timers.age);
    const float speed = e.kind == EntityKind::cow ? .2f : e.kind == EntityKind::sheep ? .23f : .25f;
    return {size.width, size.height, speed * factor, 16.};
}

// Only a complete record or a name tag tells that an animal is kept; the walk
// command of the calibrated scenes does not.
bool kept(const Entity& e) noexcept {
    const auto traits = e.animal_traits();
    return e.animal_display().persistent || (traits.mobile && traits.persistent);
}

bool grassy(BlockState state) {
    if (!state.is(BlockType::other)) return false;
    const auto block = registry::block_of(state.registry_state());
    return block && registry::game_name(*block) == "grass_block";
}

// The ground of a column within seven blocks up or down.
std::optional<BlockPos> ground(RuleContext& ctx, const PathBody& body, BlockPos at) {
    constexpr int reach = 7;
    if (!contracts::within_border(at) || !ctx.chunk_generation(contracts::chunk_of(at))) return {};
    const int way = ctx.world().contains_y(at.y) && path_cell(ctx.block(at), ctx.bundle()).inside == PathMatter::solid ? 1 : -1;
    for (int i = 0; i <= reach; ++i, at.y += way) {
        if (!ctx.world().contains_y(at.y)) return {};
        if (foothold(ctx, body, at)) return at;
    }
    return {};
}

std::optional<BlockPos> place_to_go(RuleContext& ctx, const Entity& e, const PathBody& body, Draws& draws) {
    constexpr int reach = 10, tries = 10;
    const auto from = contracts::block_of(e.position);
    std::optional<BlockPos> other;
    for (int i = 0; i < tries; ++i) {
        auto at = from;
        at.x += static_cast<int>(draws.below(2 * reach + 1)) - reach;
        at.z += static_cast<int>(draws.below(2 * reach + 1)) - reach;
        const auto spot = ground(ctx, body, at);
        if (!spot || *spot == from) continue;
        if (ctx.world().contains_y(spot->y - 1) && grassy(ctx.block({spot->x, spot->y - 1, spot->z}))) return spot;
        if (!other) other = spot;
    }
    return other;
}

// The nearest adult, if none of them is within three blocks.
const Entity* missed_adult(RuleContext& ctx, const Entity& self) {
    const auto at = contracts::block_of(self.position);
    const auto search = [&](int reach) {
        const Entity* best{};
        for (const auto key : ctx.entities_in_cells({at.x - reach, at.y - std::min(reach, 4), at.z - reach},
                                                    {at.x + reach, at.y + std::min(reach, 4), at.z + reach})) {
            const auto* other = key == self.id ? nullptr : ctx.peek_entity(key);
            if (!other || other->kind != self.kind || other->returns || other->animal().timers.age < 0 || other->animal().injury.dead(other->kind)) continue;
            if (!best || apart(other->position, self.position) < apart(best->position, self.position)) best = other;
        }
        return best;
    };
    constexpr double close = 9.;
    // Most young ones stand beside an adult, so the small search ends it.
    if (const auto* best = search(3); best && apart(best->position, self.position) < close) return nullptr;
    const auto* best = search(8);
    return best && apart(best->position, self.position) >= close ? best : nullptr;
}

// An animal from a birth, an egg or a cage has no facing of its own before its
// first step.
void begin(const Entity& self, AnimalPayload& next, Way way, BlockPos goal, std::uint8_t turns) {
    if (!next.activity.walking()) {
        next.activity.origin = self.kind == EntityKind::cow ? animal::BreedOrigin::walking_born : animal::BreedOrigin::flock_born;
        if (const auto traits = self.animal_traits(); traits.angles()) next.activity.yaw = traits.steering_yaw();
        else if (next.activity.yaw < 0) next.activity.yaw += 360.f;
    }
    next.leisure.way = way;
    next.leisure.goal = goal;
    next.leisure.left = turns;
    next.leisure.heading = 0;
}
} // namespace

void attend(RuleContext& ctx, const Entity& e, AnimalLeisure& l) {
    constexpr double near = 32. * 32.;
    if (std::ranges::any_of(ctx.presences(), [&](const Presence& p) { return !p.spectator && apart(p.position, e.position) < near; }))
        l.company = AnimalLeisure::company_turns;
    else if (l.company) --l.company;
}

bool advance(RuleContext& ctx, Entity& self, AnimalPayload& next, bool deciding) {
    constexpr std::uint8_t pause = 10;
    auto& l = next.leisure;
    const bool young = next.timers.age < 0;
    if (l.left) --l.left;
    if (young && deciding && l.way != Way::stroll && !l.left) {
        // It looks again every ten turns while it is on its way, and walks on
        // to where the adult was when it has come near.
        if (const auto* adult = missed_adult(ctx, self)) {
            const auto heading = l.heading;
            begin(self, next, Way::follow, contracts::block_of(adult->position), pause);
            l.heading = heading;
        }
    }
    if (l.way == Way::none) {
        constexpr unsigned chance = 60;
        if (!deciding || !self.on_ground || next.timers.grazing) return false;
        if (!l.company && self.tick_count >= AnimalLeisure::company_turns && !kept(self)) return false;
        Draws draws(self, ctx.now());
        if (draws.below(chance)) return false;
        const auto goal = place_to_go(ctx, self, path_body(ctx, self, walker(self, 1.f)), draws);
        if (!goal) return false;
        begin(self, next, Way::stroll, *goal, AnimalLeisure::walk_turns);
    }
    const auto here = contracts::block_of(self.position);
    const bool arrived = l.way == Way::follow && std::abs(l.goal.x - here.x) + std::abs(l.goal.z - here.z) <= 1;
    const float factor = l.way == Way::stroll ? 1.f : self.kind == EntityKind::cow ? 1.25f : 1.1f;
    if (arrived || (l.way == Way::stroll && !l.left) || !ctx.chunk_generation(contracts::chunk_of(l.goal)) ||
        !steer_ground(ctx, self, walker(self, factor), l.goal, l.heading, next.activity.yaw, self.velocity)) {
        const bool lost = l.way == Way::follow && !arrived;
        l.stop();
        if (lost) l.left = pause;
        return false;
    }
    return true;
}

} // namespace circuit::gameplay::detail::leisure
