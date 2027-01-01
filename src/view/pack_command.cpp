// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_feedback.hpp"
#include "command_node.hpp"
#include <circuit/protocol/framing.hpp>
#include <algorithm>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <utility>

namespace circuit::view {
namespace {
using protocol::nbt::Tag;
using Names = std::vector<std::string>;

std::optional<Names> read_words(std::string_view text) {
    std::istringstream input{std::string(text)};
    Names words;
    while (input >> std::ws && !input.eof()) {
        if (words.size() == 5 || !(input >> std::quoted(words.emplace_back()))) return {};
        if (!input.eof()) {
            const auto next = input.peek();
            if (next != ' ' && next != std::char_traits<char>::eof()) return {};
        }
    }
    return words;
}

// Circuit mounts the verified jar first. Only operator-configured files
// can be selected. A name from the wire never becomes a path.
bool select(Names& enabled, const Names& available, const Names& words) {
    if (words.size() < 3 || words[0] != "datapack" || words[2] == "vanilla") return false;
    const auto& name = words[2];
    if (words[1] == "disable" && words.size() == 3) return std::erase(enabled, name) == 1;
    if (words[1] != "enable" || !std::ranges::contains(available, name)) return false;
    auto at = enabled.end();
    if (words.size() == 5 && (words[3] == "before" || words[3] == "after")) {
        at = std::ranges::find(enabled, words[4]);
        if (at == enabled.end()) return false;
        if (words[3] == "after") ++at;
    } else if (words.size() == 4 && words[3] == "first") {
        at = enabled.begin();
        if (at != enabled.end() && *at == "vanilla") ++at;
    } else if (words.size() != 3 && !(words.size() == 4 && words[3] == "last")) return false;
    if (at != enabled.end() && *at == "vanilla") return false;
    enabled.insert(at, name);
    return true;
}

std::string list(std::string_view title, const Names& names) {
    std::string text(title);
    text += " (" + std::to_string(names.size()) + ")";
    for (const auto& name : names) text += " " + name;
    return text;
}
} // namespace

std::vector<std::string> Sessions::pack_list(bool enabled) const {
    Names current;
    if (!config_.reload || !config_.data || !config_.data->packs) return current;
    const auto& stack = *config_.data->packs;
    for (const auto& pack : stack.packs())
        current.push_back(current.empty() && stack.has_vanilla() ? "vanilla" : "file/" + pack.name);
    if (enabled) return current;
    auto available = config_.pack_catalogue;
    std::erase_if(available, [&](const auto& name) { return std::ranges::contains(current, name); });
    return available;
}

void Sessions::pack_command(const Player& sender, std::string_view text, net::Outbox& out) {
    if (permission(sender) < 2 || !current_roster(sender) || !has_book()) return;
    const auto reply = [&](std::string line) {
        if (line.size() > 8192) line = "Too many pack names to display.";
        out.send(sender.id, wire_.system_chat(Tag::string(std::move(line))));
    };
    if (text == "datapack list" || text == "datapack list enabled" || text == "datapack list available") {
        if (text != "datapack list available") reply(list("Enabled data packs", pack_list(true)));
        if (text != "datapack list enabled") reply(list("Available data packs", pack_list(false)));
        return;
    }
    if (bundle_.protocol == 772 && permission(sender) >= 4 &&
        (text == "datapack create" || text.starts_with("datapack create ")))
        return reply("Creating data pack files is unavailable on this server.");
    if (pack_request_) return reply("A data pack reload is already pending.");
    auto names = pack_list(true);
    if (text != "reload") {
        const auto words = read_words(text);
        // The built-in pack is known, but its feature must already be
        // enabled in the world. External packs use the file/ prefix.
        if (words && words->size() == 3 && words->front() == "datapack" && words->back() == "minecart_improvements" &&
            config_.data && config_.data->packs && config_.data->packs->has_vanilla() && config_.data->experiment().empty()) {
            using namespace command_feedback;
            const auto& name = words->back();
            if ((*words)[1] == "enable")
                return out.send(sender.id, wire_.system_chat(red_line(translated(
                    "commands.datapack.enable.failed.no_flags", strings({name, "minecraft:" + name})))));
            if ((*words)[1] == "disable")
                return out.send(sender.id, wire_.system_chat(red_line(translated(
                    "commands.datapack.disable.failed", strings({name})))));
        }
        if (!words || !select(names, pack_list(false), *words)) return reply("Invalid data pack selection.");
    }
    if (!names.empty() && names.front() == "vanilla") names.erase(names.begin());
    try {
        pack_request_.emplace(sender.id, config_.reload(names));
    } catch (const std::exception& e) {
        std::cerr << "Data pack reload failed. " << e.what() << '\n';
        reply("Cannot start the data pack reload.");
    }
}

void Sessions::apply_pack_request(net::Outbox& out, bool saving) {
    if (!pack_request_) return;
    // Even after a disconnect, never destroy a running async job here.
    if (pack_request_->ready.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    auto request = std::move(*std::exchange(pack_request_, {}));
    if (!can_control(request.sender, "reload")) return;
    const auto fail = [&](std::string message) {
        control_reply(request.sender, protocol::nbt::colored_text(std::move(message), "red"), out);
    };
    if (!saving) return fail("Reload needs a checkpoint.");
    ApplyPacks apply;
    try {
        apply = request.ready.get();
    } catch (const std::exception& e) {
        std::cerr << "Data pack reload failed. " << e.what() << '\n';
        return fail("Cannot read the selected data packs.");
    }
    if (prefix_ || !waiting_commands_.empty() || !pending_reward_functions_.empty() || commands_.size())
        return fail("Data pack reload needs a completed tick. Try again.");
    // Build all new indices and all packets before letting the world
    // publish a new generation. No frame is sent by the preparation.
    std::unique_ptr<Sessions> draft;
    struct Update {
        std::set<std::size_t> visible;
        net::Frame settings, recipes, advancements;
    };
    std::map<net::ConnId, Update> updates;
    net::Frame tags, recipes;
    const auto prepare = [&](std::shared_ptr<const server::ServerData> next) -> PackStatus {
        auto config = config_;
        config.data = std::move(next);
        config.presentation_fault = {};
        const auto frame = [&](const net::Bytes& bytes) {
            if (bytes.size() > protocol::FrameLimits{}.max_frame / 2)
                throw std::length_error("Data pack update exceeds the packet limit.");
            return out.share(bytes);
        };
        if (config.command_help && config.command_help->extra.operations &&
            (!config.local_command_tree || config.command_help->extra.loot != !config.data->game->reward_tables.empty())) {
            auto extra = config.command_help->extra;
            extra.loot = !config.data->game->reward_tables.empty();
            for (std::uint8_t level = 0; level < config.permission_help.size(); ++level) {
                extra.permission = level;
                const auto menu = operator_menu(bundle_, difficulty_, true, true, extra);
                config.permission_help[level] = menu.help;
                config.permission_trees[level] = frame(menu.packet);
            }
            config.command_help = config.permission_help.back();
            config.local_command_tree = config.permission_trees.back();
        }
        draft = std::make_unique<Sessions>(bundle_, std::move(config), commands_);
        auto& wire = draft->wire_;
        const auto& data = *draft->config_.data;
        tags = frame(wire.update_tags(data.tags, true));
        recipes = frame(draft->recipe_data());
        const auto& book = *data.recipe_book;
        const auto number = [&](auto i) { return item_number(i); };
        for (const auto& [uuid, state] : books_) {
            auto saved = server::save_book(*config_.data->recipe_book, state);
            if (!saved || !state.earned.empty()) return std::unexpected("Unsettled player progress.");
            auto& changed = draft->books_[uuid];
            changed = server::restore_book(book, *saved);
            changed.dirty = state.dirty;
        }
        for (const auto& [id, player] : players_) {
            if (!clients_.at(id).used.empty()) return std::unexpected("Pending recipe use.");
            auto& update = updates[id];
            auto& state = draft->books_.at(player.profile.uuid);
            std::vector<server::Wire::BookEntry> entries;
            for (const auto index : state.known)
                entries.push_back({static_cast<std::int32_t>(index), &book.recipes.at(index),
                                   static_cast<std::uint8_t>(state.highlighted.contains(index) ? 2 : 0)});
            update.settings = frame(wire.recipe_book_settings(state.settings));
            update.recipes = frame(wire.recipe_book_add(entries, true, number));
            auto change = server::advancement_changes(book, state, update.visible, true);
            change.notify = false;
            update.advancements = frame(wire.update_advancements(book, state, change, number));
        }
        return {};
    };
    const auto status = apply(next_ticket(), prepare);
    if (!status) {
        std::cerr << "Data pack reload failed. " << status.error() << '\n';
        if (status.error().starts_with("World generation is fixed") && status.error().size() <= 1024)
            return fail(status.error());
        return fail("Data pack reload failed. The previous packs are still active.");
    }
    if (!draft) throw std::logic_error("data packs committed without client preparation");
    config_.data = std::move(draft->config_.data);
    config_.tool_seed = draft->config_.tool_seed;
    config_.permission_trees = std::move(draft->config_.permission_trees);
    config_.permission_help = std::move(draft->config_.permission_help);
    config_.command_help = std::move(draft->config_.command_help);
    config_.local_command_tree = std::move(draft->config_.local_command_tree);
    wire_.take_components(std::move(draft->wire_));
    view_.game_data(config_.data->game.get());
    recipes_ = std::move(draft->recipes_);
    rules_ = std::move(draft->rules_);
    displays_ = std::move(draft->displays_);
    books_ = std::move(draft->books_);
    packs_changed_ = true;
    for (auto& [id, update] : updates) {
        auto& c = clients_.at(id);
        c.visible_advancements = std::move(update.visible);
        c.advancement_tab.reset();
        c.advancement_sync = true;
        if (view_.columns().standard_registry(id)) out.send(id, tags);
        out.send(id, recipes);
        out.send(id, update.settings);
        out.send(id, update.recipes);
        out.send(id, update.advancements);
        permission_update(players_.at(id), out, false);
    }
    control_reply(request.sender, Tag::string("Data packs reloaded."), out);
}
} // namespace circuit::view
