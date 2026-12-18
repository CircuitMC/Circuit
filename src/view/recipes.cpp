// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <algorithm>
#include <cmath>

namespace circuit::view {
using namespace contracts;
using server::Wire;
namespace input = server::intent;

const net::Bytes& Sessions::recipe_data() {
    if (!recipes_.empty()) return recipes_;
    const auto& game = *config_.data->game;
    const auto ids = [&](const auto& items) {
        std::vector<std::int32_t> out;
        for (const auto item : items)
            if (auto id = tables_.item_id(mapping_.item_name(item))) out.push_back(*id);
        return out;
    };
    std::vector<Wire::PropertySet> sets;
    using Kind = gameplay::recipes::Cooking::Kind;
    const auto cooking = [&](std::string id, Kind kind) {
        std::set<std::uint16_t> ingredients;
        for (const auto& recipe : game.cooking)
            if (recipe.kind == kind) ingredients.insert(recipe.ingredient.items.begin(), recipe.ingredient.items.end());
        sets.push_back({std::move(id), ids(ingredients)});
    };
    cooking("minecraft:furnace_input", Kind::smelting);
    cooking("minecraft:blast_furnace_input", Kind::blasting);
    cooking("minecraft:smoker_input", Kind::smoking);
    cooking("minecraft:campfire_input", Kind::campfire);
    sets.push_back({"minecraft:smithing_template", ids(game.smithing_template)});
    sets.push_back({"minecraft:smithing_base", ids(game.smithing_base)});
    sets.push_back({"minecraft:smithing_addition", ids(game.smithing_addition)});
    std::vector<Wire::StonecutterEntry> cutting;
    for (const auto& r : game.stonecutting) cutting.push_back({ids(r.ingredient.items), stack(r.result)});
    recipes_ = wire_.update_recipes(sets, cutting);

    // Display numbers, rule ordinals and wire item IDs are separate spaces.
    // Keep the lookup tables for the lifetime of this data pack selection.
    const auto index = [&](std::uint8_t kind, const auto& list) {
        auto& displays = displays_[kind];
        for (std::size_t n = 0; n < list.size(); ++n) {
            const auto& by_id = config_.data->recipe_book->by_id;
            const auto it = by_id.find(list[n].id);
            if (it == by_id.end()) {
                displays.emplace_back();
                continue;
            }
            displays.emplace_back(it->second);
            rules_.emplace(it->second, std::pair{kind, static_cast<std::uint32_t>(n)});
        }
    };
    index(0, game.crafting);
    index(1, game.cooking);
    index(2, game.stonecutting);
    index(3, game.smithing);
    return recipes_;
}

std::int32_t Sessions::item_number(std::uint16_t item) const {
    return tables_.item_id(mapping_.item_name(item)).value_or(0);
}

void Sessions::book_start(const Player& p, const gameplay::PlayerInventory& inventory, net::Outbox& out) {
    auto& book = books_[p.profile.uuid];
    if (book.known.empty()) {
        for (auto index : inventory.known_crafting)
            if (index < displays_[0].size() && displays_[0][index]) book.known.insert(*displays_[0][index]);
    }
    out.send(p.id, wire_.recipe_book_settings(book.settings));
    std::vector<Wire::BookEntry> entries;
    for (const auto id : book.known)
        entries.push_back({static_cast<std::int32_t>(id), &config_.data->recipe_book->recipes.at(id),
                           static_cast<std::uint8_t>(book.highlighted.contains(id) ? 2 : 0)});
    out.send(p.id, wire_.recipe_book_add(entries, true, [&](auto i) { return item_number(i); }));
}

void Sessions::known(const Player& p, const std::vector<std::size_t>& ids, bool add) {
    KnowRecipes update{p.key(), {}, add, false};
    for (auto id : ids)
        if (auto r = rules_.find(id); r != rules_.end() && r->second.first == 0) update.recipes.push_back(r->second.second);
    if (!update.recipes.empty()) admit(std::move(update), {p.id});
}

void Sessions::unlocks(const Player& p, const server::Unlocks& results, net::Outbox& out) {
    // Keep one packet per completed advancement, including subsequent
    // recipe_unlocked criteria in their trigger order.
    std::vector<std::size_t> ids;
    for (const auto& group : results) {
        std::vector<Wire::BookEntry> entries;
        for (auto id : group) {
            const auto& recipe = config_.data->recipe_book->recipes.at(id);
            entries.push_back({static_cast<std::int32_t>(id), &recipe, static_cast<std::uint8_t>(recipe.notification ? 3 : 2)});
            ids.push_back(id);
        }
        out.send(p.id, wire_.recipe_book_add(entries, false, [&](auto i) { return item_number(i); }));
    }
    known(p, ids, true);
}

void Sessions::recipe_command(const Player& p, const std::vector<std::string_view>& words, net::Outbox& out) {
    if (!has_book() || words.size() != 4 || (words[1] != "give" && words[1] != "take")) return;
    const auto* target = words[2] == "@s" || words[2] == "@p" ? &p : nullptr;
    for (const auto& [_, other] : players_)
        if (!target && words[2] == other.profile.name) target = &other;
    if (!target) return;
    const auto& book = *config_.data->recipe_book;
    std::vector<std::size_t> ids;
    if (words[3] == "*") {
        for (std::size_t n = 0; n < book.recipes.size(); ++n)
            if (book.recipes[n].in_book) ids.push_back(n);
    } else {
        const auto id = (words[3].contains(':') ? "" : "minecraft:") + std::string(words[3]);
        const auto it = book.by_id.find(id);
        if (it == book.by_id.end()) return;
        ids.push_back(it->second);
    }
    auto& state = books_.at(target->profile.uuid);
    bool changed{};
    if (words[1] == "give") {
        const auto added = server::award(book, state, ids);
        changed = !added.empty();
        unlocks(*target, added, out);
    } else if (const auto removed = server::forget(state, ids); !removed.empty()) {
        const std::vector<std::int32_t> numbers(removed.begin(), removed.end());
        out.send(target->id, wire_.recipe_book_remove(numbers));
        known(*target, removed, false);
        changed = true;
    }
    namespace nbt = protocol::nbt;
    auto message = nbt::Tag::compound();
    message.set("translate", nbt::Tag::string("commands.recipe." + std::string(words[1]) +
                                              (changed ? ".success.single" : ".failed")));
    if (changed) {
        // This is the number requested, including special recipes for *.
        auto with = nbt::Tag::list(nbt::TagType::string);
        with.push(nbt::Tag::string(std::to_string(words[3] == "*" ? book.all : 1)));
        with.push(nbt::Tag::string(target->profile.name));
        message.set("with", std::move(with));
    }
    out.send(p.id, wire_.system_chat(message));
}

void Sessions::learn_from_book(const Player& p, const ItemStack& used, net::Outbox& out) {
    if (!has_book()) return;
    const auto names = wire_.components().recipes_of(used.components);
    if (!names || names->empty()) return;
    const auto& book = *config_.data->recipe_book;
    std::vector<std::size_t> ids;
    for (const auto& name : *names) {
        const auto it = book.by_id.find(name.contains(':') ? name : "minecraft:" + name);
        if (it == book.by_id.end()) return;
        ids.push_back(it->second);
    }
    unlocks(p, server::award(book, books_.at(p.profile.uuid), ids), out);
}

bool Sessions::has_book() const {
    return config_.data && config_.data->game && config_.data->recipe_book;
}

bool Sessions::book_action(const Player& p, const server::Intent& intent) {
    if (!has_book()) return false;
    auto& book = books_.at(p.profile.uuid);
    if (const auto* seen = std::get_if<input::RecipeSeen>(&intent)) {
        if (seen->display >= 0) book.highlighted.erase(static_cast<std::size_t>(seen->display));
    } else if (const auto* prefs = std::get_if<input::RecipeBookSettings>(&intent)) {
        if (prefs->book >= 0 && prefs->book < 4) {
            const auto slot = static_cast<std::size_t>(2 * prefs->book);
            book.settings[slot] = prefs->open;
            book.settings[slot + 1] = prefs->filtering;
        }
    } else if (const auto* placement = std::get_if<input::PlaceRecipe>(&intent)) {
        const auto& w = clients_.at(p.id).window;
        if (w && w->dimension != p.dimension) return true;
        if (placement->display < 0 || placement->window != (w ? w->id : 0) || p.profile.game_mode == 3) return true;
        const auto display = static_cast<std::size_t>(placement->display);
        const auto it = rules_.find(display);
        if (it != rules_.end() && book.known.contains(display)) {
            const auto [kind, index] = it->second;
            admit(PlaceRecipe{p.key(), w ? std::optional{w->pos} : std::nullopt, kind, index, placement->all,
                              static_cast<std::uint8_t>(hotbar_first + p.held)}, {p.id});
        }
    } else return false;
    return true;
}

void Sessions::recipe_event(const TraceRecord& event, net::Outbox& out) {
    const auto owner = online_.find({event.a, event.b});
    const auto kind = event.c >> 32;
    const auto index = static_cast<std::uint32_t>(event.c);
    if (owner == online_.end() || kind >= displays_.size() || index >= displays_[kind].size()) return;
    const auto display = displays_[kind][index];
    if (!display) return;
    if (event.kind == TraceKind::recipe_ghost) {
        const auto& w = clients_.at(owner->second).window;
        if (players_.at(owner->second).dimension != event.dimension || (w && w->dimension != event.dimension)) return;
        out.send(owner->second, wire_.place_ghost_recipe(w ? w->id : 0, config_.data->recipe_book->recipes.at(*display),
                                                        [&](auto i) { return item_number(i); }));
    } else clients_.at(owner->second).used.push_back(*display);
}

void Sessions::book_tick(const Player& p, Client& client, net::Outbox& out, const runtime::Engine& engine) {
    auto& state = books_.at(p.profile.uuid);
    const auto& book = *config_.data->recipe_book;
    for (auto id : client.used) unlocks(p, server::award(book, state, std::array{id}), out);
    client.used.clear();
    std::vector<std::uint16_t> changes;
    int occupied = 0;
    for (std::size_t i = 5; i < player_slots; ++i) {
        const auto& current = client.items[i];
        if (!current.empty()) ++occupied;
        if (client.book_items[i - 5] == current) continue;
        client.book_items[i - 5] = current;
        if (!current.empty()) changes.push_back(current.item);
    }
    if (!changes.empty())
        unlocks(p, server::trigger(book, state, server::inventory_criteria(book, state, changes, occupied)), out);
    unlocks(p, server::trigger(book, state, book.on_tick), out);
    if (book.in_water.empty()) return;
    const auto& pos = p.position;
    const auto a = block_of({pos.x - 0.3, pos.y, pos.z - 0.3});
    const auto b = block_of({pos.x + 0.3, pos.y + 1.8, pos.z + 0.3});
    for (auto x = a.x; x <= b.x; ++x)
        for (auto y = a.y; y <= b.y; ++y)
            for (auto z = a.z; z <= b.z; ++z) {
                const auto block = engine.block(p.dimension, {x, y, z});
                if (block && block->is(gameplay::BlockType::water)) {
                    unlocks(p, server::trigger(book, state, book.in_water), out);
                    return;
                }
            }
}

} // namespace circuit::view
