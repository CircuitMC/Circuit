// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "item_numbers.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "command_help.hpp"
#include "../server/command_target.hpp"
#include "../server/server_data.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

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
            if (auto id = wire_item_number(tables_, item)) out.push_back(*id);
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
    return wire_item_number(tables_, item).value_or(0);
}

// A recipe that cannot be encoded is missing in the client's book.
void Sessions::send_recipes(net::ConnId id, std::span<const std::pair<std::size_t, std::uint8_t>> shown, bool replace, net::Outbox& out) {
    const auto number = [&](auto i) { return item_number(i); };
    const auto& recipes = config_.data->recipe_book->recipes;
    std::vector<Wire::BookEntry> entries;
    const auto add = [&](std::size_t recipe, std::uint8_t flags) {
        entries.push_back({static_cast<std::int32_t>(recipe), &recipes.at(recipe), flags});
    };
    try {
        for (const auto& [recipe, flags] : shown) add(recipe, flags);
        out.send(id, wire_.recipe_book_add(entries, replace, number));
        return;
    } catch (const std::exception& e) {
        if (!config_.presentation_fault || !recovery::mismatch(e)) throw;
    }
    entries.clear();
    for (const auto& [recipe, flags] : shown) {
        const auto before = entries.size();
        try {
            add(recipe, flags);
            (void)wire_.recipe_book_add(std::span{entries}.last(1), false, number);
        } catch (const std::exception& e) {
            if (!tolerate(e, std::format("recipe {}", recipe), "The recipe book does not show it.")) throw;
            entries.resize(before);
        }
    }
    out.send(id, wire_.recipe_book_add(entries, replace, number));
}

void Sessions::book_start(const Player& p, Client& client, const gameplay::PlayerInventory& inventory, net::Outbox& out) {
    parked_books_.erase(p.profile.uuid);
    auto& book = books_[p.profile.uuid];
    const auto& definitions = *config_.data->recipe_book;
    const bool restore = definitions.journal && !book.loaded;
    if (restore) book = server::restore_book(definitions, inventory.knowledge);
    // Old checkpoints only carry the crafting projection. An existing
    // journal also represents intentional removals, including the last one.
    if (book.known.empty() && (!definitions.journal || (restore && inventory.knowledge.empty()))) {
        for (auto index : inventory.known_crafting)
            if (index < displays_[0].size() && displays_[0][index]) book.known.insert(*displays_[0][index]);
    }
    // Admission requires a joined session. Persist any migration at the first player turn.
    if (restore && inventory.knowledge.empty() && !book.known.empty()) book.dirty = true;
    out.send(p.id, wire_.recipe_book_settings(book.settings));
    std::vector<std::pair<std::size_t, std::uint8_t>> entries;
    for (const auto id : book.known) entries.emplace_back(id, static_cast<std::uint8_t>(book.highlighted.contains(id) ? 2 : 0));
    send_recipes(p.id, entries, true, out);
    client.criterion_dimension = p.dimension;
    try {
        advancement_update(p, client, out);
    } catch (const std::exception& e) {
        if (!tolerate(e, "the advancements of a player", "They are not shown.")) throw;
    }
}

void Sessions::park_book(const protocol::Uuid& uuid) {
    if (!has_book() || !config_.data->recipe_book->journal) return;
    const auto it = books_.find(uuid);
    if (it == books_.end() || !it->second.loaded) return;
    if (auto saved = server::save_book(*config_.data->recipe_book, it->second))
        parked_books_.insert_or_assign(uuid, ParkedBook{std::move(*saved)});
}

void Sessions::drop_saved_books(const runtime::Engine& engine) {
    for (auto it = parked_books_.begin(); it != parked_books_.end();) {
        const auto& [uuid, parked] = *it;
        const bool back = online_.contains(uuid);
        if (!back) {
            const auto inventory = engine.player({uuid.high, uuid.low});
            if ((inventory ? inventory->knowledge : contracts::Knowledge{}) == parked.saved) books_.erase(uuid);
            else if (--it->second.looks) {
                ++it;
                continue;
            }
        }
        it = parked_books_.erase(it);
    }
}

void Sessions::known(const Player& p, const std::vector<std::size_t>& ids, bool add) {
    KnowRecipes update{p.key(), {}, add, false};
    for (auto id : ids)
        if (auto r = rules_.find(id); r != rules_.end() && r->second.first == 0) update.recipes.push_back(r->second.second);
    const auto& book = *config_.data->recipe_book;
    auto& state = books_.at(p.profile.uuid);
    if (book.journal && state.dirty) {
        update.journal = server::save_book(book, state);
        if (!update.journal) {
            const std::length_error error("player journal exceeds the recording bounds");
            if (!tolerate(error, "the progress of a player", "The new progress is not saved.")) throw error;
        }
        // Non-crafting changes still carry an absolute journal. An empty
        // grant allows preferences to be persisted during a frozen turn.
        if (update.recipes.empty()) update.known = true;
    }
    if (update.journal || !update.recipes.empty()) admit(std::move(update), {p.id});
    state.dirty = false;
}

void Sessions::unlocks(const Player& p, const server::Unlocks& results, net::Outbox& out, bool notify) {
    // Keep one packet per completed advancement, including subsequent
    // recipe_unlocked criteria in their trigger order.
    std::vector<std::size_t> ids;
    for (const auto& group : results) {
        std::vector<std::pair<std::size_t, std::uint8_t>> entries;
        for (auto id : group) {
            entries.emplace_back(id, static_cast<std::uint8_t>(config_.data->recipe_book->recipes.at(id).notification ? 3 : 2));
            ids.push_back(id);
        }
        send_recipes(p.id, entries, false, out);
    }
    known(p, ids, true);
    auto& state = books_.at(p.profile.uuid);
    for (const auto a : std::exchange(state.earned, {})) {
        const auto& entry = config_.data->recipe_book->advancements.at(a);
        if (entry.experience > 0) admit(ChangeExperience{p.key(), entry.experience}, {p.id});
        if (!entry.loot.empty()) admit(LootGrant{p.key(), entry.loot}, {p.id});
        if (!entry.function.empty()) pending_reward_functions_.emplace_back(p.key(), a);
        announce_advancement(p, entry, out);
    }
    advancement_update(p, clients_.at(p.id), out, notify);
}

void Sessions::recipe_command(const Player& p, std::string_view text, const std::vector<std::string_view>& words,
                              net::Outbox& out, std::int32_t* preview) {
    using namespace command_feedback;
    if (!has_book() || permission(p) < 2) return;
    const bool expanded = config_.command_help && recipe_commands(*config_.command_help);
    if (expanded && (!current_roster(p) || illegal_chat_text(text))) return;
    const auto fail = [&](CommandError error) {
        if (preview) return;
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
        const auto selected = this->audience(p, words[2]);
        for (const auto key : selected) {
            const auto& target = players_.at(online_.at({key.hi, key.lo}));
            if (!current_roster(target)) return fail({translated("argument.entity.notfound.player")});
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
    if (preview || book.journal || !commands_.can_admit(targets.size()) || displays_[0].size() > max_known_recipes) {
        std::size_t admissions{};
        for (const auto* target : targets) {
            auto next = books_.at(target->profile.uuid);
            std::size_t count{};
            const auto account = [&](const auto& group) {
                for (auto id : group)
                    if (auto r = rules_.find(id); r != rules_.end() && r->second.first == 0) ++count;
            };
            if (give) {
                for (const auto& group : server::award(book, next, ids)) {
                    if (preview) *preview += static_cast<std::int32_t>(group.size());
                    account(group);
                }
            } else {
                const auto removed = server::forget(next, ids);
                if (preview) *preview += static_cast<std::int32_t>(removed.size());
                account(removed);
            }
            const bool named = book.journal && next.dirty;
            if (count || named) ++admissions;
            for (auto a : next.earned) {
                const auto& grant = book.advancements.at(a);
                if (grant.experience > 0) ++admissions;
                if (!grant.loot.empty()) ++admissions;
            }
            if (count > max_known_recipes || !commands_.can_admit(admissions) ||
                (named && !server::save_book(book, next))) {
                if (preview) { *preview = 0; return; }
                out.send(p.id, wire_.system_chat(protocol::nbt::colored_text("Cannot queue all recipe changes.", "red")));
                return;
            }
        }
    }

    if (preview) return;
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

bool Sessions::book_action(const Player& p, const server::Intent& intent, net::Outbox& out) {
    if (!has_book()) return false;
    auto& book = books_.at(p.profile.uuid);
    if (const auto* tab = std::get_if<input::AdvancementTab>(&intent)) {
        if (tab->id) advancement_tab(p, *tab->id, out);
        return true;
    }
    if (const auto* seen = std::get_if<input::RecipeSeen>(&intent)) {
        if (seen->display >= 0 && (!config_.data->recipe_book->journal || commands_.can_admit(1)) &&
            book.highlighted.erase(static_cast<std::size_t>(seen->display))) {
            book.dirty = true;
            known(p, {}, true);
        }
    } else if (const auto* prefs = std::get_if<input::RecipeBookSettings>(&intent)) {
        if (prefs->book >= 0 && prefs->book < 4) {
            const auto slot = static_cast<std::size_t>(2 * prefs->book);
            if (book.settings[slot] == prefs->open && book.settings[slot + 1] == prefs->filtering) return true;
            if (config_.data->recipe_book->journal && !commands_.can_admit(1)) return true;
            book.settings[slot] = prefs->open;
            book.settings[slot + 1] = prefs->filtering;
            book.dirty = true;
            known(p, {}, true);
        }
    } else if (const auto* placement = std::get_if<input::PlaceRecipe>(&intent)) {
        const auto& w = clients_.at(p.id).window;
        if (w && (w->cart.value || w->dimension != p.dimension)) return true;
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

void Sessions::run_reward_functions(const runtime::Engine& engine, net::Outbox& out) {
    // Complete the whole group of recipe and advancement updates first.
    // A function can then consume only the admission slots still available.
    for (const auto& [key, reward] : std::exchange(pending_reward_functions_, {})) {
        const auto online = online_.find({key.hi, key.lo});
        if (online != online_.end()) local_command(players_.at(online->second), {}, out, engine, reward);
    }
}

void Sessions::book_tick(const Player& p, Client& client, net::Outbox& out, const runtime::Engine& engine) {
    book_events(p, client, out, engine);
    if (!pending_reward_functions_.empty()) run_reward_functions(engine, out);
}

void Sessions::book_events(const Player& p, Client& client, net::Outbox& out, const runtime::Engine& engine) {
    auto& state = books_.at(p.profile.uuid);
    const auto& book = *config_.data->recipe_book;
    for (auto id : client.used) unlocks(p, server::award(book, state, std::array{id}), out);
    std::vector<ItemStack> changed;
    std::vector<std::uint16_t> changes;
    int occupied = 0;
    for (std::size_t i = 5; i < player_slots; ++i) {
        const auto& current = client.items[i];
        if (!current.empty()) ++occupied;
        if (client.book_items[i - 5] == current) continue;
        client.book_items[i - 5] = current;
        if (book.journal) changed.push_back(current);
        if (!current.empty()) changes.push_back(current.item);
    }
    if (!changes.empty())
        unlocks(p, server::trigger(book, state, server::inventory_criteria(book, state, changes, occupied)), out);
    if (book.journal) play_criteria(p, client, engine, changed, out);
    client.used.clear();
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
