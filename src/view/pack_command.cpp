// SPDX-License-Identifier: AGPL-3.0-only
#include "pack_answer.hpp"
#include "operation_feedback.hpp"
#include "command_feedback.hpp"
#include "command_node.hpp"
#include "title.hpp"
#include "../server/pack_reload.hpp"
#include "../server/text_component.hpp"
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

using namespace command_feedback;

Tag label(const std::string& name, const std::string& description, bool enabled, bool modern) {
    const bool base = !name.starts_with("file/"), feature = base && name != "vanilla";
    auto source = typed_arguments("pack.nameAndSource",
        {Tag::string(name), translated(feature ? "pack.source.feature" : base ? "pack.source.builtin" : "pack.source.world")}, modern);
    source.set("color", Tag::string("gray"));
    auto out = typed_arguments("chat.square_brackets", {std::move(source)}, modern);
    out.set("color", Tag::string(enabled ? "green" : "red"));
    out.set("insertion", Tag::string(base ? name : "\"" + name + "\""));
    auto lines = Tag::compound();
    lines.set("text", Tag::string(""));
    if (base) {
        auto parts = Tag::list(TagType::compound);
        const auto plain = [&](const std::string& words) {
            auto part = Tag::compound();
            part.set("", Tag::string(words));
            parts.push(std::move(part));
        };
        if (feature) plain(name);
        else parts.push(translated("dataPack.vanilla.name"));
        plain("\n");
        parts.push(translated("dataPack." + name + ".description"));
        lines.set("extra", std::move(parts));
    } else lines.set("extra", strings({std::string_view(name).substr(5), "\n", description}));
    auto hover = Tag::compound();
    hover.set("action", Tag::string("show_text"));
    hover.set(modern ? "value" : "contents", std::move(lines));
    out.set(modern ? "hover_event" : "hoverEvent", std::move(hover));
    return out;
}

std::string pack_name(server::CommandReader& in) {
    if (!in.peek().starts_with('"')) return std::string(in.word());
    std::istringstream input{std::string(in.text().substr(in.cursor()))};
    std::string name;
    if (!(input >> std::quoted(name))) in.fail("parsing.quote.expected.end");
    else in.skip(input.eof() ? in.text().size() - in.cursor() : static_cast<std::size_t>(input.tellg()));
    return name;
}
} // namespace

std::vector<std::string> Sessions::pack_list(bool enabled) const {
    Names current;
    if (!config_.reload || !config_.data || !config_.data->packs) return current;
    const auto& stack = *config_.data->packs;
    const auto own = stack.has_vanilla() ? 1 + data::split_experiments(stack.builtin_experiment()).size() : 0;
    for (const auto& pack : stack.packs()) current.push_back((current.size() < own ? "" : "file/") + pack.name);
    // An active pack whose files are gone is no longer listed.
    if (packs_scanned_ && config_.find_packs)
        std::erase_if(current, [&](const auto& name) { return name.starts_with("file/") && !std::ranges::contains(pack_catalogue_, name); });
    if (enabled) return current;
    auto available = pack_catalogue_;
    std::erase_if(available, [&](const auto& name) { return std::ranges::contains(current, name); });
    return available;
}

void Sessions::scan_packs() {
    packs_scanned_ = true;
    if (!config_.find_packs) return;
    pack_catalogue_.clear();
    for (auto& [name, description] : config_.find_packs()) {
        pack_catalogue_.push_back(name);
        pack_descriptions_[name] = std::move(description);
    }
}

std::optional<Tag> Sessions::pack_enchantment(const std::string& name) const {
    const auto* packs = config_.data && config_.data->packs ? &*config_.data->packs : nullptr;
    if (!packs || !packs->external("enchantment", name)) return {};
    const auto json = auth::Json::parse(packs->resources("enchantment")->at(name));
    const auto* words = json ? json->find("description") : nullptr;
    auto title = words ? server::text::read(*words, tables_) : std::nullopt;
    if (title && title->type() != TagType::compound) {
        auto text = Tag::compound();
        text.set("text", std::move(*title));
        title = std::move(text);
    }
    const auto* curses = packs->tag("enchantment", "minecraft:curse");
    if (title && !title->find("color") && curses && std::ranges::contains(*curses, name)) title->set("color", Tag::string("red"));
    return title;
}

Sessions::PackAnswer Sessions::plan_pack(std::string_view text, std::size_t at, int permission, const server::text::Source* texts) {
    PackAnswer answer;
    // A choice is made among the packs of the last look at the folder.
    server::CommandReader in(text, at);
    const bool reload = in.token() == "reload";
    for (const auto& pack : config_.data->packs->packs())
        pack_descriptions_["file/" + pack.name] = pack.description;
    if (!packs_scanned_ || reload || text.substr(at).starts_with("datapack list")) scan_packs();
    auto current = pack_list(true);
    const auto available = pack_list(false);
    const bool modern = bundle_.protocol == 772;
    const auto display = [&](const auto& name, bool enabled = true) {
        return label(name, pack_descriptions_[name], enabled, modern);
    };
    const auto list = [&](const Names& names, bool enabled) {
        const std::string key = enabled ? "commands.datapack.list.enabled." : "commands.datapack.list.available.";
        const auto count = static_cast<std::int32_t>(names.size());
        answer.result += count;
        if (names.empty()) return translated(key + "none");
        Tag joined;
        if (names.size() == 1) joined = display(names.front(), enabled);
        else {
            auto parts = Tag::list(TagType::compound);
            // Include hover descriptions in the reply limit.
            server::text::Budget budget{.bytes = protocol::FrameLimits{}.max_frame / 4};
            for (const auto& name : names) {
                auto part = display(name, enabled);
                if (!budget.spend(part)) return Tag::string("Too many pack names to display.");
                if (!parts.items().empty()) parts.push(protocol::nbt::colored_text(", ", "gray"));
                parts.push(std::move(part));
            }
            joined = Tag::compound();
            joined.set("text", Tag::string(""));
            joined.set("extra", std::move(parts));
        }
        return typed_arguments(key + "success", {Tag::int_(count), std::move(joined)}, modern);
    };
    if (reload) {
        in.finish();
        for (const auto& name : available)
            if (!std::ranges::contains(config_.disabled_packs, name)) current.push_back(name);
        if (in.ok()) answer.replies.push_back(translated("commands.reload.success"));
    } else {
        in.need();
        const bool creates = modern && permission >= 4;
        const auto action = creates ? in.literal({"list", "enable", "disable", "create"}) : in.literal({"list", "enable", "disable"});
        if (creates && action == 3) {
            in.need();
            const auto name = pack_name(in);
            in.need();
            if (!in.ok()) {
                answer.failure = in.failure();
                return answer;
            }
            const ResolveText shown = [&](const Tag& form) -> std::expected<Tag, command_feedback::CommandError> {
                if (!texts) {
                    answer.reads_world = true;
                    return Tag::string("");
                }
                auto read = server::text::resolve(form, *texts, tables_);
                if (!read) return std::unexpected(command_feedback::CommandError{translated(std::string(read.error()))});
                return std::move(*read);
            };
            const auto description = command_component(text.substr(in.cursor()), in.cursor(), modern, &shown);
            if (answer.reads_world) return answer;
            if (!description) {
                const auto& [reason, cursor] = description.error();
                server::CommandFailure failure{reason.find("translate")->text(), {}, cursor};
                if (const auto* with = reason.find("with"))
                    for (const auto& part : with->items())
                        if (part.type() == TagType::string) failure.arguments.push_back(part.text());
                answer.failure = std::move(failure);
                return answer;
            }
            const auto fault = server::new_pack_fault(name);
            const auto made = !fault.empty() ? server::NewPack::failed
                : config_.create_pack ? config_.create_pack(name, server::new_pack_meta(*description, bundle_.schema.data_pack_format))
                                      : server::NewPack::failed;
            if (made == server::NewPack::created) {
                packs_scanned_ = false;
                answer.result = 1;
                answer.replies.push_back(translated("commands.datapack.create.success", strings({name})));
            } else answer.failure = server::CommandFailure{!fault.empty() ? std::string(fault)
                : made == server::NewPack::exists ? "commands.datapack.create.already_exists" : "commands.datapack.create.io_failure", {name}};
            return answer;
        }
        if (action == 0) {
            const auto which = in.more() ? in.literal({"enabled", "available"}) : 2;
            in.finish();
            if (in.ok()) {
                if (which != 1) answer.replies.push_back(list(current, true));
                if (which != 0) answer.replies.push_back(list(available, false));
            }
            answer.failure = in.failure();
            return answer;
        }
        const bool enable = action == 1;
        in.need();
        const auto name = pack_name(in);
        const auto order = enable && in.more() ? in.literal({"first", "last", "before", "after"}) : 1;
        std::string relative;
        if (order >= 2) {
            in.need();
            relative = pack_name(in);
        }
        in.finish();
        // An external pack with the same name still uses the file/ prefix.
        // The experiments the world was created without stay out of reach.
        const auto locked = [&](const auto& id) {
            return config_.data->packs->has_vanilla() && std::ranges::contains(data::experiment_names, std::string_view(id)) &&
                   !std::ranges::contains(current, id) && !std::ranges::contains(available, id);
        };
        const auto known = [&](const auto& id) {
            return std::ranges::contains(current, id) || std::ranges::contains(available, id) || locked(id);
        };
        if (!known(name)) in.refuse("commands.datapack.unknown", {name});
        if (enable == std::ranges::contains(current, name))
            in.refuse(enable ? "commands.datapack.enable.failed" : "commands.datapack.disable.failed", {name});
        if (enable && locked(name))
            in.refuse("commands.datapack.enable.failed.no_flags", {name, "minecraft:" + name});
        if (in.ok() && enable) {
            auto pos = order == 0 ? current.begin() : current.end();
            if (order >= 2) {
                pos = std::ranges::find(current, relative);
                if (!known(relative)) in.refuse("commands.datapack.unknown", {relative});
                else if (pos == current.end()) in.refuse("commands.datapack.disable.failed", {relative});
                else if (relative != "vanilla" && !relative.starts_with("file/"))
                    in.refuse("commands.datapack.disable.failed.feature", {relative});
                else if (order == 3) ++pos;
            }
            // The verified jar must stay first in a Circuit world.
            while (pos != current.end() && !pos->starts_with("file/")) ++pos;
            current.insert(pos, name);
        } else if (in.ok()) {
            // The features of a world are fixed, and so are their packs.
            if (!name.starts_with("file/")) in.refuse(name == "vanilla" ? "commands.datapack.disable.failed" : "commands.datapack.disable.failed.feature", {name});
            else std::erase(current, name);
        }
        if (in.ok()) {
            answer.result = static_cast<std::int32_t>(current.size());
            answer.replies.push_back(typed_arguments(enable ? "commands.datapack.modify.enable" : "commands.datapack.modify.disable",
                                                     {display(name)}, modern));
        }
    }
    if (!in.ok()) answer.failure = in.failure();
    else {
        std::erase_if(current, [](const auto& name) { return !name.starts_with("file/"); });
        answer.selection = std::move(current);
    }
    return answer;
}

bool Sessions::pack_command(const Player& sender, std::string_view text, net::Outbox& out) {
    if (permission(sender) < 2 || !current_roster(sender) || !has_book() || !config_.data->packs) return true;
    auto answer = plan_pack(text, 0, permission(sender));
    if (answer.reads_world) return false;
    if (answer.failure) {
        const bool modern = bundle_.protocol == 772;
        auto error = diagnostic(text, command_failure(*answer.failure, modern), modern);
        control_reply(sender.id, error.message, out);
        if (error.context) control_reply(sender.id, *error.context, out);
        return true;
    }
    if (answer.selection && pack_request_) {
        control_reply(sender.id, Tag::string("A data pack reload is already pending."), out);
        return true;
    }
    for (const auto& line : answer.replies) control_reply(sender.id, line, out);
    if (answer.selection) request_packs(sender.id, std::move(*answer.selection), out);
    return true;
}

void Sessions::request_packs(net::ConnId sender, Names names, net::Outbox& out) {
    try {
        pack_request_.emplace(sender, config_.reload(names));
    } catch (const std::exception& e) {
        std::cerr << "Data pack reload failed. " << e.what() << '\n';
        control_reply(sender, Tag::string("Cannot start the data pack reload."), out);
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
    scan_packs();
    config_.disabled_packs = pack_list(false);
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
}
} // namespace circuit::view
