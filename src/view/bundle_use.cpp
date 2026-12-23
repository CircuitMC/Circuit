// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include "../server/server_data.hpp"
#include <circuit/contracts/bundle_use.hpp>
#include <circuit/gameplay/bundle.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <algorithm>

namespace circuit::view {
using namespace contracts;

int Sessions::Client::bag_slot(int slot) const {
    if (!window) return slot;
    // A live chest numbers the same 36 player slots after its own
    // inventory. Keep its private slots out of the player's namespace.
    const auto index = slot - window->leading;
    return index >= 0 && index < 36 && window->menu != 17 ? 9 + index : int(player_slots) + slot;
}

const server::WireStack* Sessions::Client::remote_bag(int key) const {
    const auto slot = static_cast<std::size_t>(key) - player_slots;
    if (!window || slot >= window->remote.size() || !window->remote[slot]) return nullptr;
    return &*window->remote[slot];
}

void Sessions::select_bundle(Client& c, const server::intent::BundleSelection& choice) {
    if (choice.slot < 0 || choice.slot >= (c.window ? c.window->size() : int(player_slots))) return;
    const int key = c.bag_slot(choice.slot);
    const auto old = c.highlights.find(key);
    if (choice.index == -1) {
        if (old != c.highlights.end()) c.highlights.erase(old);
        return;
    }
    const auto* game = config_.data ? config_.data->game.get() : nullptr;
    if (!game || !game->bundle_of) return;
    server::WireStack bag;
    if (key < int(player_slots)) {
        const auto& item = c.tool(static_cast<std::uint8_t>(key));
        if (item.count != 1 || !gameplay::bundles::enabled(item)) return;
        bag = stack(item);
    } else {
        const auto* remote = c.remote_bag(key);
        if (!remote || remote->count != 1) return;
        const auto name = tables_.item_name(remote->item);
        const auto id = name ? gameplay::items::by_name(*name) : std::nullopt;
        if (!id || !gameplay::bundles::enabled({*id, 1, 0, remote->components})) return;
        bag = *remote;
    }
    const auto contents = game->bundle_of(bag.components);
    if (!contents || static_cast<std::size_t>(choice.index) >= contents->size()) return;
    if (old != c.highlights.end() && old->second.index == choice.index && old->second.bag == bag)
        c.highlights.erase(old);
    else c.highlights.insert_or_assign(key, Client::Highlight{choice.index, std::move(bag)});
}

void Sessions::Client::swap_bags(int first, int second) {
    if (first == second || highlights.empty()) return;
    auto a = highlights.extract(first);
    auto b = highlights.extract(second);
    if (a) {
        a.key() = second;
        highlights.insert(std::move(a));
    }
    if (b) {
        b.key() = first;
        highlights.insert(std::move(b));
    }
}

int Sessions::bundle_click(Client& c, const server::intent::ContainerClick& click) {
    if (c.highlights.empty() || click.slot < 0) return -1;
    const auto key = c.bag_slot(click.slot);
    const auto button = static_cast<std::uint8_t>(click.button);
    if (click.mode == 2 && (button < 9 || button == 40)) {
        c.swap_bags(key, button == 40 ? offhand_slot : hotbar_first + button);
        return -1;
    }
    const auto selected = c.highlights.find(key);
    if (selected == c.highlights.end()) return -1;
    if (click.mode == 1 && !c.window && key >= 9 && button <= 1) {
        // A nonstacking bag shift-clicked between the hotbar and main
        // inventory takes the first free destination. Confirm it on sync.
        const int start = key >= hotbar_first ? 9 : hotbar_first;
        const int end = key >= hotbar_first ? hotbar_first : offhand_slot;
        for (int i = start; i < end; ++i) {
            if (c.pending_hands && !c.pending_hands->slots[i]) break;
            if (c.tool(static_cast<std::uint8_t>(i)).empty()) {
                c.swap_bags(key, i);
                break;
            }
        }
        return -1;
    }
    if (click.mode != 0 || button > 1) return -1;
    const auto* cursor = &c.cursor;
    if (c.pending_hands) cursor = c.pending_hands->cursor ? &*c.pending_hands->cursor : nullptr;
    auto& hint = selected->second;
    if (!button && cursor && !cursor->empty() && !gameplay::bundles::enabled(*cursor)) {
        // An insertion preserves the position, not the item that used to
        // occupy it. Taking the bag onto the cursor clears the selection.
        hint.inserting = true;
        return -1;
    }
    const auto entry = button && cursor && cursor->empty() ? hint.index : -1;
    c.highlights.erase(selected);
    return entry;
}

void Sessions::sync_bundles(Client& c) const {
    for (auto it = c.highlights.begin(); it != c.highlights.end();) {
        const auto key = it->first;
        auto& hint = it->second;
        const auto* remote = key < int(player_slots) ? nullptr : c.remote_bag(key);
        const auto held = key < int(player_slots) ? stack(c.items[key]) : server::WireStack{};
        const auto& now = remote ? *remote : held;
        if (hint.inserting && now.item == hint.bag.item && now.count == 1) hint.bag = now;
        hint.inserting = false;
        if (now != hint.bag) it = c.highlights.erase(it);
        else ++it;
    }
}

void Sessions::bundle_pulse(const Player& p) {
    auto& c = clients_.at(p.id);
    auto& a = *c.avatar;
    if (!a.use || !a.use->bag || a.use->admission) return;
    auto& use = *a.use;
    const auto slot = use.slot;
    const auto& held = c.tool(slot);
    if (p.profile.game_mode == 3 || (slot != offhand_slot && slot != hotbar_first + p.held) ||
        held.item != use.stack.item || held.count != 1) {
        a.release_hand();
        return;
    }
    // Publication advances the player clock. Repeated preparation in
    // this turn can never submit the same drop twice.
    const auto elapsed = use.ticks - use.left;
    if (elapsed && (elapsed < 12 || elapsed % 2)) return;
    const auto* game = config_.data ? config_.data->game.get() : nullptr;
    if (!game || !game->bundle_of || !gameplay::bundles::enabled(held)) return;
    const auto entries = game->bundle_of(held.components);
    if (!entries || entries->empty() || !commands_.can_admit(1)) return;
    int index = 0;
    const auto found = c.highlights.find(slot);
    if (found != c.highlights.end() && found->second.bag == stack(held) &&
        static_cast<std::size_t>(found->second.index) < entries->size()) index = found->second.index;
    const auto [position, velocity] = throw_from(p, c.motion ? &*c.motion : nullptr);
    const auto id = commands_.admit(DropItem{p.key(), slot, true, position, velocity, index}, p.dimension);
    if (!id) throw std::overflow_error("bundle admission failed");
    use.admission = *id;
}

void Sessions::bundle_feedback(const TraceRecord& event, bool spawned, net::Outbox& out) {
    const auto action = bundle_use_data(event);
    if (!action || (spawned && *action != BundleUse::drop)) throw std::logic_error("invalid bundle feedback");
    const auto user = online_.find({event.a, event.b});
    if (user == online_.end()) return;
    const auto& p = players_.at(user->second);
    if (p.dimension != event.dimension) return;
    auto listeners = nearby(p.position, 16, p.dimension);
    // The client predicts the bag sound. Only the subsequent sound
    // for a thrown stack is also sent back to the owner.
    if (!spawned) std::erase(listeners, p.id);
    if (listeners.empty()) return;
    const auto cue = !spawned && *action == BundleUse::drop ? BundleUse::extract : *action;
    const auto seed = static_cast<std::int64_t>(sound_seed_++);
    const auto pitch = cue == BundleUse::failed ? 1.f : .8f + .4f * gameplay::LevelRandom(seed).next_float();
    out.send(listeners, out.share(wire_.bundle_sound(cue, p.position, pitch, seed)));
}

} // namespace circuit::view
