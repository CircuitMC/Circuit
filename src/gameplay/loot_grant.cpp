// SPDX-License-Identifier: AGPL-3.0-only
#include "explorer_chart.hpp"
#include "loot_grant.hpp"
#include "internal.hpp"
#include "item_wear.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/actor_items.hpp>
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <algorithm>
#include <limits>
#include <map>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using contracts::ErrorCode;
using contracts::LootGrant;
using contracts::PlayerKey;
using Mode = LootGrant::Mode;
using contracts::TraceKind;

struct Batch {
    struct Stream {
        SequenceIdHash hash;
        RandomSequence next;
    };
    std::map<std::string, Stream> streams;
    LevelRandom level;
    std::vector<ItemStack> stacks;
    unsigned overflow{};
    LootCharts charts;

    bool collect(RuleContext& ctx, const LootGrant& c, const PlayerAvatar* source, BlockPos pos) {
        level = ctx.preview_level_random();
        if (c.mine) {
            MineRoll roll;
            auto result = preview_mine(ctx, *c.mine, roll);
            if (!result || result->size() > 4096) return false;
            std::size_t bytes{};
            for (const auto& stack : *result) {
                bytes += stack.components.value_bytes();
                if (bytes > 2u << 20 || !item_wear::fits(stack, ctx.bundle().protocol)) return false;
            }
            stacks = std::move(*result);
            if (roll.named) streams.emplace(roll.table->sequence, Stream{roll.table->sequence_hash, *roll.named});
            else if (roll.table) level = roll.level;
            return true;
        }
        const auto* own = static_cast<const RewardTable*>(c.own.get());
        if (c.tables.empty() && !own) return true;
        const auto* data = ctx.data();
        if (!data) return false;
        const auto sky = ctx.sky();
        const auto strength = [&](std::string_view name) {
            const auto amp = living::amplifier(source->living, *effects::id(name));
            return amp ? 1 + *amp : 0;
        };
        RewardContext environment;
        if (source) {
            const auto key = c.executor ? PlayerKey{c.executor->high, c.executor->low} : c.source;
            const auto& profile = ctx.peek_player(key)->profile;
            environment.subject.type = "minecraft:player";
            environment.subject.player = key;
            environment.subject.holder = profile.command_name;
            environment.subject.burning = source->living.fire_ticks > 0;
        }
        environment.queries.score = [&ctx](std::string_view holder, std::string_view objective) -> std::optional<std::int32_t> {
            const auto* board = ctx.active_scores();
            if (!board) return {};
            const auto found = board->objectives().find(objective);
            if (found == board->objectives().end()) return {};
            const auto score = found->second.scores.find(holder);
            return score == found->second.scores.end() ? std::nullopt : std::optional{score->second};
        };
        if (c.mode == Mode::reward) environment.luck = static_cast<float>(strength("luck") - strength("unluck"));
        environment.day_time = sky.day_time;
        environment.raining = sky.raining;
        environment.thundering = sky.thundering;
        environment.biome = ctx.biome_at(pos);
        environment.dimension = ctx.dimension();
        charts.bind(environment, ctx, pos);
        std::size_t bytes = 0;
        for (std::size_t i = 0; i < c.tables.size() + (own ? 1 : 0); ++i) {
            const RewardTable* chosen = own;
            if (i < c.tables.size()) {
                const auto it = data->reward_tables.find(c.tables[i]);
                if (it == data->reward_tables.end() || !it->second) return false;
                chosen = it->second.get();
            }
            const auto& table = *chosen;
            const auto& key = table.sequence();
            RewardRandom rng{level};
            if (!key.empty()) {
                auto cursor = streams.find(key);
                if (cursor == streams.end()) {
                    const auto state = ctx.preview_random_sequence(key, table.sequence_hash());
                    if (!state) return false;
                    cursor = streams.emplace(key, Stream{table.sequence_hash(), *state}).first;
                }
                rng.named = cursor->second.next;
            }
            auto result = table.roll(*data, rng, environment);
            if (!result || stacks.size() + result->size() > 4096) return false;
            if (key.empty()) level = rng.level;
            else streams.at(key).next = *rng.named;
            for (auto& stack : *result) {
                bytes += stack.components.value_bytes();
                if (bytes > 2u << 20 || !item_wear::fits(stack, ctx.bundle().protocol)) return false;
                stacks.push_back(std::move(stack));
            }
        }
        return true;
    }

    void commit_sequences(RuleContext& ctx) const {
        if (level.draws() != ctx.preview_level_random().draws()) {
            ctx.random_draws([&](LevelRandom& state) { state = level; return true; });
        }
        for (const auto& [key, stream] : streams) ctx.random_sequence(key, stream.hash) = stream.next;
    }
};

struct Counts {
    std::uint64_t stacks{}, items{};
    ItemStack first{};
    void accept(const ItemStack& stack, int amount) {
        if (amount <= 0) return;
        if (!stacks) {
            first = stack;
            first.count = static_cast<std::uint8_t>(amount);
        }
        ++stacks;
        items += static_cast<unsigned>(amount);
    }
};

void drop(RuleContext& ctx, Vec3 at, ItemStack item, std::optional<PlayerKey> owner) {
    Entity entity;
    entity.position = at;
    entity.last_tick = ctx.now();
    entity.item().stack = std::move(item);
    entity.item().pickup_delay = owner ? 0 : 10;
    if (owner && !entity.set_item_owner(owner)) throw std::logic_error("invalid reward recipient");
    entity.velocity = ctx.random_draws([](LevelRandom& random) {
        return Vec3{random.next_double() * 0.2 - 0.1, 0.2, random.next_double() * 0.2 - 0.1};
    });
    const auto id = ctx.spawn_entity(entity);
    record_spawn(ctx, id, entity);
}

void distribute(RuleContext* ctx, const Batch& batch, BlockPos at, std::vector<ItemStack>& slots, Counts& counts) {
    for (const auto& stack : batch.stacks) {
        bool matched{};
        auto rest = stack;
        for (std::size_t i = 0; i < slots.size() && !rest.empty(); ++i) {
            auto& slot = slots[i];
            if (!slot.empty() && !slot.same_kind(rest)) continue;
            matched = true;
            const auto before = slot;
            const auto n = std::min<int>(items::max_stack(rest) - slot.count, rest.count);
            if (n <= 0) continue;
            if (slot.empty()) slot = rest;
            slot.count = static_cast<std::uint8_t>(before.count + n);
            rest.count -= static_cast<std::uint8_t>(n);
            if (ctx) ctx->record(TraceKind::inventory_changed, at, i, contracts::pack_stack(before), contracts::pack_stack(slot));
        }
        // Even a full matching slot counts the original stack. An
        // incompatible full container succeeds with no accepted stacks.
        if (matched) counts.accept(stack, stack.count);
    }
}

void deliver(RuleContext& ctx, const Batch& batch, PlayerKey recipient, bool reward, Counts& counts) {
    auto& inventory = ctx.player(recipient);
    const auto& a = *inventory.avatar;
    const auto selected = static_cast<std::uint8_t>(contracts::hotbar_first + a.held);
    for (const auto& stack : batch.stacks) {
        const auto rest = add_to_player(ctx, inventory, stack, selected);
        if (reward && !rest.empty()) drop(ctx, a.position, rest, recipient);
        // A player keeps a partial insertion, but only a complete
        // stack contributes to the command result.
        if (reward || rest.empty()) counts.accept(stack, stack.count);
    }
}

contracts::Result<LootPlan> replace(RuleContext& ctx, const LootGrant::Slots& slots, Batch batch,
                                     BlockPos origin, std::size_t budget) {
    // irep has one rolled stack. The longer range in the chest minecart
    // already has empty trailing slots. Never infer what to erase from it.
    const auto width = slots.count.value_or(1);
    if (!width || batch.stacks.size() != 1) return std::unexpected(ErrorCode::unsupported);
    if (width > budget / slots.targets.size()) return std::unexpected(ErrorCode::capacity_exceeded);
    for (const auto& target : slots.targets) {
        if (!target.id.value) return std::unexpected(ErrorCode::unsupported);
        const CommandActorLevel scope(ctx, target.level);
        const auto* body = operation::find_body(ctx, target);
        if (!body) return std::unexpected(ErrorCode::not_usable);
        if (width > 1) {
            if (body->kind != EntityKind::minecart) return std::unexpected(ErrorCode::unsupported);
            for (std::uint32_t i = 1; i < width; ++i) {
                const auto prior = actor_item(*body, static_cast<int>(slots.first + i));
                if (!prior || !prior->empty()) return std::unexpected(ErrorCode::unsupported);
            }
        }
    }
    const auto& stack = batch.stacks.front();
    auto plan = operation::replace_item(ctx, {slots.targets, slots.first, stack});
    if (!plan || !plan->success || std::cmp_not_equal(plan->value, slots.targets.size()))
        return std::unexpected(ErrorCode::unsupported);
    const auto count = width * static_cast<std::uint32_t>(slots.targets.size());
    return LootPlan{count, count, count == 1 ? stack : ItemStack{},
        [&ctx, origin, count, batch = std::move(batch), apply = std::move(plan->apply), n = slots.targets.size()] {
            batch.charts.publish(ctx);
            batch.commit_sequences(ctx);
            apply();
            const auto& item = batch.stacks.front();
            ctx.record(TraceKind::loot_granted, origin, count, batch.stacks.size(), n * item.count);
            if (count == 1) ctx.attach_loot(item);
        }};
}
} // namespace

contracts::Result<LootPlan> prepare_loot(RuleContext& ctx, const LootGrant& c, std::optional<BlockPos> origin,
                                          std::size_t budget) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !c.valid(origin.has_value()))
        return std::unexpected(ErrorCode::invalid_argument);
    const auto* player = c.source == PlayerKey{} ? nullptr : ctx.peek_player(c.source);
    if (c.executor) {
        const CommandActorLevel scope(ctx, c.executor->level);
        if (c.executor->id.value) {
            if (!operation::find_body(ctx, *c.executor)) return std::unexpected(ErrorCode::not_usable);
        } else {
            player = operation::find_user(ctx, *c.executor);
            if (!player) return std::unexpected(ErrorCode::not_usable);
        }
    }
    if (c.mine) {
        if (!ctx.data() || c.mine->tool != ItemStack{items::diamond_pickaxe, 1})
            return std::unexpected(ErrorCode::unsupported);
        if (!in_world(ctx.world(), c.mine->pos)) return std::unexpected(ErrorCode::out_of_bounds);
        if (!ctx.chunk_generation(contracts::chunk_of(c.mine->pos))) return std::unexpected(ErrorCode::unloaded_chunk);
    }
    if (c.source != PlayerKey{} && (!player || !player->avatar || player->avatar->held > 8 ||
        (!origin && player->avatar->dimension != ctx.dimension()) ||
        (c.mode != Mode::reward && !origin && !ctx.presence_of(c.source))))
        return std::unexpected(ErrorCode::not_usable);
    const auto* source = player ? &*player->avatar : nullptr;
    const auto from = origin ? *origin : contracts::block_of(source->position);
    auto target = from;
    if (c.mode == Mode::spawn || c.mode == Mode::insert) target = contracts::block_of(c.destination);
    // Only a container has to lie inside the build limits.
    if (c.mode == Mode::insert ? !in_world(ctx.world(), target) :
        !contracts::within_border(target) || !entity_level(ctx, target.y)) return std::unexpected(ErrorCode::out_of_bounds);
    if (!ctx.chunk_generation(contracts::chunk_of(target))) return std::unexpected(ErrorCode::unloaded_chunk);
    if (c.mode == Mode::give) {
        for (const auto key : c.recipients) {
            const auto* inv = ctx.peek_player(key);
            if (!inv || !inv->avatar || inv->avatar->held > 8 || inv->avatar->dimension != ctx.dimension() ||
                !ctx.presence_of(key)) return std::unexpected(ErrorCode::not_usable);
        }
    } else if (c.mode == Mode::insert) {
        const auto* box = ctx.peek_block_entity(target);
        if (!box || (box->kind != BlockType::chest && box->kind != BlockType::barrel) || !ctx.block(target).is(box->kind) ||
            box->slots.size() != 27) return std::unexpected(ErrorCode::not_a_container);
        if (box->loot && (!box->valid_loot() || !can_open_loot(ctx.data(), box->loot)))
            return std::unexpected(ErrorCode::unsupported);
    }

    Batch batch;
    if (!batch.collect(ctx, c, source, from)) return std::unexpected(ErrorCode::unsupported);
    if (c.slots) return replace(ctx, *c.slots, std::move(batch), from, budget);
    const auto work = std::max<std::size_t>(batch.stacks.size(), 1) * std::max<std::size_t>(c.recipients.size(), 1);
    if (work > budget) return std::unexpected(ErrorCode::capacity_exceeded);
    // Preview distribution against the same private roll. Callbacks must
    // be valid before either a named sequence or a live slot advances.
    Counts preview;
    if (c.mode == Mode::reward) {
        auto copy = *player;
        const auto selected = static_cast<std::uint8_t>(contracts::hotbar_first + source->held);
        for (const auto& stack : batch.stacks)
            if (!add_unrecorded(copy, stack, selected).empty()) ++batch.overflow;
    } else if (c.mode == Mode::spawn) {
        batch.overflow = static_cast<unsigned>(batch.stacks.size());
        preview.stacks = batch.overflow;
        if (preview.stacks == 1) preview.first = batch.stacks.front();
    } else if (origin && c.mode == Mode::give) {
        for (const auto key : c.recipients) {
            auto copy = *ctx.peek_player(key);
            const auto selected = static_cast<std::uint8_t>(contracts::hotbar_first + copy.avatar->held);
            for (const auto& stack : batch.stacks) {
                const auto rest = add_unrecorded(copy, stack, selected);
                if (rest.empty()) preview.accept(stack, stack.count);
            }
        }
    } else if (origin && c.mode == Mode::insert) {
        const auto* box = ctx.peek_block_entity(target);
        LootCharts charts;
        RewardContext env;
        if (box->loot) charts.bind(env, ctx, target, batch.charts.count());
        const auto stream = batch.streams.find(box->loot ? shared_sequence(ctx.data(), box->loot) : std::string{});
        auto slots = box->loot ? charts.open(ctx, box->loot, box->slots.size(), env,
                                             stream == batch.streams.end() ? nullptr : &stream->second.next) : box->slots;
        distribute(nullptr, batch, target, slots, preview);
    }
    if (batch.overflow && (!ctx.final_ids() || !ctx.can_spawn_linked(batch.overflow)))
        return std::unexpected(ErrorCode::not_usable);
    const auto accepted = static_cast<std::uint32_t>(preview.stacks);
    return LootPlan{work, accepted, accepted == 1 ? preview.first : ItemStack{},
        [&ctx, c, target, batch = std::move(batch), origin, accepted] {
        batch.charts.publish(ctx);
        batch.commit_sequences(ctx);
        Counts counts;
        switch (c.mode) {
        case Mode::replace_entity: throw std::logic_error("unplanned loot replacement");
        case Mode::reward: deliver(ctx, batch, c.source, true, counts); break;
        case Mode::give:
            for (const auto key : c.recipients) deliver(ctx, batch, key, false, counts);
            break;
        case Mode::spawn:
            for (const auto& stack : batch.stacks) {
                drop(ctx, c.destination, stack, {});
                counts.accept(stack, stack.count);
            }
            break;
        case Mode::insert:
            open_bonus(ctx, target);
            distribute(&ctx, batch, target, ctx.block_entity(target)->slots, counts);
            if (counts.stacks) container_changed(ctx, target);
            break;
        }
        if (origin && counts.stacks != accepted) throw std::logic_error("loot distribution changed after preview");
        ctx.record(TraceKind::loot_granted, target, counts.stacks, batch.stacks.size(), counts.items);
        if (counts.stacks == 1) ctx.attach_loot(std::move(counts.first));
    }};
}

contracts::Result<std::function<void()>> plan_loot_grant(RuleContext& ctx, const LootGrant& c) {
    auto plan = prepare_loot(ctx, c, {}, std::numeric_limits<std::size_t>::max());
    if (!plan) return std::unexpected(plan.error());
    return std::move(plan->apply);
}
} // namespace circuit::gameplay::detail
