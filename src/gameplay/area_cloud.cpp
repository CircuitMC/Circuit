// SPDX-License-Identifier: AGPL-3.0-only
#include "area_cloud.hpp"
#include "body_candidates.hpp"
#include "cow_breeding.hpp"
#include "internal.hpp"
#include "splash.hpp"
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <stdexcept>
#include <tuple>

namespace circuit::gameplay::detail {
namespace {

struct Contact {
    CloudVictim identity;
    contracts::Vec3 feet;
};

auto section_order(const Contact& target) {
    const auto p = contracts::block_of(target.feet);
    const auto& key = target.identity;
    // The section iteration order is shared with entity forces. Entity
    // IDs order bodies in the section. Players have separate stable keys.
    return std::tuple{p.x >> 4, static_cast<std::uint32_t>(p.z >> 4) & 0x3fffffU,
                      static_cast<std::uint32_t>(p.y >> 4) & 0xfffffU, !key.player, key.high, key.low};
}

std::vector<Contact> contacts(RuleContext& ctx, const Entity& cloud) {
    const auto center = cloud.position;
    const auto radius = cloud.area_cloud().radius;
    const auto intersects = [&](const physics::Aabb& body) {
        return body.max_y > center.y && body.min_y < center.y + .5;
    };
    std::vector<Contact> result;
    // The radius tests feet, but even the top of a four-block ghast
    // can overlap the cloud. Larger variable bodies need the wide search.
    const auto ids = body_candidates(ctx, contracts::block_of({center.x - radius, center.y - 4., center.z - radius}),
                                     contracts::block_of({center.x + radius, center.y + .5, center.z + radius}));
    for (const auto id : ids) {
        const auto* body = ctx.peek_entity(id);
        if (body && animal::accepts_arrow(*body) && intersects(entity_box(*body)))
            result.push_back({{0, id.value, 0, false}, body->position});
    }
    for (const auto& p : ctx.presences()) {
        if (p.spectator) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar) continue;
        const auto& a = *inv->avatar;
        if (a.living.dead || a.game_mode == 3 || a.awaiting_credits || a.dimension != ctx.dimension() ||
            a.position != p.position) continue;
        const auto pose = ctx.player_pose(p.player);
        const auto height = a.sleeping_at ? .2f : static_cast<float>(player::body({}, pose).max_y);
        if (intersects(physics::box_at(p.position, .6f, height)))
            result.push_back({{p.player.hi, p.player.lo, 0, true}, p.position});
    }
    std::ranges::sort(result, {}, section_order);
    return result;
}

GameData::SplashEffects dose(const AreaCloudPayload& cloud, bool modern) {
    GameData::SplashEffects result;
    if (cloud.dragon_breath()) {
        // Instant Damage II at the ordinary half-strength cloud dose.
        result.effects.emplace_back(6, effects::Level{1, 1});
        return result;
    }
    for (const auto& effect : cloud.effects) {
        auto top = effect.levels.front();
        if (modern && top.duration > 0)
            top.duration = std::max(1, static_cast<int>(static_cast<float>(top.duration) * .25f));
        result.effects.emplace_back(effect.id, top);
    }
    return result;
}

bool apply_cloud(RuleContext& ctx, Entity& source) {
    auto& cloud = source.area_cloud();
    std::erase_if(cloud.victims, [&](auto v) { return v.until <= cloud.age; });
    GameData::SplashEffects contents;
    if (cloud.lingering()) {
        const auto& saved = cloud.potion.read();
        auto resolved = potion_dose(ctx.data(), saved.potion, true);
        if (!resolved || resolved->cloud_item != saved.potion || (resolved->color | 0xff000000U) != saved.color)
            return false;
        contents = std::move(*resolved);
    } else contents = dose(cloud, ctx.bundle().protocol == 772);
    const auto previous = cloud.victims.size();
    const auto order = [](const CloudVictim& a, const CloudVictim& b) {
        return std::tie(a.player, a.high, a.low) < std::tie(b.player, b.high, b.low);
    };
    for (auto target : contacts(ctx, source)) {
        // A potion or creeper cloud shrinks immediately after each accepted contact.
        // All bodies in a dragon cloud share the radius at the start of the pass.
        const auto dx = target.feet.x - source.position.x;
        const auto dz = target.feet.z - source.position.z;
        if (dx * dx + dz * dz > static_cast<double>(cloud.radius) * cloud.radius) continue;
        auto& key = target.identity;
        if (cloud.dragon_breath()) {
            const auto first = cloud.victims.begin();
            if (std::binary_search(first, first + previous, key, order)) continue;
            if (cloud.victims.size() == UINT16_MAX) throw std::overflow_error("dragon breath contact limit");
        } else if (std::ranges::any_of(cloud.victims, [&](const auto& v) {
                       return v.player == key.player && v.high == key.high && v.low == key.low;
                   })) continue;
        if (key.player) {
            splash_player(ctx, {key.high, key.low}, source, .5, contents);
        } else if (!cloud_body_effects(ctx, source, {key.low}, contents)) {
            continue;
        }
        if (!cloud.dragon_breath()) cloud.radius += AreaCloudPayload::on_use;
        if (cloud.radius < .5f && !cloud.dragon_breath()) return false;
        key.until = static_cast<std::uint16_t>(cloud.age + AreaCloudPayload::cooldown);
        cloud.victims.push_back(key);
    }
    if (cloud.dragon_breath() && cloud.victims.size() > previous)
        std::ranges::sort(cloud.victims, order);
    return true;
}

} // namespace

void emit_creeper_cloud(RuleContext& ctx, const Entity& source) {
    if (source.animal_effects().empty()) return;
    if (!ctx.can_spawn_linked(1)) throw std::overflow_error("no identity for a creeper cloud");
    Entity cloud{EntityKind::area_effect_cloud};
    cloud.position = source.position;
    cloud.last_tick = ctx.now();
    cloud.seeded = true;
    cloud.own_random = source.own_random;
    for (const auto& e : source.animal_effects())
        cloud.area_cloud().effects.push_back({e.id, {e.levels.front()}});
    const auto id = ctx.spawn_entity(cloud);
    record_spawn(ctx, id, cloud);
}

void run_area_cloud(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    auto& cloud = e.area_cloud();
    if (++cloud.age < cloud.wait_ticks()) return;
    if (cloud.dragon_mode == DragonCloud::impact) cloud.radius += 4.f / 600.f;
    else if (cloud.lingering()) cloud.radius += AreaCloudPayload::potion_decay;
    else if (!cloud.dragon_breath()) cloud.radius += AreaCloudPayload::decay;
    if (cloud.age < cloud.lifetime() && (cloud.dragon_mode == DragonCloud::perched || cloud.radius >= .5f)) {
        if (cloud.age % AreaCloudPayload::interval) return;
        // An instant effect can produce drops and invalidate e.
        Entity current = e;
        if (apply_cloud(ctx, current)) {
            ctx.entity(id)->area_cloud() = std::move(current.area_cloud());
            return;
        }
    }
    const auto pos = contracts::block_of(ctx.peek_entity(id)->position);
    ctx.record(TraceKind::entity_removed, pos, id.value, static_cast<std::uint64_t>(RemovalReason::despawned));
    ctx.remove_entity(id);
}

} // namespace circuit::gameplay::detail
