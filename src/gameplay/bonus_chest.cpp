// SPDX-License-Identifier: AGPL-3.0-only
#include "explorer_chart.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <span>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace circuit::gameplay {
namespace {
constexpr int chest_size = 27;
}

bool has_bonus_loot(const GameData* data) noexcept {
    if (!data || data->bonus_chest.empty() || data->bonus_chest.size() > chest_size) return false;
    int remaining = chest_size;
    for (const auto& pool : data->bonus_chest) {
        if (pool.rolls <= 0 || pool.rolls > remaining || pool.entries.empty() || pool.entries.size() > 256) return false;
        remaining -= pool.rolls;
        for (const auto& e : pool.entries)
            if (e.weight <= 0 || e.weight > 65535 || e.min_count <= 0 || e.min_count > e.max_count ||
                e.max_count > items::max_stack(e.item)) return false;
    }
    return true;
}

namespace {
std::optional<std::vector<ItemStack>> named_drops(const GameData* data, const DeferredLoot& loot, RewardRandom& rng,
                                                   const RewardContext* origin = nullptr) {
    if (!data || loot.table != DeferredLoot::Table::named) return {};
    const auto it = data->reward_tables.find(loot.key);
    if (it == data->reward_tables.end() || !it->second) return {};
    return origin ? it->second->roll(*data, rng, *origin) : it->second->roll(*data, rng, {});
}
} // namespace

bool can_open_loot(const GameData* data, const DeferredLoot& loot) {
    if (loot.table == DeferredLoot::Table::spawn_bonus_chest) return loot.key.empty() && has_bonus_loot(data);
    return can_open_vehicle(data, loot);
}

bool can_open_vehicle(const GameData* data, const DeferredLoot& loot) {
    RewardRandom draws{LevelRandom(loot.seed)};
    return named_drops(data, loot, draws).has_value();
}

namespace detail {

std::vector<ItemStack> bonus_contents(const GameData* data, const DeferredLoot& loot, std::size_t capacity,
                                      const RewardContext* origin) {
    if (!loot.seed) throw std::invalid_argument("missing private loot seed");
    RewardRandom draws{LevelRandom(loot.seed)};
    return reward_contents(data, loot, capacity, draws, origin);
}

std::vector<ItemStack> reward_contents(const GameData* data, const DeferredLoot& loot, std::size_t capacity,
                                       RewardRandom& draws, const RewardContext* origin) {
    if ((capacity != 1 && capacity != 5 && capacity != 9 && capacity != chest_size) ||
        (loot.table == DeferredLoot::Table::spawn_bonus_chest && capacity != chest_size))
        throw std::invalid_argument("invalid loot container size");
    const auto between = [&](int lo, int hi) { return lo == hi ? lo : lo + draws.next_int(hi - lo + 1); };
    const auto shuffle = [&](auto& values) {
        for (int n = static_cast<int>(values.size()); n > 1; --n)
            std::swap(values[n - 1], values[draws.next_int(n)]);
    };
    std::vector<ItemStack> ready, parts;
    ready.reserve(capacity);
    parts.reserve(capacity);
    if (loot.table == DeferredLoot::Table::named) {
        auto drops = named_drops(data, loot, draws, origin);
        // A table that is gone, or that asks for something that cannot be
        // made, leaves the container empty as on the official servers.
        if (!drops) {
            if (origin && origin->discard_treasure_maps) origin->discard_treasure_maps();
            return std::vector<ItemStack>(capacity);
        }
        for (auto& stack : *drops) (stack.count > 1 ? parts : ready).push_back(std::move(stack));
    } else {
        if (!has_bonus_loot(data)) return std::vector<ItemStack>(capacity);
        for (const auto& pool : data->bonus_chest) {
            int total = 0;
            for (const auto& entry : pool.entries) total += entry.weight;
            for (int i = 0; i < pool.rolls; ++i) {
                int weight = pool.entries.size() == 1 ? 0 : draws.next_int(total);
                for (const auto& entry : pool.entries) {
                    if ((weight -= entry.weight) >= 0) continue;
                    const int count = between(entry.min_count, entry.max_count);
                    (count > 1 ? parts : ready).push_back({entry.item, static_cast<std::uint8_t>(count)});
                    break;
                }
            }
        }
    }
    // A short inventory has its own shuffle and split order. Trimming
    // an already rolled chest would both lose stacks and use more draws.
    std::vector<int> slots(capacity);
    std::iota(slots.begin(), slots.end(), 0);
    shuffle(slots);
    // Spreading loot across the remaining slots consumes the same
    // sequence as the weighted draws. Each split adds exactly one stack.
    const auto place = [&](ItemStack s) {
        (s.count > 1 && draws.next_boolean() ? parts : ready).push_back(s);
    };
    while (!parts.empty() && ready.size() + parts.size() < capacity) {
        const auto index = between(0, static_cast<int>(parts.size()) - 1);
        auto stack = parts[index];
        parts.erase(parts.begin() + index);
        const auto amount = static_cast<std::uint8_t>(between(1, stack.count / 2));
        stack.count -= amount;
        place(stack);
        stack.count = amount;
        place(stack);
    }
    ready.insert(ready.end(), parts.begin(), parts.end());
    shuffle(ready);
    std::vector<ItemStack> contents(capacity);
    auto n = capacity;
    for (auto& stack : ready) {
        if (!n) break;
        contents[slots[--n]] = std::move(stack);
    }
    return contents;
}

std::string shared_sequence(const GameData* data, const DeferredLoot& loot) {
    if (!data) return {};
    const auto it = data->reward_tables.find(std::string(loot.id()));
    if (it != data->reward_tables.end() && it->second) return it->second->sequence();
    return loot.table == DeferredLoot::Table::spawn_bonus_chest ? std::string(DeferredLoot::bonus_name) : std::string{};
}

void open_bonus(RuleContext& ctx, BlockPos pos) {
    const auto* current = ctx.peek_block_entity(pos);
    if (!current || !current->loot) return;
    LootCharts charts;
    RewardContext env;
    charts.bind(env, ctx, pos);
    auto slots = charts.open(ctx, current->loot, current->slots.size(), env);
    charts.publish(ctx);
    auto* target = ctx.block_entity(pos);
    target->slots = std::move(slots);
    target->loot = {};
}

} // namespace detail
} // namespace circuit::gameplay
