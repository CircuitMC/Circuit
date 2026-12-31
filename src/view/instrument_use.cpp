// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include "../server/instrument_argument.hpp"
#include "../server/server_data.hpp"
#include <circuit/contracts/instrument.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace circuit::view {
namespace {
using contracts::ItemStack;
using Sound = server::Wire::PlayerSound;

std::string item_key(const ItemStack& stack) {
    const auto* item = gameplay::items::info(stack.item);
    return item ? std::string(item->name) : std::string{};
}
} // namespace

std::string ItemCooldown::key(const ItemStack& stack) {
    auto custom = contracts::use_cooldown(stack.components);
    if (custom && !custom->group.empty()) return std::move(custom->group);
    return item_key(stack);
}

std::optional<ItemCooldown> ItemCooldown::for_use(const ItemStack& stack) {
    if (stack.empty()) return {};
    if (auto custom = contracts::use_cooldown(stack.components)) {
        const auto ticks = custom->seconds * 20.f;
        return ItemCooldown{custom->group.empty() ? item_key(stack) : std::move(custom->group),
                            ticks >= static_cast<float>(INT32_MAX) ? INT32_MAX : static_cast<std::int32_t>(ticks)};
    }
    const auto seconds = server::instrument_argument::cooldown_seconds(stack.item);
    if (seconds > 0 && !contracts::removes_use_cooldown(stack.components))
        return ItemCooldown{item_key(stack), static_cast<std::int32_t>(seconds * 20.f)};
    return {};
}

bool ItemCooldowns::blocks(const ItemStack& stack) const {
    if ((running_.empty() && pending_.empty()) || stack.empty()) return false;
    const auto group = ItemCooldown::key(stack);
    const auto timer = running_.find(group);
    if (timer != running_.end() && std::bit_cast<std::int32_t>(timer->second - turn_) > 0) return true;
    return std::ranges::any_of(pending_, [&](const auto& entry) {
        return entry.second.ticks > 0 && entry.second.group == group;
    });
}

void ItemCooldowns::reserve(std::uint64_t admission, const ItemStack& stack, ItemCooldown::Trigger trigger) {
    if (auto timer = ItemCooldown::for_use(stack)) {
        timer->trigger = trigger;
        pending_.emplace(admission, std::move(*timer));
    }
}

std::optional<ItemCooldown> ItemCooldowns::resolve(std::uint64_t admission) {
    if (pending_.empty()) return {};
    auto node = pending_.extract(admission);
    if (node.empty()) return {};
    return std::move(node.mapped());
}

void ItemCooldowns::start(net::ConnId id, ItemCooldown timer, const server::Wire& wire, net::Outbox& out) {
    // An item may name any group. Beyond the limit a use has no cooldown,
    // for the client either.
    if (running_.size() >= max_groups && !running_.contains(timer.group)) return;
    out.send(id, wire.cooldown(timer.group, timer.ticks));
    running_.insert_or_assign(std::move(timer.group), turn_ + static_cast<std::uint32_t>(timer.ticks));
}

void ItemCooldowns::advance(net::ConnId id, const server::Wire& wire, net::Outbox& out) {
    const auto now = std::bit_cast<std::int32_t>(++turn_);
    for (auto it = running_.begin(); it != running_.end();) {
        if (std::bit_cast<std::int32_t>(it->second) > now) ++it;
        else {
            out.send(id, wire.cooldown(it->first, 0));
            it = running_.erase(it);
        }
    }
}

void Sessions::spyglass_sound(const Player& p, bool opening, net::Outbox& out) {
    auto ids = nearby(p.position, 16, p.dimension);
    std::erase(ids, p.id);
    if (ids.empty()) return;
    const auto sound = opening ? Sound::spyglass_start : Sound::spyglass_stop;
    out.send(ids, out.share(wire_.player_sound(sound, p.position, 1, 1, static_cast<std::int64_t>(sound_seed_++))));
}

void Sessions::start_instrument(const Player& p, std::uint8_t slot, const ItemStack& stack, net::Outbox& out) {
    auto& a = *clients_.at(p.id).avatar;
    std::int32_t duration = 1200;
    if (stack.item == gameplay::items::spyglass) {
        spyglass_sound(p, true, out);
    } else {
        const auto* game = config_.data ? config_.data->game.get() : nullptr;
        if (!game || !game->instrument_of) return;
        const auto horn = game->instrument_of(stack);
        if (!horn || horn->duration < 0 || !std::isfinite(horn->range) || horn->range < 0) return;
        // Admission preserves the order against placement and removal
        // of nearby sensors. Its later verdict never replays this sound.
        if (bundle_.rules->id == contracts::portal_rules && config_.chunk_projection == ChunkProjection::current &&
            !commands_.admit(contracts::PlayerHorn{p.key(), slot}, p.dimension)) return;
        duration = horn->duration;
        const double range = std::abs(horn->sound.range.value_or(std::max(16.f, horn->range)));
        auto listeners = nearby(p.position, range, p.dimension);
        std::erase(listeners, p.id);
        if (!listeners.empty()) {
            const auto seed = static_cast<std::int64_t>(sound_seed_++);
            out.send(listeners, out.share(wire_.horn_sound(p.number, *horn, seed)));
        }
        a.cooldowns.start(p.id, {ItemCooldown::key(stack), duration}, wire_, out);
        if (!duration) {
            if (auto timer = ItemCooldown::for_use(stack)) a.cooldowns.start(p.id, std::move(*timer), wire_, out);
        }
    }
    // A simultaneous use can play its own sound and start its own
    // cooldown. The original use still owns the hand flags and release.
    if (!a.use) {
        a.use.emplace(AvatarView::Use{stack, slot, duration, duration, false});
        a.hand_dirty = true;
    }
}

void Sessions::finish_timed_use(const Player& p, bool complete, net::Outbox& out) {
    auto& a = *clients_.at(p.id).avatar;
    const auto& stack = a.use->stack;
    const bool glass = stack.item == gameplay::items::spyglass;
    if (complete) out.send(p.id, wire_.entity_event(p.number, 9));
    if (glass) spyglass_sound(p, false, out);
    if (glass || complete) {
        if (auto timer = ItemCooldown::for_use(stack)) a.cooldowns.start(p.id, std::move(*timer), wire_, out);
    }
    a.release_hand();
}

void Sessions::frozen_hand(const Player& p, AvatarView& a, net::Outbox& out) {
    // A frozen player turn has no inventory publication. Only publish
    // the dirty hand flags, keeping the offhand bit after release.
    if (a.use && !a.use->timed()) return;
    server::Wire::PlayerData metadata{};
    metadata.living = a.data.living = a.use ? (a.use->slot == contracts::offhand_slot ? 3 : 1) :
                                              a.released.value_or(a.data.living.value_or(0) & 2);
    a.released.reset();
    const auto body = wire_.player_data(p.number, metadata);
    out.send(p.id, body);
    if (auto it = followers_.find(p.id); it != followers_.end())
        for (auto watcher : it->second) out.send(watcher, body);
}

} // namespace circuit::view
