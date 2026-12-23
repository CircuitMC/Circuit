// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include "command_error.hpp"
#include "data_command.hpp"
#include "command_feedback.hpp"
#include "../server/command_target.hpp"
#include "../server/server_data.hpp"
#include "../server/container_command.hpp"
#include "../server/item_predicate.hpp"
#include "../server/item_argument.hpp"
#include "command_help.hpp"
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/rng.hpp>
#include "../server/potion_label.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <charconv>

namespace circuit::view {
namespace {
using namespace contracts;
using namespace command_feedback;
namespace items = gameplay::items;
using Slot = server::ItemSlot;
using Fields = std::span<const std::string_view>;

Tag wrapped(Tag field) {
    auto result = Tag::compound();
    result.set("", std::move(field));
    return result;
}

std::expected<int, CommandError> read_count(std::string_view token, std::size_t start,
                                           int minimum, int maximum, bool modern) {
    const auto num = token.substr(0, token.find_first_not_of("0123456789.-"));
    if (num.empty()) return std::unexpected(CommandError{translated("parsing.int.expected"), start});
    int count{};
    const auto [end, error] = std::from_chars(num.data(), num.data() + num.size(), count);
    if (error != std::errc{} || end != num.data() + num.size())
        return std::unexpected(CommandError{translated("parsing.int.invalid", strings({num})), start});
    if (count < minimum || count > maximum)
        return std::unexpected(CommandError{numeric_arguments(
            count < minimum ? "argument.integer.low" : "argument.integer.big",
            {count < minimum ? minimum : maximum, count}, modern), start});
    if (num != token)
        return std::unexpected(CommandError{translated("command.expected.separator"), start + num.size()});
    return count;
}

struct ClearRequest {
    server::ItemMatcher matcher;
    int limit{INT32_MAX};
};

std::expected<ClearRequest, CommandError> parse_clear(std::string_view text, Fields args, bool modern,
                                                      const protocol::ContentTables& tables,
                                                      const server::ServerData* data, const protocol::ComponentContext* context) {
    const auto at = [&](std::size_t i) -> std::size_t { return args[i].data() - text.data(); };
    const auto unexpected = [&](std::size_t i) {
        return std::unexpected(CommandError{translated("command.unknown.argument"), i});
    };
    if (text.ends_with(' ')) return unexpected(text.size() - 1);
    if (const auto gap = text.find("  "); gap != text.npos && (!context || args.size() < 3 || gap < at(2)))
        return unexpected(gap + 1);
    ClearRequest query;
    if (args.size() > 1 && args[1].starts_with('@') && !server::valid_player_selector(args[1], true)) {
        if (const auto error = server::player_selector_error(args[1]))
            return std::unexpected(CommandError{translated(std::string(error->reason)), at(1) + error->offset});
        return unexpected(at(1));
    }
    if (args.size() < 3) return query;

    std::size_t consumed = args[2].size();
    const auto predicate = context
        ? server::parse_item_filter(text.substr(at(2)), tables, context, consumed)
        : server::parse_item_predicate(args[2], tables);
    if (!predicate) {
        const auto& error = predicate.error();
        auto message = translated(std::string(error.key), error.name.empty() ? Tag{} : strings({error.name}));
        return std::unexpected(CommandError{std::move(message), at(2) + error.offset});
    }
    const auto filter = predicate->bind(data && data->packs ? &*data->packs : nullptr, context);
    if (!filter)
        return std::unexpected(CommandError{translated("arguments.item.tag.unknown", strings({predicate->tag})),
                                            at(2) + consumed});
    query.matcher = *filter;
    if (const auto gap = text.find("  ", at(2) + consumed); gap != text.npos) return unexpected(gap + 1);
    std::size_t amount_index = 3;
    while (amount_index < args.size() && at(amount_index) < at(2) + consumed) ++amount_index;
    if (args.size() > amount_index) {
        const auto amount = read_count(args[amount_index], at(amount_index), 0, INT32_MAX, modern);
        if (!amount) return std::unexpected(amount.error());
        query.limit = *amount;
        if (args.size() > amount_index + 1) return unexpected(at(amount_index + 1));
    }
    return query;
}

struct Quantity {
    ItemStack stack;
    int count;
};

std::expected<Quantity, CommandError> read_item(std::string_view text, std::size_t start, int limit,
                                               const protocol::ContentTables& tables, const server::Wire& wire) {
    const auto input = text.substr(start);
    const auto token = input.substr(0, input.find(' '));
    auto parsed = token == "minecraft:air" || token == "air"
        ? std::expected<server::ItemArgument, server::ItemArgumentError>{server::ItemArgument{{}, token.size()}}
        : server::item_argument(input, tables, wire.components(), wire.component_context());
    if (!parsed) {
        const auto& error = parsed.error();
        if (error.kind == server::ItemArgumentError::unknown_item) {
            const auto id = input.substr(0, input.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._:/-"));
            const auto name = (id.contains(':') ? "" : "minecraft:") + std::string(id);
            return std::unexpected(CommandError{translated("argument.item.id.invalid", strings({name})), start});
        }
        auto reason = error.kind == server::ItemArgumentError::separator
            ? translated("command.expected.separator")
            : Tag::string("Invalid or unsupported item component.");
        return std::unexpected(CommandError{std::move(reason), start + error.offset});
    }
    int count = 1;
    if (const auto at = input.find_first_not_of(' ', parsed->consumed); at != input.npos) {
        const auto token = input.substr(at, input.find(' ', at) - at);
        const auto amount = read_count(token, start + at, 1, limit, tables.protocol() == 772);
        if (!amount) return std::unexpected(amount.error());
        count = *amount;
        if (const auto rest = input.find_first_not_of(' ', at + token.size()); rest != input.npos)
            return std::unexpected(CommandError{translated("command.unknown.argument"), start + rest});
    }
    return Quantity{std::move(parsed->stack), count};
}

struct Replacement {
    Slot destination;
    ItemStack stack{};
    std::string_view source{};
    Slot origin{};
    Fields block{}, target{};
};

std::expected<Replacement, CommandError> parse(std::string_view text, Fields args, bool modern,
                                               const protocol::ContentTables& tables, const server::Wire* wire,
                                               bool allow_blocks, bool allow_target) {
    const auto at = [&](std::size_t index) -> std::size_t {
        return index < args.size() ? args[index].data() - text.data() : text.size();
    };
    const auto unexpected = [&](std::size_t index) {
        return std::unexpected(CommandError{translated(index < args.size() ? "command.unknown.argument" :
                                                     "command.unknown.command"), at(index)});
    };
    const auto unknown_slot = [&](std::size_t index) {
        return std::unexpected(CommandError{translated("slot.unknown", strings({args[index]})),
                                            at(index) + args[index].size()});
    };
    if (args.size() <= 1 || args[1] != "replace") return unexpected(1);
    if (args.size() <= 2) return unexpected(2);
    const bool block = allow_target && args[2] == "block";
    if (!block && args[2] != "entity") return unexpected(2);
    const std::size_t index = block ? 6 : 4;
    if (args.size() <= index) return unexpected(args.size());
    const auto slot = server::parse_item_slot(args[index], modern);
    if (!slot) return unknown_slot(index);
    Replacement request{*slot};
    if (block) {
        request.target = args.subspan(3, 3);
        const auto local = std::ranges::count_if(request.target, [](auto token) { return token.starts_with('^'); });
        if (local && local != 3) return std::unexpected(CommandError{translated("argument.pos.mixed"), at(3)});
    }
    // Both destinations use the same suffix. Token pointers still name
    // the original text when producing parse diagnostics.
    args = args.subspan(index + 1);
    if (args.empty()) return unexpected(0);
    if (args[0] == "from") {
        if (allow_blocks && args.size() > 1 && args[1] == "block") {
            if (args.size() <= 5) return unexpected(args.size());
            const auto origin = server::parse_item_slot(args[5], modern);
            if (!origin) return unknown_slot(5);
            if (args.size() != 6) return unexpected(6);
            request.block = args.subspan(2, 3);
            request.origin = *origin;
            return request;
        }
        if (args.size() <= 1 || args[1] != "entity") return unexpected(1);
        if (args.size() <= 3) return unexpected(args.size());
        if (args[2].starts_with('@') && !server::valid_player_selector(args[2], false)) {
            if (server::valid_player_selector(args[2], true))
                return std::unexpected(CommandError{translated("argument.entity.toomany"), 0});
            return unexpected(2);
        }
        const auto origin = server::parse_item_slot(args[3], modern);
        if (!origin) return unknown_slot(3);
        if (args.size() != 4) return unexpected(4);
        request.source = args[2];
        request.origin = *origin;
        return request;
    }
    if (args[0] != "with") return unexpected(0);
    if (args.size() <= 1) return unexpected(1);
    if (wire && args[1].contains('[')) {
        auto parsed = read_item(text, at(1), max_stack_size, tables, *wire);
        if (!parsed) return std::unexpected(parsed.error());
        const auto limit = items::max_stack(parsed->stack);
        if (parsed->count > limit) {
            auto values = Tag::list(TagType::compound);
            values.push(wrapped(Tag::string(std::string(items::info(parsed->stack.item)->name))));
            values.push(wrapped(Tag::int_(limit)));
            return std::unexpected(CommandError{translated("arguments.item.overstacked", std::move(values))});
        }
        request.stack = std::move(parsed->stack);
        request.stack.count = static_cast<std::uint8_t>(parsed->count);
        return request;
    }
    auto token = args[1];
    const auto path = token.substr(0, token.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._:/-"));
    const std::string name = (path.contains(':') ? "" : "minecraft:") + std::string(path);
    const auto item = items::by_name(name);
    const bool air = name == "minecraft:air";
    if ((!item || !tables.item_id(name)) && !air)
        return std::unexpected(CommandError{translated("argument.item.id.invalid", strings({name})), at(1)});
    if (path != token)
        return std::unexpected(CommandError{translated("command.expected.separator"), at(1) + path.size()});
    int count = 1;
    if (args.size() > 2) {
        const auto amount = read_count(args[2], at(2), 1, max_stack_size, modern);
        if (!amount) return std::unexpected(amount.error());
        count = *amount;
        if (args.size() != 3) return unexpected(3);
    }
    const auto limit = air ? 1 : items::max_stack(*item);
    if ((block || !air) && count > limit) {
        auto values = Tag::list(TagType::compound);
        values.push(wrapped(Tag::string(name)));
        values.push(wrapped(Tag::int_(limit)));
        return std::unexpected(CommandError{translated("arguments.item.overstacked", std::move(values))});
    }
    if (!air) request.stack = {*item, static_cast<std::uint8_t>(count)};
    return request;
}

Tag item_label(const ItemStack& stack, bool modern, const protocol::ContentTables& tables,
               const server::Wire* wire = nullptr) {
    const std::string id(stack.empty() ? "minecraft:air" : items::info(stack.item)->name);
    auto label = Tag::compound();
    auto extra = Tag::list(TagType::compound);
    const auto prefix = tables.block_id(id) ? "block.minecraft." : "item.minecraft.";
    std::string key = prefix + id.substr(id.find(':') + 1);
    if (wire && (stack.item == items::tipped_arrow || stack.item == items::potion ||
                 stack.item == items::splash_potion || stack.item == items::lingering_potion)) {
        key += ".effect.";
        key += server::potion_suffix(wire->components(), stack.components);
    }
    extra.push(translated(std::move(key)));
    label.set("extra", std::move(extra));
    label.set("text", Tag::string(""));
    auto args = Tag::list(TagType::compound);
    args.push(std::move(label));
    auto result = Tag::compound();
    auto hover = Tag::compound();
    if (!stack.empty()) {
        auto contents = Tag::compound();
        if (wire && (stack.damage || !stack.components.empty())) {
            auto parts = server::item_components(stack, tables, wire->components(), wire->component_context());
            if (parts) contents.set("components", std::move(*parts));
        }
        contents.set("count", Tag::int_(stack.count));
        if (modern) contents.set("action", Tag::string("show_item"));
        contents.set("id", Tag::string(id));
        if (modern) hover = std::move(contents);
        else {
            hover.set("contents", std::move(contents));
            hover.set("action", Tag::string("show_item"));
            result.set("hoverEvent", std::move(hover));
        }
    }
    result.set("with", std::move(args));
    if (!stack.empty()) {
        const bool enchanted = wire && !wire->components().enchantments_of(stack.components, false).empty();
        const auto color = stack.item == items::experience_bottle ? "yellow" : "white";
        result.set("color", Tag::string(enchanted ? "aqua" : color));
        if (modern) result.set("hover_event", std::move(hover));
    }
    result.set("translate", Tag::string("chat.square_brackets"));
    return result;
}
} // namespace

void Sessions::replace_slot(const Player& player, std::uint8_t slot, const ItemStack& stack) {
    const auto admission = commands_.admit(SetPlayerSlot{player.key(), slot, stack}, player.dimension).value();
    actions_.emplace(admission, Action{.id = player.id, .replace_slot = slot});
    if (config_.tool_seed) {
        auto& client = clients_.at(player.id);
        client.hands(admission).slots[slot] = stack;
        if (slot >= hotbar_first) client.pending_wear.slots[slot - hotbar_first] = {};
    }
}

void Sessions::refresh_result(net::ConnId id, net::Outbox& out) {
    if (!find(id)) return;
    auto& client = clients_.at(id);
    if (client.window || client.transfer || client.awaiting_resume) return;
    client.state = (client.state + 1) & 32767;
    out.send(id, wire_.container_slot(0, client.state, 0, stack(client.items[0])));
}

void Sessions::clear_command(Player& sender, std::string_view text, Fields args,
                             const runtime::Engine& engine, net::Outbox& out) {
    if (!config_.allow_local_commands || !offline_roster(sender) || illegal_chat_text(text)) return;
    const bool modern = bundle_.protocol == 772;
    const auto fail = [&](const CommandError& error) {
        const auto reply = diagnostic(text, error, modern);
        out.send(sender.id, wire_.system_chat(reply.message));
        if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
    };
    const auto unavailable = [&](std::string message) {
        out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text(std::move(message), "red")));
    };
    const auto filter = parse_clear(text, args, modern, tables_, config_.data.get(),
                                    bundle_.rules->id == portal_rules ? &wire_.component_context() : nullptr);
    if (!filter) return fail(filter.error());
    const std::string_view token = args.size() == 1 ? "@s" : args[1];
    const auto targets = server::select_command_audience(token, sender.key(), command_roster(token), selector_scores(token));
    if (targets.empty()) return fail({translated("argument.entity.notfound.player")});

    struct Change {
        net::ConnId id;
        std::uint8_t index;
        ItemStack stack;
    };
    std::vector<Change> changes;
    std::vector<net::ConnId> selected;
    std::int64_t total{};
    // Use only published inventories. Preflight the entire group before
    // submitting any slot or spending a menu revision, including queries.
    for (auto key : targets) {
        const auto id = online_.at({key.hi, key.lo});
        const auto& player = players_.at(id);
        if (!offline_roster(player)) return fail({translated("argument.entity.notfound.player")});
        const auto inventory = command_inventory(player, engine);
        if (!inventory) return unavailable("Player inventory is not yet available.");
        if (inventory->drag_stage || inventory->viewing || clients_.at(id).window ||
            !inventory->cursor.empty() || std::any_of(inventory->slots.begin(), inventory->slots.begin() + 5,
                                                     [](const auto& item) { return !item.empty(); }))
            return unavailable("Close the inventory and empty the crafting grid first.");
        selected.push_back(id);

        // A positive limit applies separately to every target. Inventory
        // order starts with the hotbar, unlike the player's menu slots.
        int remaining = filter->limit;
        for (int slot = 0; slot <= 40; ++slot) {
            const auto index = static_cast<std::uint8_t>(slot < 9 ? hotbar_first + slot :
                                slot < 36 ? slot : slot < 40 ? 44 - slot : offhand_slot);
            const auto& stack = inventory->slots[index];
            if (!filter->matcher.matches(stack)) continue;
            if (!filter->limit) {
                total += stack.count;
                continue;
            }
            if (!commands_.can_admit(changes.size() + 1)) return unavailable("Command queue is full.");
            const auto take = std::min<int>(remaining, stack.count);
            auto next = stack.count == take ? ItemStack{} : stack;
            if (!next.empty()) next.count -= take;
            changes.push_back({id, index, std::move(next)});
            total += take;
            remaining -= take;
            if (!remaining) break;
        }
    }
    if (total > INT32_MAX || selected.size() > INT32_MAX) return unavailable("Too many items or players.");
    const auto& first = players_.at(selected.front());
    const bool single = selected.size() == 1;
    const auto count = static_cast<int>(total);
    const auto size = static_cast<int>(selected.size());
    // The personal result slot is refreshed even for an empty match and
    // for the read-only limit zero. These paths create no world commands.
    if (changes.empty())
        for (const auto id : selected) refresh_result(id, out);
    if (!total) {
        if (single) return fail({translated("clear.failed.single", strings({first.profile.name}))});
        return fail({numeric_arguments("clear.failed.multiple", {size}, modern)});
    }
    std::string key = filter->limit ? "commands.clear.success." : "commands.clear.test.";
    Tag label;
    if (single) {
        auto fields = Tag::list(TagType::compound);
        fields.push(wrapped(Tag::int_(count)));
        fields.push(display_name(first, modern));
        label = Tag::compound();
        label.set("with", std::move(fields));
        label.set("translate", Tag::string(key + "single"));
    } else {
        label = numeric_arguments(key + "multiple", {count, size}, modern);
    }
    auto reply = wire_.system_chat(label);
    if (changes.empty()) {
        out.send(sender.id, reply);
        return;
    }
    const auto start = commands_.next_admission();
    for (const auto& change : changes) replace_slot(players_.at(change.id), change.index, change.stack);
    PlayerNotice notice{start, commands_.next_admission() - 1, sender.id, std::move(reply), PlayerNotice::Kind::clear};
    notice.results = std::move(selected);
    player_notices_.push_back(std::move(notice));
}

void Sessions::give_command(Player& sender, std::string_view text, Fields args,
                            const runtime::Engine& engine, net::Outbox& out) {
    if (!config_.allow_local_commands || !offline_roster(sender) || illegal_chat_text(text)) return;
    const bool modern = bundle_.protocol == 772;
    const auto fail = [&](const CommandError& error) {
        const auto response = diagnostic(text, error, modern);
        out.send(sender.id, wire_.system_chat(response.message));
        if (response.context) out.send(sender.id, wire_.system_chat(*response.context));
    };
    const auto refuse = [&](std::string message) {
        out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text(std::move(message), "red")));
    };
    if (args.size() < 3) return fail({translated("command.unknown.command"), text.size()});
    const auto request = read_item(text, args[2].data() - text.data(), INT32_MAX, tables_, wire_);
    if (!request) return fail(request.error());
    const auto& [stack, count] = *request;
    // Giving air is an acknowledged no-op. It still has an amount
    // limit, but there is no inventory entry or admission for it.
    const int limit = stack.empty() ? 1 : items::max_stack(stack);
    const auto too_many = count > 100 * limit;
    auto arguments = Tag::list(TagType::compound);
    arguments.push(wrapped(Tag::int_(too_many ? 100 * limit : count)));
    arguments.push(item_label(stack, modern, tables_, &wire_));
    if (too_many) return fail({translated("commands.give.failed.toomanyitems", std::move(arguments))});
    const auto token = args[1];
    const auto targets = server::select_command_audience(token, sender.key(), command_roster(token), selector_scores(token));
    const auto missing = [&] { return fail({translated("argument.entity.notfound.player")}); };
    if (targets.empty()) return missing();

    // Validate the entire group before admitting a write. The preview
    // feeds later actions in this batch. The simulation decides which
    // portions fit and assigns every remaining stack to its recipient.
    struct Grant {
        net::ConnId id;
        std::vector<std::pair<std::uint8_t, ItemStack>> slots{};
    };
    std::vector<Grant> grants;
    for (auto key : targets) {
        const auto id = online_.at({key.hi, key.lo});
        const auto& player = players_.at(id);
        if (!offline_roster(player)) return missing();
        if (stack.empty()) continue;
        auto inventory = command_inventory(player, engine);
        if (!inventory || player.held >= 9 || clients_.at(id).window || inventory->viewing ||
            inventory->drag_stage || !inventory->cursor.empty() || inventory->avatar->sleeping_at ||
            inventory->avatar->dimension != player.dimension)
            return refuse("Player inventory is not yet available.");
        if (!commands_.can_admit(grants.size() + 1)) return refuse("Command queue is full.");
        auto& grant = grants.emplace_back(id);
        if (!config_.tool_seed) continue;
        const auto before = inventory->slots;
        for (int left = count; left > 0; left -= limit) {
            auto portion = stack;
            portion.count = static_cast<std::uint8_t>(std::min(left, limit));
            if (!gameplay::player::insert(*inventory, std::move(portion), hotbar_first + player.held).empty()) break;
        }
        for (std::uint8_t i = 9; i <= offhand_slot; ++i)
            if (before[i] != inventory->slots[i]) grant.slots.emplace_back(i, inventory->slots[i]);
    }
    // Both versions use the single key with an integer final argument
    // instead of a display name when more than one player was selected.
    const auto first_key = targets.front();
    const auto& first_player = players_.at(online_.at({first_key.hi, first_key.lo}));
    arguments.push(targets.size() == 1 ? display_name(first_player, modern) :
                                          wrapped(Tag::int_(static_cast<std::int32_t>(targets.size()))));
    auto reply = Tag::compound();
    reply.set("with", std::move(arguments));
    reply.set("translate", Tag::string("commands.give.success.single"));
    if (stack.empty()) {
        out.send(sender.id, wire_.system_chat(reply));
        return;
    }
    const auto first = commands_.next_admission();
    auto unit = stack;
    unit.count = 1;
    for (const auto& grant : grants) {
        const auto& p = players_.at(grant.id);
        const auto key = p.key();
        const auto seed = gameplay::Rng::derive_seed({config_.tool_seed.value_or(0), key.hi, key.lo, commands_.next_admission()});
        const auto admission = commands_.admit(PlayerGive{key, unit, static_cast<std::uint16_t>(count), seed, p.sneaking},
                                                p.dimension).value();
        actions_.emplace(admission, Action{.id = grant.id});
        auto& client = clients_.at(grant.id);
        for (const auto& [slot, value] : grant.slots) {
            client.hands(admission).slots[slot] = value;
            if (slot >= hotbar_first) client.pending_wear.slots[slot - hotbar_first] = {};
        }
    }
    player_notices_.push_back({first, commands_.next_admission() - 1, sender.id,
                               wire_.system_chat(reply), PlayerNotice::Kind::give});
}

void Sessions::item_command(Player& sender, std::string_view text, Fields args,
                            const runtime::Engine& engine, net::Outbox& out) {
    if (!config_.allow_local_commands || !offline_roster(sender) || illegal_chat_text(text)) return;
    const bool modern = bundle_.protocol == 772;
    const auto fail = [&](const CommandError& error) {
        const auto response = diagnostic(text, error, modern);
        out.send(sender.id, wire_.system_chat(response.message));
        if (response.context) out.send(sender.id, wire_.system_chat(*response.context));
    };
    const auto unavailable = [&](std::string message) {
        out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text(std::move(message), "red")));
    };
    const auto* wire = bundle_.rules->id == portal_rules && config_.command_help &&
                       give_command_enabled(*config_.command_help) ? &wire_ : nullptr;
    const auto& peer = clients_.at(sender.id);
    const auto command_source = [&](std::span<const server::CommandPlayer> roster) {
        return server::CommandSource{
            block_of(sender.position), bundle_, {}, game_rules_, engine, 0,
            !prefix_ && published_ == engine.time() ? std::optional{settled_admission_} : std::nullopt,
            peer.correction || peer.moving || peer.awaiting_resume || sender.awaiting_position,
            sender.dimension, nullptr, {config_.allow_local_commands, sender.profile.name, roster}};
    };
    if (args.front() == "data") {
        if (args.size() >= 3 && args[2] == "storage" && config_.command_help &&
            storage_commands(*config_.command_help)) {
            const auto roster = command_roster();
            return data_storage(sender, text, args, command_source(roster), out);
        }
        if (args.size() >= 4 && args[1] == "get" && args[2] == "entity" &&
            config_.command_help && player_data_commands(*config_.command_help)) {
            const auto target = args[3];
            if (target.starts_with('@') && !server::valid_player_selector(target, false) &&
                server::valid_player_selector(target, true))
                return fail({translated("argument.entity.toomany"), 0});
            auto* player = command_target(sender, target);
            if (!player || !offline_roster(*player)) return fail({translated("argument.entity.notfound.entity")});
            const auto inventory = command_inventory(*player, engine);
            const auto& client = clients_.at(player->id);
            if (!inventory || client.window || inventory->drag_stage || inventory->viewing)
                return unavailable("Player inventory is not yet available.");
            // Movement can be pending while slots are already safe to read.
            // Never combine the predicted position with a published avatar.
            const bool settled = published_ == engine.time() && settled_admission_ == commands_.next_admission() &&
                                 !client.correction && !client.moving && !player->awaiting_position;
            auto reply = player_data_query(args.subspan(4), *inventory, player->held, settled,
                                           display_name(*player, modern), tables_, wire_);
            out.send(sender.id, wire_.system_chat(reply));
            return;
        }
        const auto roster = command_roster();
        auto reply = block_data_query(args, command_source(roster), commands_, tables_, wire_);
        out.send(sender.id, wire_.system_chat(reply));
        return;
    }
    const bool allow_blocks = config_.command_help && block_source_commands(*config_.command_help);
    const bool allow_target = config_.command_help && block_target_commands(*config_.command_help);
    auto request = parse(text, args, modern, tables_, wire, allow_blocks, allow_target);
    if (!request) return fail(request.error());
    const auto missing = [&] { return fail({translated("argument.entity.notfound.entity")}); };
    const auto roster = command_roster(request->target.empty() ? args[3] : request->source);
    std::vector<PlayerKey> targets;
    if (request->target.empty()) {
        targets = server::select_command_audience(args[3], sender.key(), roster, selector_scores(args[3]));
        if (targets.empty()) return missing();
    }
    const auto ready = [&](const Player& player) {
        const auto& client = clients_.at(player.id);
        return !client.window && !client.transfer && !client.awaiting_resume && client.avatar &&
               !client.avatar->pending_death && !client.avatar->respawning && player.held < 9;
    };
    const auto busy = [&] { return unavailable("Player inventory is not yet available."); };

    const auto context = command_source(roster);
    const auto block_error = [&](const server::CommandSource::ItemError& error, int slot) {
        if (error.key.empty()) return unavailable("Block position or inventory is unavailable.");
        const auto key = std::string(error.key);
        if (const auto& p = error.position) return fail({numeric_arguments(key, {p->x, p->y, p->z}, modern)});
        if (error.key == "commands.item.source.no_such_slot" || error.key == "commands.item.target.no_such_slot")
            return fail({numeric_arguments(key, {slot}, modern)});
        return fail({translated(key)});
    };

    // Take a single committed copy before admitting a write, even when
    // the same slot occurs on both sides.
    auto& stack = request->stack;
    if (!request->block.empty()) {
        const auto slot = request->origin.number;
        auto copied = server::resolve_container_slot(request->block, slot, context, commands_, false);
        if (!copied) return block_error(copied.error(), slot);
        stack = std::move(copied->stack);
    } else if (!request->source.empty()) {
        auto* source = command_target(sender, request->source);
        if (!source || !offline_roster(*source)) return missing();
        if (!ready(*source)) return busy();
        const auto inv = command_inventory(*source, engine);
        if (!inv || inv->drag_stage || inv->viewing) return busy();
        const int id = request->origin.number;
        const auto* value = request->origin.read(*inv, source->held);
        if (!value) return fail({numeric_arguments("commands.item.source.no_such_slot", {id}, modern)});
        stack = *value;
    }
    if (!request->source.empty() || !request->block.empty()) {
        if (stack.empty()) stack = {};
        else if (wire) {
            if (!server::item_components(stack, tables_, wire->components(), wire->component_context()))
                return unavailable("Cannot copy this item stack.");
        } else if (stack.damage || !stack.components.empty() || stack.count > items::max_stack(stack.item) ||
                 !tables_.item_id(items::info(stack.item)->name))
            return unavailable("Cannot copy this item stack.");
    }
    // A container filled by the rules can hold more than a command can.
    const auto bytes = stack.components.value_bytes();
    if (bytes > max_stack_components) return unavailable("Cannot copy this item stack.");

    if (!request->target.empty()) {
        const auto slot = request->destination.number;
        const auto target = server::resolve_container_slot(request->target, slot, context, commands_, true);
        if (!target) return block_error(target.error(), slot);
        const auto pos = target->position;
        auto arguments = Tag::list(TagType::compound);
        for (auto value : {pos.x, pos.y, pos.z}) arguments.push(wrapped(Tag::int_(value)));
        arguments.push(item_label(stack, modern, tables_, wire));
        auto reply = wire_.system_chat(translated("commands.item.block.set.success", std::move(arguments)));
        if (!reserve_payload(bytes)) return unavailable("Command queue is full.");
        const auto id = commands_.admit(InsertItem{pos, static_cast<std::uint8_t>(slot), stack, true}, sender.dimension);
        if (!id) return unavailable("Cannot queue the container change.");
        player_notices_.push_back({*id, *id, sender.id, std::move(reply), PlayerNotice::Kind::item});
        return;
    }

    const auto player = [&](PlayerKey key) -> const Player& { return players_.at(online_.at({key.hi, key.lo})); };
    for (const auto key : targets) {
        const auto& target = player(key);
        if (!offline_roster(target)) return missing();
        if (!ready(target)) return busy();
    }
    const auto slot = request->destination;
    if (slot.number >= 200 && slot.number < 200 + ender_slots)
        return unavailable("Cannot replace items in an ender chest.");
    const auto single = targets.size() == 1;
    auto arguments = Tag::list(TagType::compound);
    if (!slot.index(0) || !slot.allows(stack)) {
        arguments.push(item_label(stack, modern, tables_, wire));
        arguments.push(wrapped(Tag::int_(slot.number)));
        return fail({translated("commands.item.target.no_changed.known_item", std::move(arguments))});
    }
    if (!commands_.can_admit(targets.size()) || !reserve_payload(bytes, targets.size()))
        return unavailable("Command queue is full.");
    arguments.push(single ? display_name(player(targets.front()), modern) :
                            wrapped(Tag::int_(static_cast<int>(targets.size()))));
    arguments.push(item_label(stack, modern, tables_, wire));
    auto reply = Tag::compound();
    reply.set("with", std::move(arguments));
    reply.set("translate", Tag::string(single ? "commands.item.entity.set.success.single" :
                                                 "commands.item.entity.set.success.multiple"));
    const auto first = commands_.next_admission();
    for (const auto key : targets) {
        const auto& target = player(key);
        replace_slot(target, *slot.index(target.held), stack);
    }
    player_notices_.push_back({first, commands_.next_admission() - 1, sender.id,
                               wire_.system_chat(reply), PlayerNotice::Kind::item});
}
} // namespace circuit::view
