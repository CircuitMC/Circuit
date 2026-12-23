// SPDX-License-Identifier: AGPL-3.0-only
#include "recipe_book.hpp"
#include <algorithm>
#include <chrono>

namespace circuit::server {

bool satisfied(const BookAdvancement& a, const std::set<std::size_t>& marked) {
    return !a.requirements.empty() && std::ranges::all_of(a.requirements, [&](const auto& any) {
        return std::ranges::any_of(any, [&](std::size_t k) { return marked.contains(k); });
    });
}

PlayerBook restore_book(const RecipeBook& book, const contracts::Knowledge& saved) {
    PlayerBook player;
    player.loaded = true;
    const auto& data = saved.data();
    player.settings = data.settings;
    for (const auto& [name, highlighted] : data.recipes) {
        auto it = book.by_id.find(name);
        if (it == book.by_id.end() || !book.recipes[it->second].in_book) {
            player.unavailable.recipes.emplace(name, highlighted);
            continue;
        }
        player.known.insert(it->second);
        if (highlighted) player.highlighted.insert(it->second);
    }
    // Bind by name. A temporary pack removal must not turn a saved
    // criterion into an achievement on the new occupant of its index.
    for (const auto& [id, criteria] : data.advancements) {
        auto entry = book.advancement_ids.find(id);
        if (entry == book.advancement_ids.end()) {
            player.unavailable.advancements.emplace(id, criteria);
            continue;
        }
        const auto a = entry->second;
        const auto& adv = book.advancements[a];
        std::set<std::size_t> marked;
        for (const auto& [name, time] : criteria) {
            auto it = std::ranges::find(adv.criteria, name, &BookCriterion::name);
            if (it == adv.criteria.end()) {
                player.unavailable.advancements[id].emplace(name, time);
                continue;
            }
            const auto k = static_cast<std::size_t>(it - adv.criteria.begin());
            marked.insert(k);
            player.acquired.emplace(CriterionRef{a, k}, time);
        }
        if (satisfied(adv, marked)) player.done.insert(a);
        else if (!marked.empty()) player.progress.emplace(a, std::move(marked));
    }
    return player;
}

std::optional<contracts::Knowledge> save_book(const RecipeBook& book, const PlayerBook& player) {
    auto data = player.unavailable;
    data.settings = player.settings;
    for (auto id : player.known) {
        if (id >= book.recipes.size()) return {};
        data.recipes[book.recipes[id].id] = player.highlighted.contains(id);
    }
    for (const auto& [ref, time] : player.acquired) {
        if (ref.first >= book.advancements.size()) return {};
        const auto& adv = book.advancements[ref.first];
        if (ref.second >= adv.criteria.size()) return {};
        data.advancements[adv.id][adv.criteria[ref.second].name] = time;
    }
    return contracts::Knowledge::make(std::move(data));
}

bool revoke(const RecipeBook& book, PlayerBook& player, std::size_t a, std::optional<std::size_t> criterion) {
    if (a >= book.advancements.size()) return false;
    const auto& adv = book.advancements[a];
    if (criterion && *criterion >= adv.criteria.size()) return false;
    bool removed = false;
    std::set<std::size_t> marked;
    for (std::size_t k = 0; k < adv.criteria.size(); ++k) {
        const auto it = player.acquired.find({a, k});
        if (it == player.acquired.end()) continue;
        if (criterion && *criterion != k) marked.insert(k);
        else {
            player.acquired.erase(it);
            removed = true;
        }
    }
    if (!removed) return false;
    player.changed.insert(a);
    player.dirty = true;
    player.progress.erase(a);
    if (!satisfied(adv, marked)) {
        player.done.erase(a);
        if (!marked.empty()) player.progress.emplace(a, std::move(marked));
    }
    return true;
}

std::vector<std::size_t> advancement_group(const RecipeBook& book, std::string_view how, std::size_t a) {
    if (how == "everything") return book.order;
    std::vector<std::size_t> ids;
    if (a >= book.advancements.size()) return ids;
    if (how == "until" || how == "through") {
        for (auto previous = book.advancements[a].previous; previous; previous = book.advancements[*previous].previous)
            ids.push_back(*previous);
    }
    ids.push_back(a);
    if (how == "through" || how == "from") {
        std::vector<std::size_t> pending;
        const auto descend = [&](std::size_t i) {
            const auto& children = book.advancements[i].children;
            pending.insert(pending.end(), children.rbegin(), children.rend());
        };
        descend(a);
        while (!pending.empty()) {
            auto i = pending.back();
            pending.pop_back();
            ids.push_back(i);
            descend(i);
        }
    }
    return ids;
}

bool change_advancement(const RecipeBook& book, PlayerBook& player, bool grant, std::size_t a,
                        std::optional<std::size_t> criterion, Unlocks& recipes) {
    if (!book.journal || a >= book.advancements.size()) return false;
    if (!grant) return revoke(book, player, a, criterion);
    const auto& adv = book.advancements[a];
    if ((criterion && *criterion >= adv.criteria.size()) || (!criterion && player.done.contains(a))) return false;
    bool changed = false;
    for (std::size_t k = 0; k < adv.criteria.size(); ++k) {
        if (criterion && *criterion != k) continue;
        const CriterionRef ref{a, k};
        if (player.acquired.contains(ref)) continue;
        if (player.done.contains(a)) {
            // Manual grants can also fill unused alternatives in an
            // already satisfied group. A second reward would be incorrect.
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            player.acquired.emplace(ref, std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
            player.dirty = true;
            player.changed.insert(a);
        } else {
            auto more = trigger(book, player, {ref});
            for (auto& group : more) recipes.push_back(std::move(group));
        }
        changed = true;
    }
    return changed;
}

} // namespace circuit::server
