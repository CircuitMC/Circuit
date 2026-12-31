// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/loot.hpp>
#include <circuit/gameplay/loot_choices.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>

namespace circuit::gameplay::loot {
namespace {
struct Unresolved {};

// Draw privately until the whole break has resolved. In particular, a pack
// that exceeds the work or output limit cannot advance a saved sequence.
struct Draw {
    const BreakContext& ctx;
    RandomSequence named{ctx.random ? *ctx.random : RandomSequence{}};
    LevelRandom level{ctx.level_random ? *ctx.level_random : LevelRandom{}};
    int budget{65536};

    void spend() {
        if (--budget < 0) throw Unresolved{};
    }
    int next_int(int bound) {
        spend();
        if (ctx.random) return named.next_int(bound);
        if (ctx.level_random) return level.next_int(bound);
        throw Unresolved{};
    }
    float next_float() {
        spend();
        if (ctx.random) return named.next_float();
        if (ctx.level_random) return level.next_float();
        throw Unresolved{};
    }
    long enchantment(std::uint32_t id) const {
        return ctx.tool.empty() || !ctx.enchantment_level ? 0 : std::clamp(ctx.enchantment_level(id), 0L, 255L);
    }
    bool survives() {
        return ctx.explosion_radius <= 1.f || next_float() <= 1.f / ctx.explosion_radius;
    }
};

// As for reward tables, integer bounds are rounded first. A uniform
// provider with just one possible value needs no draw.
float number(const Number& n, Draw& d, bool whole = true) {
    const auto value = [whole](float x) { return whole ? std::floor(x + .5f) : x; };
    switch (n.kind) {
    case Number::Kind::constant: return value(n.value);
    case Number::Kind::uniform: {
        const auto lo = value(n.min), hi = value(n.max);
        if (hi <= lo) return lo;
        if (whole) return lo + d.next_int(static_cast<int>(hi - lo) + 1);
        return lo + d.next_float() * (hi - lo);
    }
    case Number::Kind::binomial: {
        int count = 0;
        for (long i = 0; i < n.n; ++i)
            if (d.next_float() < static_cast<float>(n.p)) ++count;
        return static_cast<float>(count);
    }
    }
    return 0;
}

bool test(const Condition& c, Draw& d);
bool all(const std::vector<Condition>& cs, Draw& d) {
    return std::ranges::all_of(cs, [&](const Condition& c) { return test(c, d); });
}

bool test(const Condition& c, Draw& d) {
    d.spend();
    const auto& ctx = d.ctx;
    switch (c.kind) {
    case Condition::Kind::survives_explosion: return d.survives();
    case Condition::Kind::block_state:
        if (c.other_block) return false;
        for (const auto& p : c.properties) {
            const auto it = std::ranges::find(ctx.properties, p.name, &std::pair<std::string, std::string>::first);
            if (it == ctx.properties.end()) return false;
            if (p.exact && it->second != *p.exact) return false;
            if (p.min || p.max) {
                long v{};
                const auto [end, error] = std::from_chars(it->second.data(), it->second.data() + it->second.size(), v);
                if (error != std::errc{} || end != it->second.data() + it->second.size() ||
                    (p.min && v < *p.min) || (p.max && v > *p.max)) return false;
            }
        }
        return true;
    case Condition::Kind::tool:
        if (!c.items.empty() && (ctx.tool.empty() || std::ranges::find(c.items, ctx.tool.item) == c.items.end())) return false;
        for (const auto& e : c.enchantments) {
            const long level = d.enchantment(e.id);
            if (level < e.min || level > e.max) return false;
        }
        return true;
    case Condition::Kind::any_of: return std::ranges::any_of(c.children, [&](const Condition& x) { return test(x, d); });
    case Condition::Kind::all_of: return all(c.children, d);
    case Condition::Kind::inverted: return !c.children.empty() && !test(c.children.front(), d);
    case Condition::Kind::random_chance: return d.next_float() < static_cast<float>(c.chance);
    case Condition::Kind::table_bonus: {
        const auto level = static_cast<std::size_t>(d.enchantment(c.bonus_enchantment));
        return d.next_float() < static_cast<float>(c.chances[std::min(level, c.chances.size() - 1)]);
    }
    case Condition::Kind::location: return ctx.location && ctx.location(c);
    case Condition::Kind::breaker: return ctx.by_entity;
    }
    return false;
}

// Functions of a pack can multiply a count, and rolls repeat it.
constexpr long max_count = 1L << 20;
constexpr std::size_t max_stacks = 4096;

void apply(const std::vector<Function>& fs, long& count, Draw& d) {
    for (const auto& f : fs) {
        d.spend();
        if (!all(f.conditions, d)) continue;
        switch (f.kind) {
        case Function::Kind::set_count: {
            const long n = static_cast<long>(number(f.count, d));
            count = f.add ? count + n : n;
            break;
        }
        case Function::Kind::limit_count:
            if (f.min) count = std::max(count, *f.min);
            if (f.max) count = std::min(count, *f.max);
            break;
        case Function::Kind::explosion_decay:
            if (d.ctx.explosion_radius > 1.f) {
                long kept = 0;
                for (long i = 0; i < count; ++i) kept += d.survives();
                count = kept;
            }
            break;
        case Function::Kind::ore_bonus: {
            // Fortune multiplies by 1 + max(0, an int below level + 2, less 1)
            // (minecraft.wiki "Loot table"); nothing is drawn at level 0.
            const long level = d.enchantment(f.enchantment);
            if (level > 0) count *= std::max(0, d.next_int(static_cast<int>(level + 2)) - 1) + 1;
            break;
        }
        case Function::Kind::uniform_bonus:
            // Drawn at level 0 too (loot_many).
            count += d.next_int(static_cast<int>(f.multiplier * d.enchantment(f.enchantment) + 1));
            break;
        case Function::Kind::binomial_bonus:
            for (long i = 0, n = d.enchantment(f.enchantment) + f.extra; i < n; ++i)
                if (d.next_float() < static_cast<float>(f.probability)) ++count;
            break;
        }
        count = std::clamp(count, -max_count, max_count);
    }
}

} // namespace

std::optional<std::vector<contracts::ItemStack>> drops(const Table& table, const BreakContext& ctx) {
    if (!(std::abs(ctx.luck) <= 1024.f)) return std::nullopt;
    if (table.program) {
        if (!ctx.data) return std::nullopt;
        auto env = ctx.reward ? *ctx.reward : RewardContext{};
        env.tool = &ctx.tool;
        env.luck = ctx.luck;
        env.block_drop = true;
        env.by_entity = ctx.by_entity;
        env.explosion_radius = ctx.explosion_radius;
        RewardRandom rng;
        if (ctx.random) rng.named = *ctx.random;
        else if (ctx.level_random) rng.level = *ctx.level_random;
        auto result = table.program->roll(*ctx.data, rng, env);
        if (!result || (!ctx.random && !ctx.level_random && rng.level.draws())) return std::nullopt;
        if (ctx.random) *ctx.random = *rng.named;
        else if (ctx.level_random) *ctx.level_random = rng.level;
        return result;
    }
    std::vector<contracts::ItemStack> out;
    Draw d{ctx};
    Choices<Entry, Unresolved> choices;
    try {
        for (const auto& pool : table.pools) {
            if (!all(pool.conditions, d)) continue;
            const auto base = number(pool.rolls, d);
            const auto rolls = base + std::floor(number(pool.bonus_rolls, d, false) * ctx.luck);
            if (rolls > 1024) return std::nullopt;
            for (int roll = 0; roll < rolls; ++roll) {
                d.spend();
                const auto* chosen = choices.pick(pool.entries, ctx.luck, d, [&](const Entry& e) {
                    d.spend();
                    return all(e.conditions, d);
                });
                if (!chosen || chosen->kind != Entry::Kind::item) continue;
                contracts::ItemStack stack{chosen->item, 1};
                long count = 1;
                apply(chosen->functions, count, d);
                apply(pool.functions, count, d);
                apply(table.functions, count, d);
                // Stacks above the item's limit split, as the target version
                // splits them; one of none drops as it is.
                const long limit = std::max<long>(1, items::max_stack(stack.item));
                do {
                    if (out.size() == max_stacks) return std::nullopt;
                    const long n = std::clamp(count, 0L, limit);
                    stack.count = static_cast<std::uint8_t>(n);
                    out.push_back(stack);
                    count -= n;
                } while (count > 0);
            }
        }
    } catch (const Unresolved&) {
        return std::nullopt;
    }
    if (ctx.random) *ctx.random = d.named;
    else if (ctx.level_random) *ctx.level_random = d.level;
    return out;
}

} // namespace circuit::gameplay::loot
