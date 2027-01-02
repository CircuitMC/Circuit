// SPDX-License-Identifier: AGPL-3.0-only
#include "farm_leisure.hpp"
#include "ground_walk.hpp"
#include "internal.hpp"
#include <circuit/gameplay/animal.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/player.hpp>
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
    const auto species = *animal_species(e.kind);
    auto size = *animal::dimensions(species, e.animal().timers.age);
    if (const auto scale = creature_size(e); scale != 1.f) {
        size.width *= scale;
        size.height *= scale;
    }
    const float usual = e.kind == EntityKind::cow ? .2f : e.kind == EntityKind::sheep ? .23f : .25f;
    const auto speed = e.saved_attributes().empty() ? usual : static_cast<float>(e.attribute(contracts::AttributeKey::movement_speed, usual));
    return {size.width, size.height, speed * factor, 16.};
}

// From the steady paces of creatures/pasture and creatures/flights.
float pace(EntityKind kind, Way way) noexcept {
    if (way == Way::stroll) return 1.f;
    if (way == Way::follow) return kind == EntityKind::cow ? 1.25f : 1.1f;
    return kind == EntityKind::cow ? 2.f : kind == EntityKind::chicken ? 1.4f : 1.25f;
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

// Grass wins against other ground, water is no goal, and one below or above a
// step too high leads as near as the way goes (creatures/strolls).
std::optional<BlockPos> place_to_go(RuleContext& ctx, const Entity& e, const PathBody& body, Draws& draws, int reach) {
    constexpr int tries = 10;
    const auto from = contracts::block_of(e.position);
    std::optional<BlockPos> other;
    for (int i = 0; i < tries; ++i) {
        auto at = from;
        at.x += static_cast<int>(draws.below(2 * static_cast<unsigned>(reach) + 1)) - reach;
        at.z += static_cast<int>(draws.below(2 * static_cast<unsigned>(reach) + 1)) - reach;
        const auto spot = ground(ctx, body, at);
        if (!spot || *spot == from || holds_water_fluid(ctx.block(*spot))) continue;
        const BlockPos below{spot->x, spot->y - 1, spot->z};
        const auto floor = ctx.world().contains_y(below.y) ? ctx.block(below) : blocks::air();
        if (grassy(floor)) return spot;
        if (holds_water_fluid(floor)) continue;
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
    auto& l = next.leisure;
    l.stop();
    l.way = way;
    l.goal = goal;
    l.left = turns;
}
} // namespace

bool frightens(contracts::TraceKind kind, std::uint32_t source) noexcept {
    using contracts::TraceKind;
    using contracts::animal_arrow_event::Environment;
    if (kind != TraceKind::animal_environment_hurt) return true; // fire, lava, magic and withering
    switch (contracts::animal_arrow_event::environment(source)) {
    case Environment::cactus: case Environment::freeze: case Environment::hot_floor: case Environment::in_fire:
    case Environment::lightning_bolt: return true;
    case Environment::named: break;
    default: return false;
    }
    constexpr std::string_view causes[]{
        "arrow", "dragon_breath", "explosion", "fireball", "fireworks", "indirect_magic", "mob_attack", "mob_projectile", "player_attack",
        "mace_smash", "player_explosion", "sonic_boom", "sting", "thrown", "trident", "unattributed_fireball", "wind_charge", "wither_skull"};
    constexpr std::string_view space = "minecraft:";
    const auto type = player::damage_type(static_cast<Harm>(source >> 24));
    return type.starts_with(space) && std::ranges::find(causes, type.substr(space.size())) != std::end(causes);
}

void frighten(const contracts::VersionBundle& bundle, AnimalPayload& a) noexcept {
    if (bundle.rules && bundle.rules->id == contracts::portal_rules && (a.activity.walking() || a.activity.origin == animal::BreedOrigin::born))
        a.leisure.panic = AnimalLeisure::panic_turns;
}

void attend(RuleContext& ctx, const Entity& e, AnimalLeisure& l) {
    // Each looks around in one of eight turns, so that animals nobody is near
    // cost next to nothing.
    constexpr std::uint8_t often = 8;
    if ((ctx.now() + e.id.value) % often) return;
    if (ctx.nearest_player(e.position, 32.)) l.company = AnimalLeisure::company_turns;
    else l.company -= std::min(l.company, often);
}

bool advance(RuleContext& ctx, Entity& self, AnimalPayload& next, bool deciding) {
    constexpr std::uint8_t pause = 10;
    constexpr int stroll_reach = 10, flight_reach = 5;
    auto& l = next.leisure;
    const bool young = next.timers.age < 0, frightened = l.panic;
    if (frightened) --l.panic;
    if (l.left) --l.left;
    const auto before = l.way;
    if (frightened && deciding && l.way != Way::flight) {
        // Two of three choices lead somewhere (creatures/flights: the next
        // leg begins 2 or 3 turns after the last one in 64 of 100 cases, and
        // two turns later in 68 of 100 of the others).
        Draws draws(self, ctx.now());
        if (draws.below(3))
            if (const auto goal = place_to_go(ctx, self, path_body(ctx, self, walker(self, 1.f)), draws, flight_reach))
                begin(self, next, Way::flight, *goal, AnimalLeisure::walk_turns);
    }
    if (young && deciding && !frightened && (l.way == Way::none || l.way == Way::follow) && !l.left) {
        // It looks again every ten turns while it is on its way, and walks on
        // to where the adult was when it has come near.
        if (const auto* adult = missed_adult(ctx, self)) {
            const auto step = l.step;
            const bool under_way = l.under_way;
            begin(self, next, Way::follow, contracts::block_of(adult->position), pause);
            l.step = step;
            l.under_way = under_way;
        }
    }
    if (l.way == Way::none) {
        constexpr unsigned chance = 60;
        // None of 864 recorded animals took a step in its first two turns
        // (creatures/strolls).
        constexpr std::uint32_t settling = 2;
        if (self.tick_count < settling || !deciding || frightened || !self.on_ground || next.timers.grazing) return false;
        if (!l.company && self.tick_count >= AnimalLeisure::company_turns && !kept(self)) return false;
        Draws draws(self, ctx.now());
        if (draws.below(chance)) return false;
        const auto goal = place_to_go(ctx, self, path_body(ctx, self, walker(self, 1.f)), draws, stroll_reach);
        if (!goal) return false;
        begin(self, next, Way::stroll, *goal, AnimalLeisure::walk_turns);
    }
    std::optional<BlockPos> step;
    if (l.under_way) step = l.step;
    if ((l.way != Way::follow && !l.left) || !ctx.chunk_generation(contracts::chunk_of(l.goal)) ||
        !walk_cells(ctx, self, walker(self, pace(self.kind, l.way)), l.goal, step, true, next.activity.yaw, self.velocity)) {
        // One that found no way to its adult looks again a little later.
        const bool lost = l.way == Way::follow && before != Way::follow;
        l.stop();
        if (lost) l.left = pause;
        return false;
    }
    l.under_way = step.has_value();
    l.step = step.value_or(BlockPos{});
    return true;
}

} // namespace circuit::gameplay::detail::leisure
