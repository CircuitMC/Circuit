// SPDX-License-Identifier: AGPL-3.0-only
#include "trial_creature.hpp"
#include "internal.hpp"
#include "block_ray.hpp"
#include "creeper.hpp"
#include "fish_spawn.hpp"
#include "monster_habitat.hpp"
#include "passive_spawn.hpp"
#include "zombie.hpp"
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <algorithm>
#include <stdexcept>

namespace circuit::gameplay::detail::trial_rules {
namespace {

std::optional<EntityKind> creature(std::string_view id) {
    for (auto kind : spawner_kinds) if (entity_kind_name(kind) == id) return kind;
    return {};
}

bool alive(const Entity& e) {
    if (e.returns) return false;
    if (e.undead_family()) return e.undead().health > 0;
    if (e.has_ground_body()) return e.hostile_mob().health > 0;
    if (e.fish_family()) return e.fish().health > 0;
    if (e.kind == EntityKind::endermite) return e.endermite().health > 0;
    return animal_species(e.kind) && !e.animal().injury.dead(e.kind);
}

bool clear_path(RuleContext& ctx, Vec3 at, BlockPos cage) {
    const auto hit = first_block(ctx, at, {cage.x + .5, cage.y + .5, cage.z + .5}, RayPurpose::item);
    return !hit || hit->block == cage;
}

std::vector<physics::Aabb> occupied(RuleContext& ctx, BlockPos pos) {
    const auto low = BlockPos{pos.x - 4, pos.y - 5, pos.z - 4};
    const auto high = BlockPos{pos.x + 4, pos.y + 5, pos.z + 4};
    std::vector<physics::Aabb> result;
    for (const auto id : ctx.entities_in_cells(low, high)) {
        const auto* body = ctx.peek_entity(id);
        if (body && (body->fish_family() || spawning::blocks_monster_spawn(*body))) result.push_back(entity_box(*body));
    }
    for (const auto& p : ctx.presences()) {
        if (p.spectator || !in_range(pos, p, 7.)) continue;
        result.push_back(player::body(p.position, ctx.player_pose(p.player)));
    }
    return result;
}

bool gear(RuleContext& ctx, Entity& actor, const Spawn& spawn) {
    if (spawn.equipment.empty()) return true;
    if (!actor.undead_family()) return false;
    auto rolled = draw(ctx, contracts::block_of(actor.position), spawn.equipment);
    if (!rolled) return false;
    auto profile = actor.undead().loadout.get();
    for (const auto& item : rolled->items) {
        const auto* worn = equipment::wearable(item.item);
        const auto slot = worn ? std::to_underlying(worn->slot) : 0;
        if (slot >= static_cast<int>(profile.equipment.size())) return false;
        profile.equipment[slot] = item;
        profile.drop_chances[slot] = spawn.drop_chance;
    }
    if (!profile.compatible(ctx.bundle().protocol) || !actor.undead().loadout.set(std::move(profile))) return false;
    rolled->commit(ctx);
    return true;
}

bool initialize(RuleContext& ctx, Entity& e, const Spawn& spawn, const std::vector<physics::Aabb>& others) {
    const bool plain = !spawn.position && !spawn.size && !spawn.no_ai && !spawn.no_gravity &&
                       !spawn.persistent && !spawn.silent && !spawn.baby;
    if (spawn.size && !e.slime_family()) return false;
    if (spawn.baby && !e.zombie_family() && !animal_species(e.kind)) return false;
    if (e.zombie_family()) e.zombie().baby = spawn.baby;
    if (e.slime_family() && spawn.size) {
        auto& slime = e.mob().slime;
        slime.size = static_cast<std::uint8_t>(*spawn.size + 1);
        e.mob().health = slime.maximum();
    }
    const auto cell = contracts::block_of(e.position);
    if (const auto species = animal_species(e.kind)) {
        if (spawn.no_ai || spawn.no_gravity || spawn.silent || !animal::grass_site(ctx, {*species, 0, e.position}, others))
            return false;
        auto& p = e.animal();
        const auto yaw = 360.f * ctx.random_float();
        if (e.kind == EntityKind::chicken) p.timers.egg_lay_time = 6000 + ctx.random_int(6000);
        if (spawn.baby) {
            // Like the child of a configured egg, it starts with the state
            // of a birth. No walking adult profile admits a negative age.
            p.activity.origin = animal::BreedOrigin::born;
            p.timers.age = -24000;
            AnimalTraits traits;
            traits.mobile = true;
            traits.yaw = yaw;
            return e.set_animal_traits(traits);
        }
        p.activity.origin = local_origin(e.kind, ctx.dimension(), e.kind == EntityKind::cow ? animal::BreedOrigin::cage_cow
                                                                                         : animal::BreedOrigin::cage_flock);
        p.activity.yaw = yaw;
        return true; // every animal persists unless its traits say otherwise
    }
    if (e.fish_family() && !(holds_water_fluid(ctx.block(cell)) && holds_water_fluid(ctx.block(cell.relative(Direction::down))) &&
                             ctx.block(cell.relative(Direction::up)).is(BlockType::water))) return false;
    const auto clear = [&] {
        const auto box = entity_box(e);
        return spawning::spawn_space(ctx, box, e.fish_family() || e.kind == EntityKind::drowned || e.kind == EntityKind::iron_golem) &&
               std::ranges::none_of(others, [&](const auto& other) { return box.intersects(other); });
    };
    if (!clear()) return false;
    const auto yaw = 360.f * ctx.random_float();
    const auto setup = [&](auto& m) {
        m.persistent = true;
        m.no_ai = spawn.no_ai;
        m.no_gravity = spawn.no_gravity;
        m.silent = spawn.silent;
        m.yaw = m.head_yaw = yaw;
    };
    if (e.undead_family()) {
        if (plain) prepare_undead(ctx, e);
        auto& z = e.undead();
        setup(z);
        z.can_pick_up_loot = false;
        if (!gear(ctx, e, spawn)) return false;
    } else if (e.has_ground_body()) {
        if (plain) prepare_hostile_mob(ctx, e);
        setup(e.hostile_mob());
        if (e.slime_family() && plain && !clear()) return false;
    } else if (e.fish_family()) {
        if (plain) prepare_fish(ctx, e, UINT32_MAX);
        setup(e.fish());
    } else if (e.kind == EntityKind::endermite && plain) {
        auto& mite = e.endermite();
        mite.yaw = mite.head_yaw = yaw;
        keep_random(e, LevelRandom(ctx.random_draws([](auto& r) { return r.next_long(); })));
    } else return false;
    return true;
}

// Resolve just the nearby identities of this cage. Suspended, removed,
// dead and transferred actors cannot occupy a live slot.
void inspect(RuleContext& ctx, BlockPos pos, Spawner& s, bool remove) {
    if (s.mobs.empty()) return;
    const auto low = BlockPos{pos.x - 48, pos.y - 48, pos.z - 48};
    const auto high = BlockPos{pos.x + 48, pos.y + 48, pos.z + 48};
    std::vector<entity::Uuid> found;
    for (auto id : ctx.entities_in_cells(low, high)) {
        const auto* e = ctx.peek_entity(id);
        if (!e || std::ranges::find(s.mobs, e->uuid) == s.mobs.end() || !alive(*e)) continue;
        const auto cell = contracts::block_of(e->position);
        const auto dx = cell.x - pos.x, dy = cell.y - pos.y, dz = cell.z - pos.z;
        if (dx*dx + dy*dy + dz*dz >= 48*48) continue;
        if (remove) {
            ctx.record(TraceKind::entity_removed, cell, id.value, std::to_underlying(RemovalReason::despawned));
            ctx.remove_entity(id);
        } else found.push_back(e->uuid);
    }
    std::erase_if(s.mobs, [&](const auto& key) { return std::ranges::find(found, key) == found.end(); });
}
} // namespace

bool nearby_player(RuleContext& ctx, BlockPos pos, const Presence& p, int radius) {
    if (!in_range(pos, p, radius)) return false;
    const auto* a = viewer(ctx, p);
    if (!a || a->game_mode == 1) return false;
    const auto pose = ctx.player_pose(p.player);
    const auto y = pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f;
    return clear_path(ctx, {p.position.x, p.position.y + y, p.position.z}, pos);
}

std::vector<BlockPos> trial_targets(RuleContext& ctx, BlockPos pos, const Spawner& s) {
    std::vector<BlockPos> result;
    if (s.mobs.empty()) return result;
    const auto low = BlockPos{pos.x - 48, pos.y - 48, pos.z - 48};
    const auto high = BlockPos{pos.x + 48, pos.y + 48, pos.z + 48};
    for (auto id : ctx.entities_in_cells(low, high)) {
        const auto* e = ctx.peek_entity(id);
        if (e && std::ranges::find(s.mobs, e->uuid) != s.mobs.end() && alive(*e))
            result.push_back(contracts::block_of(e->position));
    }
    return result;
}

void prune(RuleContext& ctx, BlockPos pos, Spawner& s, const Config& config) {
    const auto previous = s.mobs.size();
    inspect(ctx, pos, s, false);
    if (s.mobs.size() != previous) s.next = ctx.now() + static_cast<Tick>(config.interval);
}

void remove_pack(RuleContext& ctx, BlockPos pos, Spawner& s) { inspect(ctx, pos, s, true); }

bool release_mob(RuleContext& ctx, BlockPos pos, Spawner& s, const Config& cfg, bool ominous) {
    if (!s.selected || s.mobs.size() >= contracts::trial::max_players || !ctx.can_spawn_linked(1)) return false;
    const auto& spawn = *s.selected;
    const auto kind = creature(spawn.id);
    if (!kind || (*kind == EntityKind::happy_ghast && ctx.bundle().protocol != 772)) return false;
    Entity e(*kind);
    if (spawn.position) e.position = *spawn.position;
    else {
        const auto axis = [&](int origin) {
            const auto first = ctx.random_double();
            return origin + .5 + (first - ctx.random_double()) * cfg.range;
        };
        e.position = {axis(pos.x), double(pos.y + ctx.random_int(3) - 1), axis(pos.z)};
    }
    const auto cell = contracts::block_of(e.position);
    if (!contracts::within_border(cell) || !ctx.world().contains_y(cell.y) ||
        !ctx.chunk_generation(contracts::chunk_of(cell)) || !clear_path(ctx, e.position, pos)) return false;
    if (!initialize(ctx, e, spawn, occupied(ctx, cell))) return false;
    const auto id = ctx.spawn_entity(e);
    const auto* body = ctx.peek_entity(id);
    if (!body || body->uuid == entity::Uuid{}) throw std::logic_error("trial spawn has no identity");
    s.mobs.push_back(body->uuid);
    record_spawn(ctx, id, *body);
    signal(ctx, pos, 3011, ominous);
    signal(ctx, cell, 3012, ominous);
    return true;
}
} // namespace circuit::gameplay::detail::trial_rules
