// SPDX-License-Identifier: AGPL-3.0-only
#include "village_food.hpp"
#include "village_site.hpp"
#include "internal.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::village {
using namespace contracts;
namespace {
int value(std::uint16_t item) {
    if (item == items::bread) return 4;
    return item == items::potato || item == items::carrot || item == items::beetroot ? 1 : 0;
}

std::string_view crop(std::uint16_t item) {
    if (item == items::wheat_seeds) return "wheat";
    if (item == items::beetroot_seeds) return "beetroots";
    if (item == items::carrot) return "carrots";
    if (item == items::potato) return "potatoes";
    if (item == items::torchflower_seeds) return "torchflower_crop";
    if (item == items::pitcher_pod) return "pitcher_crop";
    return {};
}

bool accepts(const VillageState& v, std::uint16_t item) {
    return value(item) || item == items::wheat || item == items::wheat_seeds ||
           item == items::beetroot_seeds || item == items::torchflower_seeds ||
           item == items::pitcher_pod || (v.profile.data.job == Profession::farmer && item == items::bone_meal);
}

int count(const VillageState& v, std::uint16_t item) {
    int n{};
    for (const auto& stack : v.inventory) if (stack.item == item) n += stack.count;
    return n;
}

void consume(VillageState& v, std::uint16_t item, int n) {
    for (auto& stack : v.inventory) if (stack.item == item) {
        const int used = std::min<int>(n, stack.count);
        stack.count = static_cast<std::uint8_t>(stack.count - used);
        n -= used;
        if (!n) break;
    }
    std::erase_if(v.inventory, [](const auto& s) { return s.empty(); });
}

ItemStack add(VillageState& v, ItemStack stack) {
    const int maximum = items::max_stack(stack);
    for (auto& slot : v.inventory) {
        if (!slot.same_kind(stack) || slot.count >= maximum) continue;
        const auto n = std::min<int>(maximum-slot.count, stack.count);
        slot.count = static_cast<std::uint8_t>(slot.count+n);
        stack.count = static_cast<std::uint8_t>(stack.count-n);
        if (!stack.count) return {};
    }
    while (v.inventory.size() < 8 && stack.count && maximum > 0) {
        auto next = stack;
        next.count = static_cast<std::uint8_t>(std::min<int>(stack.count, maximum));
        v.inventory.push_back(next);
        stack.count -= next.count;
    }
    return stack.count ? stack : ItemStack{};
}

bool mature(BlockState state) {
    const auto name = site_name(state);
    const auto end = name == "wheat" || name == "carrots" || name == "potatoes" ? "7" :
                     name == "beetroots" ? "3" : "";
    if (!*end) return false;
    for (const auto& [key, val] : registry::properties(*physics::registry_state_of(state)))
        if (key == "age") return val == end;
    return false;
}

void plant(RuleContext& ctx, BlockPos p, VillageState& v) {
    if (!ctx.block(p).is_air() || !is_farmland(ctx.block(p.relative(Direction::down)))) return;
    for (const auto& slot : v.inventory) {
        const auto name = crop(slot.item);
        if (name.empty()) continue;
        const auto block = registry::find_block(ctx.bundle().schema.content_release, name);
        if (!block) continue;
        const auto item = slot.item;
        set_block(ctx, p, BlockState::registered(registry::block(*block).default_state));
        consume(v, item, 1);
        break;
    }
}

} // namespace

int provisions(const VillageState& v) {
    int n = v.food;
    for (const auto& slot : v.inventory) n += slot.count * value(slot.item);
    return n;
}

void eat(VillageState& v) {
    if (provisions(v) < 12) return;
    for (auto& slot : v.inventory) {
        const int points = value(slot.item);
        while (points && slot.count && v.food < 12) {
            --slot.count;
            v.food = static_cast<std::uint8_t>(v.food + points);
        }
    }
    std::erase_if(v.inventory, [](const auto& s) { return s.empty(); });
    v.food -= 12;
}

void share(RuleContext& ctx, Entity& from, const Entity& to) {
    if (!ctx.can_spawn_linked(1)) return;
    auto& v = from.edit_resident();
    const bool farmer = v.profile.data.job == Profession::farmer;
    const bool hungry = provisions(to.resident()) < 12 && provisions(v) >= 24;
    const bool wheat = to.resident().profile.data.job == Profession::farmer && count(v, items::wheat) > 32;
    if (!hungry && !wheat && !farmer) return;
    for (auto& slot : v.inventory) {
        if (!(wheat && slot.item == items::wheat) &&
            !((hungry || (farmer && provisions(v) >= 24)) && value(slot.item))) continue;
        const auto maximum = items::max_stack(slot);
        const int amount = slot.count > maximum / 2 ? slot.count / 2 :
                           slot.count > 24 ? slot.count - 24 : 0;
        if (!amount) continue;
        auto gift = slot;
        gift.count = static_cast<std::uint8_t>(amount);
        slot.count -= gift.count;
        const Vec3 point{from.position.x, from.position.y + 1.32, from.position.z};
        const auto dx = to.position.x - point.x, dz = to.position.z - point.z;
        const auto length = std::max(.001, std::hypot(dx, dz));
        spawn_dropped(ctx, block_of(point), point, {.3*dx/length, .1, .3*dz/length}, gift, 10);
        return;
    }
}

void collect(RuleContext& ctx, Entity& e) {
    if (!e.resident().can_pick_up || !ctx.game_rule("mobGriefing")) return;
    const auto box = entity_box(e).inflate(1., 0., 1.);
    for (auto id : entities_intersecting(ctx, box)) {
        const auto* item = ctx.peek_entity(id);
        if (!item || item->kind != EntityKind::item || item->item().pickup_delay ||
            !accepts(e.resident(), item->item().stack.item)) continue;
        const auto before = item->item().stack;
        const auto rest = add(e.edit_resident(), before);
        if (rest.count == before.count) continue;
        const auto cell = block_of(item->position);
        ctx.record(TraceKind::resident_collect, cell, id.value, e.id.value, before.count - rest.count);
        if (rest.empty()) {
            ctx.record(TraceKind::entity_removed, cell, id.value, std::to_underlying(RemovalReason::picked_up));
            ctx.remove_entity(id);
        } else {
            ctx.entity(id)->item().stack = rest;
            ctx.record(TraceKind::entity_stack_changed, cell, id.value, pack_stack(before), pack_stack(rest));
        }
    }
}

void bake(RuleContext& ctx, Entity& e) {
    auto& v = e.edit_resident();
    if (v.profile.data.job != Profession::farmer || count(v, items::bread) > 36) return;
    const auto n = std::min(3, count(v, items::wheat) / 3);
    if (!n || !ctx.can_spawn_linked(1)) return;
    consume(v, items::wheat, n*3);
    const auto extra = add(v, {items::bread, static_cast<std::uint8_t>(n)});
    if (!extra.empty()) spawn_dropped(ctx, block_of(e.position), e.position, {}, extra, 10);
}

std::optional<Vec3> tend(RuleContext& ctx, Entity& e) {
    if (e.resident().profile.data.job != Profession::farmer || !ctx.game_rule("mobGriefing")) return {};
    auto& v = e.edit_resident();
    const auto origin = block_of(e.position);
    const bool seeds = std::ranges::any_of(v.inventory, [](const auto& slot) { return !crop(slot.item).empty(); });
    std::optional<BlockPos> best;
    int distance = 100;
    for (int dx = -3; dx <= 3; ++dx) for (int dz = -3; dz <= 3; ++dz) for (int dy = -1; dy <= 1; ++dy) {
        const int d = dx*dx + dy*dy + dz*dz;
        if (d >= distance) continue;
        const BlockPos p{origin.x+dx, origin.y+dy, origin.z+dz};
        const auto state = ctx.block(p);
        if (state.is_unloaded() || !(state.is_air() ? seeds && is_farmland(ctx.block(p.relative(Direction::down))) :
                                     mature(state))) continue;
        distance = d;
        best = p;
    }
    if (!best) return {};
    const auto p = *best;
    if (distance > 2) return Vec3{p.x+.5, double(p.y), p.z+.5};
    const auto old = ctx.block(p);
    if (!old.is_air()) {
        ctx.record(TraceKind::level_event, p, 2001, old.raw());
        set_block(ctx, p, blocks::air());
        if (ctx.game_rule("doTileDrops")) drop_items(ctx, p, old, {}, true);
    }
    plant(ctx, p, v);
    return {};
}
} // namespace circuit::gameplay::detail::village
