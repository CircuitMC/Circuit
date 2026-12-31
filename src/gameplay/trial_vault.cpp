// SPDX-License-Identifier: AGPL-3.0-only
#include "trial_rules.hpp"
#include "cake.hpp"
#include "internal.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/spawn_eggs.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::trial_rules {
namespace {
using contracts::ErrorCode;
using contracts::PlayerUse;
using contracts::trial::Record;
using Mode = trial_cell::Phase;
using Type = trial_cell::Kind;

void debit(RuleContext& ctx, const PlayerUse& use, std::uint8_t count) {
    if (!use.survival) return;
    auto& inv = ctx.player(use.player);
    auto& slot = inv.slots[use.slot];
    if (slot.count == count) slot = {};
    else slot.count = static_cast<std::uint8_t>(slot.count - count);
    record_slot(ctx, inv, use.slot);
}

Plan set_egg(RuleContext& ctx, const PlayerUse& use, BlockState state, const ItemStack& held, const Spawner& prior) {
    auto species = spawn_egg_kind(held.item);
    if (!species) return std::unexpected(ErrorCode::not_usable);
    const auto type = EggData::component(ctx.bundle().protocol);
    if (type && std::ranges::any_of(held.components.added(), [&](const auto& f) { return f.type == *type; })) {
        const auto* game = ctx.data();
        if (!game || !game->egg_data_of || held.components.protocol() != ctx.bundle().protocol)
            return std::unexpected(ErrorCode::unsupported);
        const auto extra = game->egg_data_of(held.components);
        if (!extra) return std::unexpected(ErrorCode::not_usable);
        species = extra->kind;
    }
    const auto id = entity_kind_name(*species);
    if (!id.starts_with("minecraft:")) return std::unexpected(ErrorCode::unsupported);
    Spawner next;
    next.radius = prior.radius;
    next.cooldown = prior.cooldown;
    const auto replace = [&](const Profile& origin, Profile& profile) {
        const auto* cfg = resolve(ctx.data(), origin);
        if (!cfg) return false;
        auto& updated = profile.emplace<Config>(*cfg);
        Spawn body;
        body.id = id;
        updated.potentials = {{std::move(body), 1}};
        return true;
    };
    if (!replace(prior.normal, next.normal) || !replace(prior.ominous, next.ominous))
        return std::unexpected(ErrorCode::unsupported);
    const auto reset = trial_cell::update(state, Mode::inactive, false);
    return [&ctx, use, reset, data = Record(std::move(next))] {
        apply(ctx, use.pos, reset, data, true);
        vibration::block(ctx, vibration::Event::block_change, use.pos, use.player);
        debit(ctx, use, 1);
    };
}

void connect(RuleContext& ctx, BlockPos pos, Vault& v, double radius) {
    v.connected.clear();
    for (const auto& entry : ctx.presences()) {
        if (!in_range(pos, entry, radius) || !viewer(ctx, entry) ||
            std::ranges::find(v.rewarded, entry.player) != v.rewarded.end()) continue;
        v.connected.push_back(entry.player);
        if (v.connected.size() == contracts::trial::max_players) return;
    }
}

Plan unlock(RuleContext& ctx, const PlayerUse& use, const PlayerInventory& inv, BlockState state, const Vault& v) {
    const auto mode = trial_cell::read(state);
    if (mode.phase != Mode::active || v.key.empty()) return std::unexpected(ErrorCode::not_usable);
    const auto& held = inv.slots[use.slot];
    const bool bad_key = !held.same_kind(v.key) || held.count < v.key.count;
    if (bad_key || std::ranges::find(v.rewarded, use.player) != v.rewarded.end()) {
        if (v.last_failure && (ctx.now() < *v.last_failure || ctx.now() - *v.last_failure < 15)) return [] {};
        auto failed = v;
        failed.last_failure = ctx.now();
        return [&ctx, pos = use.pos, bad_key, data = Record(std::move(failed))] {
            sound(ctx, pos, bad_key ? Sound::bad_key : Sound::rewarded);
            ctx.block_entity(pos)->trial = data;
        };
    }
    auto reward = draw(ctx, use.pos, v.loot, &*inv.avatar);
    if (!reward || reward->items.empty()) return std::unexpected(ErrorCode::not_usable);
    if (ctx.now() > INT64_MAX - 14) return std::unexpected(ErrorCode::counter_overflow);
    auto next = v;
    if (next.rewarded.size() == contracts::trial::max_players) next.rewarded.erase(next.rewarded.begin());
    next.rewarded.push_back(use.player);
    next.pending = std::move(reward->items);
    next.total = static_cast<std::int32_t>(next.pending.size());
    next.display = next.pending.back();
    next.resumes = ctx.now() + 14;
    connect(ctx, use.pos, next, next.deactivation);
    BlockEntity candidate{};
    candidate.kind = BlockType::other;
    candidate.trial = Record(std::move(next));
    if (!candidate.valid_trial() || !candidate.bound_protocol(ctx.bundle().protocol))
        return std::unexpected(ErrorCode::unsupported);
    const auto unlocking = trial_cell::update(state, Mode::unlocking, mode.ominous);
    return [&ctx, use, unlocking, reward = std::move(*reward), data = std::move(candidate.trial)] {
        reward.commit(ctx);
        sound(ctx, use.pos, Sound::unlock);
        apply(ctx, use.pos, unlocking, data, true);
        debit(ctx, use, data.vault()->key.count);
    };
}

void preview(RuleContext& ctx, BlockPos pos, Vault& v) {
    if (v.key.empty()) { v.display = {}; return; }
    auto picked = draw(ctx, pos, v.preview.empty() ? v.loot : v.preview);
    if (!picked) { v.display = {}; return; }
    picked->commit(ctx);
    if (picked->items.empty()) { v.display = {}; return; }
    const auto index = ctx.random_int(static_cast<int>(picked->items.size()));
    v.display = picked->items[static_cast<std::size_t>(index)];
}
} // namespace

Plan interact(RuleContext& ctx, const PlayerUse& use, const PlayerInventory& inv, BlockState state) {
    if (!(use.reach & 1) || use.cooling || !cake::active(ctx, use, inv)) return std::unexpected(ErrorCode::not_usable);
    const auto* be = ctx.peek_block_entity(use.pos);
    const auto& held = inv.slots[use.slot];
    if (held.empty() || use.sneaking || !be || !be->trial || !trial_cell::matches(state, be->trial))
        return std::unexpected(ErrorCode::not_usable);
    if (be->trial.vault() && !use.trial_egg_only) return unlock(ctx, use, inv, state, *be->trial.vault());
    if (be->trial.spawner() && !use.vault_key_only) return set_egg(ctx, use, state, held, *be->trial.spawner());
    return std::unexpected(ErrorCode::not_usable);
}

void tick_vault(RuleContext& ctx, BlockPos pos, BlockState state) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->trial.vault()) return;
    const auto before = be->trial;
    const auto& old = *before.vault();
    const auto now = ctx.now();
    const auto mode = trial_cell::read(state);
    const bool rotate = mode.phase == Mode::active && now % 20 == 0;
    if ((now < old.resumes && !rotate) || now > INT64_MAX - 20) return;
    auto next = old;
    auto phase = mode.phase;
    if (rotate) preview(ctx, pos, next);
    if (now >= old.resumes) {
        next.resumes = now + 20;
        if (phase == Mode::unlocking) {
            sound(ctx, pos, Sound::vault_open);
            phase = Mode::ejecting;
        } else if (phase == Mode::ejecting && !next.pending.empty()) {
            if (!ctx.can_spawn_linked(1)) return;
            const auto at = static_cast<int>(next.pending.size());
            const auto progress = next.total <= 1 ? 1.f :
                std::clamp(static_cast<float>(next.total - at) / static_cast<float>(next.total - 1), 0.f, 1.f);
            emit(ctx, pos, next.pending.back());
            next.pending.pop_back();
            next.display = next.pending.empty() ? ItemStack{} : next.pending.back();
            signal(ctx, pos, 3017, 0);
            sound(ctx, pos, Sound::vault_eject, .8f + .4f * progress);
        } else {
            const bool closing = phase == Mode::ejecting;
            if (closing) {
                sound(ctx, pos, Sound::vault_close);
                next.total = 0;
            }
            connect(ctx, pos, next, phase == Mode::inactive ? next.activation : next.deactivation);
            phase = next.connected.empty() ? Mode::inactive : Mode::active;
            if (phase != mode.phase) {
                if (phase == Mode::active) preview(ctx, pos, next);
                else next.display = {};
                signal(ctx, pos, phase == Mode::active ? 3015 : 3016, mode.ominous);
            }
        }
    }
    // The display is a second copy in the saved record. After one
    // ejection the next copy can exceed the component budget even
    // though the original reservation fit. Keep the payout intact.
    if (!next.display.components.empty() && next.display != old.display && !Record(next).valid(ctx.bundle().protocol))
        next.display = {};
    const bool visible = next.display != old.display || next.connected != old.connected;
    const auto block = phase == mode.phase ? state : trial_cell::update(state, phase, mode.ominous);
    if (block != state || next != old) apply(ctx, pos, block, Record(std::move(next)), visible);
}

} // namespace circuit::gameplay::detail::trial_rules
