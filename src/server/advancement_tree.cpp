// SPDX-License-Identifier: AGPL-3.0-only
#include "recipe_book.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <algorithm>

namespace circuit::server {
namespace {
using Index = std::size_t;

void link(RecipeBook& book) {
    auto& nodes = book.advancements;
    std::vector<std::uint8_t> valid(nodes.size());
    // Resolve parent chains before assigning any new indices so a loop
    // or absent parent cannot introduce an orphaned display tab.
    for (Index a = 0; a < nodes.size(); ++a) {
        if (valid[a]) continue;
        std::vector<Index> path;
        Index current = a;
        bool resolved = false;
        for (;;) {
            if (valid[current]) {
                resolved = valid[current] == 2;
                break;
            }
            valid[current] = 1;
            path.push_back(current);
            if (nodes[current].parent.empty()) {
                resolved = true;
                break;
            }
            const auto it = book.advancement_ids.find(nodes[current].parent);
            if (it == book.advancement_ids.end()) break;
            current = it->second;
        }
        for (auto i : path) valid[i] = resolved ? 2 : 3;
    }
    Index size = 0;
    book.advancement_ids.clear();
    for (Index i = 0; i < nodes.size(); ++i) {
        if (valid[i] != 2) continue;
        if (size != i) nodes[size] = std::move(nodes[i]);
        book.advancement_ids.emplace(nodes[size].id, size);
        ++size;
    }
    nodes.resize(size);
    for (Index i = 0; i < size; ++i) {
        if (nodes[i].parent.empty()) book.roots.push_back(i);
        else {
            const auto parent = book.advancement_ids.at(nodes[i].parent);
            nodes[i].previous = parent;
            nodes[parent].children.push_back(i);
        }
    }
    std::vector<Index> stack(book.roots.rbegin(), book.roots.rend());
    while (!stack.empty()) {
        const auto a = stack.back();
        stack.pop_back();
        book.order.push_back(a);
        stack.insert(stack.end(), nodes[a].children.rbegin(), nodes[a].children.rend());
    }
}

} // namespace

AdvancementDelta advancement_changes(const RecipeBook& book, const PlayerBook& player,
                                     std::set<std::size_t>& visible, bool reset) {
    AdvancementDelta delta;
    delta.reset = reset;
    if (reset) visible.clear();
    else if (player.changed.empty()) return delta;

    // A completed node reveals all its ancestors, even those with no
    // display of their own. Other branches are visible two steps past
    // the last completion, stopping at hidden or displayless nodes.
    std::vector<bool> path(book.advancements.size());
    for (auto i : player.done) path.at(i) = true;
    for (auto it = book.order.rbegin(); it != book.order.rend(); ++it) {
        const auto parent = book.advancements[*it].previous;
        if (path[*it] && parent) path[*parent] = true;
    }
    std::vector<std::uint8_t> depth(path.size(), 3);
    for (auto i : book.order) {
        const auto& node = book.advancements[i];
        if (node.display) {
            if (player.done.contains(i)) depth[i] = 0;
            else if (!node.display->hidden && node.previous && depth[*node.previous] < 2)
                depth[i] = depth[*node.previous] + 1;
        }
        if (path[i] || depth[i] <= 2) {
            const bool fresh = visible.insert(i).second;
            if (fresh) delta.added.push_back(i);
            if (fresh || player.changed.contains(i)) delta.progress.push_back(i);
        } else if (visible.erase(i)) delta.removed.push_back(i);
    }
    return delta;
}
void arrange_advancements(RecipeBook& book) {
    link(book);
    auto& nodes = book.advancements;
    std::vector<std::optional<Index>> nearest(nodes.size());
    std::vector<std::vector<Index>> children(nodes.size());
    // Bypass displayless nodes when calculating distances. Requirements
    // and the published parent ID still refer to the true logical tree.
    for (auto i : book.order) {
        auto& node = nodes[i];
        if (node.previous) nearest[i] = nearest[*node.previous];
        if (!node.display) continue;
        if (const auto parent = nearest[i]) {
            children[*parent].push_back(i);
            node.display->x = nodes[*parent].display->x + 1.f;
        }
        nearest[i] = i;
    }
    // Leaves own rows within a tab. Walk backwards to centre a parent
    // between its first and last displayed descendant.
    float row = 0;
    for (auto i : book.order) {
        if (!nodes[i].previous) row = 0;
        if (nodes[i].display && children[i].empty()) nodes[i].display->y = row++;
    }
    for (auto i = book.order.rbegin(); i != book.order.rend(); ++i) {
        const auto& branches = children[*i];
        if (branches.empty()) continue;
        nodes[*i].display->y = (nodes[branches.front()].display->y + nodes[branches.back()].display->y) * .5f;
    }
}

std::vector<std::uint32_t> crafting_indices(const gameplay::GameData& data, const contracts::Knowledge& journal) {
    std::vector<std::uint32_t> result;
    const auto& names = journal.data().recipes;
    for (std::size_t i = 0; i < data.crafting.size(); ++i)
        if (names.contains(data.crafting[i].id)) result.push_back(static_cast<std::uint32_t>(i));
    return result;
}

} // namespace circuit::server
