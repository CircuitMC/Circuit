// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "command_help.hpp"
#include "../server/command_target.hpp"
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

void Sessions::recipe_command(const Player& p, std::string_view text, const std::vector<std::string_view>& words,
                              net::Outbox& out) {
    using namespace command_feedback;
    if (!has_book() || !config_.allow_local_commands) return;
    const bool expanded = config_.command_help && recipe_commands(*config_.command_help);
    if (expanded && (!offline_roster(p) || illegal_chat_text(text))) return;
    const auto fail = [&](CommandError error) {
        if (!expanded) return;
        const auto reply = diagnostic(text, error, bundle_.protocol == 772);
        out.send(p.id, wire_.system_chat(reply.message));
        if (reply.context) out.send(p.id, wire_.system_chat(*reply.context));
    };
    const auto at = [&](std::size_t i) -> std::size_t {
        return i < words.size() ? words[i].data() - text.data() : text.size();
    };
    if (words.size() >= 2 && words[1] != "give" && words[1] != "take")
        return fail({translated("command.unknown.argument"), at(1)});
    if (words.size() < 4) return fail({translated("command.unknown.command"), text.size()});
    if (words.size() > 4) return fail({translated("command.unknown.argument"), at(4)});

    const auto& book = *config_.data->recipe_book;
    std::vector<std::size_t> ids;
    const bool all = words[3] == "*";
    if (all) {
        for (std::size_t n = 0; n < book.recipes.size(); ++n)
            if (book.recipes[n].in_book) ids.push_back(n);
    } else {
        auto key = words[3];
        if (expanded && !protocol::valid_identifier(key)) {
            const auto bad = key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._:/-");
            if (bad != key.npos) return fail({translated("command.expected.separator"), at(3) + bad});
            return fail({translated("argument.id.invalid"), at(3)});
        }
        if (expanded && key.starts_with(':')) key.remove_prefix(1);
        const auto id = (key.contains(':') ? "" : "minecraft:") + std::string(key);
        if (const auto it = book.by_id.find(id); it != book.by_id.end()) ids.push_back(it->second);
        else if (!expanded || !book.hidden.contains(id))
            return fail({translated("recipe.notFound", strings({id}))});
    }

    std::vector<const Player*> targets;
    if (expanded) {
        const auto selected = server::select_command_audience(words[2], p.key(), command_roster(words[2]),
                                                               selector_scores(words[2]));
        for (const auto key : selected) {
            const auto& target = players_.at(online_.at({key.hi, key.lo}));
            if (!offline_roster(target)) return fail({translated("argument.entity.notfound.player")});
            targets.push_back(&target);
        }
    } else {
        // Earlier recordings targeted one exact name or the sender.
        if (words[2] == "@s" || words[2] == "@p") targets.push_back(&p);
        else for (const auto& [_, other] : players_)
            if (words[2] == other.profile.name) {
                targets.push_back(&other);
                break;
            }
    }
    if (targets.empty()) return fail({translated("argument.entity.notfound.player")});

    const bool give = words[1] == "give";
    // One display can unlock others through recipe criteria, but each
    // enters a player's book at most once. The crafting projection uses
    // one admission per changed player, even if several packets are sent.
    if (!commands_.can_admit(targets.size()) || displays_[0].size() > max_known_recipes) {
        std::size_t admissions{};
        for (const auto* target : targets) {
            auto preview = books_.at(target->profile.uuid);
            std::size_t count{};
            const auto account = [&](const auto& group) {
                for (auto id : group)
                    if (auto r = rules_.find(id); r != rules_.end() && r->second.first == 0) ++count;
            };
            if (give) {
                for (const auto& group : server::award(book, preview, ids)) account(group);
            } else account(server::forget(preview, ids));
            if (count) ++admissions;
            if (count > max_known_recipes || !commands_.can_admit(admissions)) {
                out.send(p.id, wire_.system_chat(protocol::nbt::colored_text("Cannot queue all recipe changes.", "red")));
                return;
            }
        }
    }

    bool changed{};
    for (const auto* target : targets) {
        auto& state = books_.at(target->profile.uuid);
        if (give) {
            const auto added = server::award(book, state, ids);
            if (added.empty()) continue;
            unlocks(*target, added, out);
        } else {
            const auto removed = server::forget(state, ids);
            if (removed.empty()) continue;
            const std::vector<std::int32_t> numbers(removed.begin(), removed.end());
            out.send(target->id, wire_.recipe_book_remove(numbers));
            known(*target, removed, false);
        }
        changed = true;
    }

    const bool many = targets.size() > 1;
    const auto operation = "commands.recipe." + std::string(words[1]);
    if (!changed) {
        auto error = translated(operation + ".failed");
        if (expanded) return fail({std::move(error)});
        out.send(p.id, wire_.system_chat(error));
        return;
    }

    // Wildcard feedback includes valid recipes with no display. Count
    // the entire selection even if some players needed no changes.
    const auto count = static_cast<std::int32_t>(all ? book.all : 1);
    const auto key = operation + (many ? ".success.multiple" : ".success.single");
    if (!expanded) {
        out.send(p.id, wire_.system_chat(translated(key, strings({std::to_string(count), targets.front()->profile.name}))));
        return;
    }
    Tag with;
    if (many) {
        const auto players = static_cast<std::int32_t>(targets.size());
        with = Tag::int_array({count, players});
        if (bundle_.protocol == 772) {
            with = Tag::list(TagType::int_);
            with.push(Tag::int_(count));
            with.push(Tag::int_(players));
        }
    } else {
        with = Tag::list(TagType::compound);
        auto value = Tag::compound();
        value.set("", Tag::int_(count));
        with.push(std::move(value));
        with.push(display_name(*targets.front(), bundle_.protocol == 772));
    }
    auto reply = Tag::compound();
    reply.set("with", std::move(with));
    reply.set("translate", Tag::string(key));
    out.send(p.id, wire_.system_chat(reply));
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
