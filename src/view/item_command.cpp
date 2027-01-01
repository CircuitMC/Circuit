// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "inventory_line.hpp"
#include "avatar.hpp"
#include "command_error.hpp"
#include "command_point.hpp"
#include "data_command.hpp"
#include "command_feedback.hpp"
#include "operation_feedback.hpp"
#include "../server/command_target.hpp"
#include "entity_data.hpp"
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
                                                      const data::DataPacks* packs, const protocol::ComponentContext* context) {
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
        return std::unexpected(command_failure(predicate.error().at(at(2)), modern));
    }
    const auto filter = predicate->bind(packs, context);
    if (!filter)
        return std::unexpected(command_failure(predicate->unbound(at(2), at(2) + consumed), modern));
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
        if (!error.failure.key.empty()) {
            auto failure = error.failure;
            if (failure.cursor) *failure.cursor += start;
            return std::unexpected(command_failure(failure, tables.protocol() == 772));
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

std::expected<Replacement, CommandError> parse(std::string_view text, Fields args, bool modern,
                                               const protocol::ContentTables& tables, const server::Wire* wire,
                                               bool allow_blocks, bool allow_target, bool modifiers = false) {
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
    const bool modify = modifiers && args.size() > 1 && args[1] == "modify";
    if (args.size() <= 1 || (!modify && args[1] != "replace")) return unexpected(1);
    if (args.size() <= 2) return unexpected(2);
    const bool block = allow_target && args[2] == "block";
    if (!block && args[2] != "entity") return unexpected(2);
    const std::size_t index = block ? 6 : 4;
    if (args.size() <= index) return unexpected(args.size());
    const auto slot = server::parse_item_slot(args[index], modern);
    if (!slot || (slot->number < 0 && (block || !modifiers))) return unknown_slot(index);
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
    if (modify) {
        if (block && !allow_blocks) return unexpected(0);
        request.modifier = text.substr(at(0));
        return request;
    }
    if (args[0] == "from") {
        if (allow_blocks && args.size() > 1 && args[1] == "block") {
            if (args.size() <= 5) return unexpected(args.size());
            const auto origin = server::parse_item_slot(args[5], modern);
            if (!origin || origin->number < 0) return unknown_slot(5);
            if (args.size() != 6) return unexpected(6);
            request.block = args.subspan(2, 3);
            request.origin = *origin;
            return request;
        }
        if (args.size() <= 1 || args[1] != "entity") return unexpected(1);
        if (args.size() <= 3) return unexpected(args.size());
        const bool anybody = allow_blocks && (args[2].starts_with("@e") || args[2].starts_with("@n"));
        if (args[2].starts_with('@') && !anybody && !server::valid_player_selector(args[2], false)) {
            if (server::valid_player_selector(args[2], true))
                return std::unexpected(CommandError{translated("argument.entity.toomany"), 0});
            return unexpected(2);
        }
        const auto origin = server::parse_item_slot(args[3], modern);
        if (!origin || (origin->number < 0 && !modifiers)) return unknown_slot(3);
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

Tag stack_label(const ItemStack& stack, bool modern, const protocol::ContentTables& tables, const server::Wire* wire) {
    return item_label(stack, modern, tables, wire);
}

std::optional<Replacement> replacement_line(std::string_view line, Fields args, const server::Wire& wire,
                                            bool read_container, bool write_container) {
    const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
    if (!tables) return {};
    auto parsed = parse(line, args, wire.protocol() == 772, *tables, &wire, read_container, write_container, true);
    if (!parsed) return {};
    return std::move(*parsed);
}

std::optional<InventoryLine> inventory_line(std::string_view line, const server::Wire& wire, const data::DataPacks* packs) {
    const auto args = server::command_words(line);
    const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
    if (!tables || args.empty()) return {};
    if (args.front() == "give" && args.size() >= 3) {
        auto item = read_item(line, args[2].data() - line.data(), INT32_MAX, *tables, wire);
        if (!item) return {};
        if (!item->stack.empty()) item->stack.count = 1;
        return InventoryLine{std::move(item->stack), {}, item->count};
    }
    if (args.front() == "clear") {
        auto filter = parse_clear(line, args, wire.protocol() == 772, *tables, packs, &wire.component_context());
        if (filter) return InventoryLine{{}, std::move(filter->matcher), filter->limit};
    }
    return {};
}

std::optional<CommandError> inventory_fault(std::string_view command, std::size_t start, const server::Wire& wire,
                                            const data::DataPacks* packs) {
    const auto line = command.substr(start);
    const auto args = server::command_words(line);
    const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
    if (!tables || args.empty()) return {};
    std::optional<CommandError> fault;
    if (args.front() == "give" && args.size() >= 3) {
        if (auto item = read_item(command, args[2].data() - command.data(), INT32_MAX, *tables, wire); !item) fault = std::move(item.error());
    } else if (args.front() == "clear") {
        if (auto filter = parse_clear(line, args, wire.protocol() == 772, *tables, packs, &wire.component_context()); !filter) {
            fault = std::move(filter.error());
            if (fault->cursor) *fault->cursor += start;
        }
    }
    return fault;
}

void Sessions::replace_slot(const Player& player, std::uint8_t slot, const ItemStack& stack, std::optional<SlotRead> read) {
    const bool extra = slot >= extra_equipment_first;
    const bool ender = slot >= ender_first && slot < ender_first + ender_slots;
    const bool guarded = bundle_.rules->id == portal_rules;
    if (!guarded) read.reset();
    const auto admission = commands_.admit(SetPlayerSlot{player.key(), slot, stack, extra, ender, guarded, std::move(read)},
                                           player.dimension).value();
    actions_.emplace(admission, Action{.id = player.id, .replace_slot = slot});
    if (extra) {
        auto& client = clients_.at(player.id);
        auto& old = client.hands(admission).extra_equipment.at(slot - extra_equipment_first);
        if (client.avatar && !stack.empty() && !old.same_kind(stack)) {
            auto& change = client.avatar->equipment_uses[admission];
            change.target = slot;
            change.changes.push_back({slot, old, stack});
        }
        old = stack;
    } else if (slot == player_slots) {
        if (config_.tool_seed) clients_.at(player.id).hands(admission).cursor = stack;
    } else if (!ender && config_.tool_seed) {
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
    if (!send_slot(id, client, 0, client.state, 0, stack(client.items[0]), out)) client.postponed.insert(0);
}

void Sessions::clear_command(Player& sender, std::string_view text, Fields args,
                             const runtime::Engine& engine, net::Outbox& out) {
    if (permission(sender) < 2 || !current_roster(sender) || illegal_chat_text(text)) return;
    const bool modern = bundle_.protocol == 772;
    const auto fail = [&](const CommandError& error) {
        const auto reply = diagnostic(text, error, modern);
        out.send(sender.id, wire_.system_chat(reply.message));
        if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
    };
    const auto unavailable = [&](std::string message) {
        out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text(std::move(message), "red")));
    };
    const auto filter = parse_clear(text, args, modern, tables_, config_.data && config_.data->packs ? &*config_.data->packs : nullptr,
                                    bundle_.rules->id == portal_rules ? &wire_.component_context() : nullptr);
    if (!filter) return fail(filter.error());
    const std::string_view token = args.size() == 1 ? "@s" : args[1];
    const auto targets = this->audience(sender, token);
    if (targets.empty()) return fail({translated("argument.entity.notfound.player")});

    struct Change {
        net::ConnId id;
        std::uint8_t index;
        ItemStack stack, old;
    };
    std::vector<Change> changes;
    std::vector<net::ConnId> selected;
    std::int64_t total{};
    // Use only published inventories. Preflight the entire group before
    // submitting any slot or spending a menu revision, including queries.
    for (auto key : targets) {
        const auto id = online_.at({key.hi, key.lo});
        const auto& player = players_.at(id);
        if (!current_roster(player)) return fail({translated("argument.entity.notfound.player")});
        const auto inventory = command_inventory(player, engine);
        if (!inventory) return unavailable("Player inventory is not yet available.");
        selected.push_back(id);

        // A positive limit applies separately to every target.
        int remaining = filter->limit;
        const bool newest = bundle_.rules->id == portal_rules;
        for (const auto index : cleared_slots(modern && avatars() && newest, newest)) {
            const auto& stack = cleared_stack(*inventory, index);
            if (!filter->matcher.matches(stack)) continue;
            if (!filter->limit) {
                total += stack.count;
                continue;
            }
            if (!commands_.can_admit(changes.size() + 1)) return unavailable("Command queue is full.");
            const auto take = std::min<int>(remaining, stack.count);
            auto next = stack.count == take ? ItemStack{} : stack;
            if (!next.empty()) next.count -= take;
            changes.push_back({id, index, std::move(next), stack});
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
    for (auto& change : changes) {
        const auto& player = players_.at(change.id);
        std::optional<SlotRead> read;
        // Without room in the log for the old stack the player only has to live.
        if (reserve_payload(change.old.components.value_bytes()))
            read = SlotRead{player.key(), change.index, std::move(change.old)};
        replace_slot(player, change.index, change.stack, std::move(read));
    }
    PlayerNotice notice{start, commands_.next_admission() - 1, sender.id, std::move(reply), PlayerNotice::Kind::clear};
    notice.results = std::move(selected);
    player_notices_.push_back(std::move(notice));
}

void Sessions::loot_command(Player& sender, std::string_view text, Fields args, net::Outbox& out) {
    if (permission(sender) < 2 || !current_roster(sender) || illegal_chat_text(text) ||
        !config_.data || !config_.data->game || bundle_.rules->id != portal_rules) return;
    const auto fail = [&](CommandError error) {
        const auto reply = diagnostic(text, error, bundle_.protocol == 772);
        out.send(sender.id, wire_.system_chat(reply.message));
        if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
    };
    const auto wrong = [&](std::size_t index) {
        if (index >= args.size()) return fail({translated("command.unknown.command"), text.size()});
        fail({translated("command.unknown.argument"), static_cast<std::size_t>(args[index].data() - text.data())});
    };
    using Mode = LootGrant::Mode;
    LootGrant body{sender.key()};
    if (args.size() < 2) return wrong(1);
    std::size_t i = 2;
    if (args[1] == "give") {
        if (args.size() <= i) return wrong(i);
        body.mode = Mode::give;
        const auto group = args[i++];
        body.recipients = this->audience(sender, group);
        if (body.recipients.empty()) return fail({translated("argument.entity.notfound.player")});
        for (const auto key : body.recipients) {
            const auto& recipient = players_.at(online_.at({key.hi, key.lo}));
            if (!current_roster(recipient) || recipient.dimension != sender.dimension)
                return fail({translated("argument.entity.notfound.player")});
        }
    } else if (args[1] == "spawn" || args[1] == "insert") {
        body.mode = args[1] == "spawn" ? Mode::spawn : Mode::insert;
        const auto point = command_point(args.subspan(i), sender.position, sender.yaw, sender.pitch, body.mode == Mode::spawn);
        if (!point || !within_border(*point) || point->y < -30'000'000 || point->y >= 30'000'000) return wrong(i);
        body.destination = *point;
        i += 3;
    } else return wrong(1);
    if (i >= args.size() || args[i] != "loot") return wrong(i);
    ++i;
    if (args.size() != i + 1) return wrong(std::min(i + 1, args.size()));
    auto id = args[i];
    if (id.starts_with(':')) id.remove_prefix(1);
    auto& table = body.tables.emplace_back(id.contains(':') ? std::string(id) : "minecraft:" + std::string(id));
    if (!valid_storage_id(table)) return wrong(i);
    if (!config_.data->game->reward_tables.contains(table)) {
        const auto end = static_cast<std::size_t>(args[i].data() - text.data()) + args[i].size();
        if (bundle_.protocol == 772)
            return fail({translated("argument.resource_or_id.no_such_element", strings({table, "minecraft:loot_table"})), end});
        return fail({translated("argument.resource_or_id.failed_to_parse",
                                strings({"Failed to get element ResourceKey[minecraft:loot_table / " + table + "]"})), end});
    }
    if (!body.valid() || !commands_.can_admit(1)) return fail({Tag::string("Cannot queue loot command.")});
    Action request{sender.id};
    request.loot_reply = body.mode;
    if (body.mode == Mode::insert) request.loot_at = block_of(body.destination);
    admit(std::move(body), std::move(request));
}

Tag loot_success(std::uint32_t count, const ItemStack& single, const protocol::ContentTables& tables,
                 const server::Wire& wire) {
    const bool modern = wire.protocol() == 772;
    if (count != 1) return numeric_arguments("commands.drop.success.multiple", {static_cast<int>(count)}, modern);
    if (single.empty()) throw std::logic_error("empty loot result stack");
    auto arguments = Tag::list(TagType::compound);
    arguments.push(wrapped(Tag::int_(single.count)));
    arguments.push(item_label(single, modern, tables, &wire));
    return translated("commands.drop.success.single", std::move(arguments));
}

void Sessions::loot_reply(net::ConnId sender, const TraceRecord* result, const runtime::Engine& engine,
                          std::optional<BlockPos> target, net::Outbox& out) {
    const bool modern = bundle_.protocol == 772;
    Tag message;
    if (!result) {
        if (target) message = red_line(numeric_arguments("commands.item.target.not_a_container",
                                                       {target->x, target->y, target->z}, modern));
        else message = red_line(translated("commands.generic.failed"));
    } else if (result->a == 1) {
        const auto* item = engine.granted_item(result->key);
        if (!item || item->empty() || item->count != result->c) throw std::logic_error("missing loot result stack");
        message = loot_success(1, *item, tables_, wire_);
    } else message = loot_success(static_cast<std::uint32_t>(result->a), {}, tables_, wire_);
    out.send(sender, wire_.system_chat(message));
}

void Sessions::give_command(Player& sender, std::string_view text, Fields args,
                            const runtime::Engine& engine, net::Outbox& out) {
    if (permission(sender) < 2 || !current_roster(sender) || illegal_chat_text(text)) return;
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
    const auto targets = this->audience(sender, token);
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
        if (!current_roster(player)) return missing();
        if (stack.empty()) continue;
        auto inventory = command_inventory(player, engine);
        if (!inventory || player.held >= 9 || inventory->avatar->sleeping_at ||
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
    if (permission(sender) < 2 || !current_roster(sender) || illegal_chat_text(text)) return;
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
            sender.dimension, nullptr, {permission(sender) >= 2, sender.profile.name, roster}};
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
            if (entity_data_commands(*config_.command_help)) {
                auto actor = resolve_data_entity(target, sender.position, command_source({}), commands_, tables_);
                if (actor) {
                    if (!*actor) return fail({translated("argument.entity.notfound.entity")});
                    auto reply = entity_data_query(args.subspan(4), **actor, bundle_, tables_, wire_, palette());
                    out.send(sender.id, wire_.system_chat(reply));
                    return;
                }
                using Error = server::EntityTargetError;
                if (actor.error() == Error::too_many) return fail({translated("argument.entity.toomany"), 0});
                if (actor.error() == Error::unavailable) return unavailable("Entity data is not yet available.");
                if (actor.error() == Error::invalid) return unavailable("Unsupported entity selector.");
            }
            if (target.starts_with('@') && !server::valid_player_selector(target, false) &&
                server::valid_player_selector(target, true))
                return fail({translated("argument.entity.toomany"), 0});
            auto* player = command_target(sender, target);
            if (!player || !current_roster(*player)) return fail({translated("argument.entity.notfound.entity")});
            const auto inventory = command_inventory(*player, engine);
            const auto& client = clients_.at(player->id);
            if (!inventory)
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
        targets = this->audience(sender, args[3]);
        if (targets.empty()) return missing();
    }
    const auto ready = [&](const Player& player) {
        const auto& client = clients_.at(player.id);
        return !client.transfer && !client.awaiting_resume && client.avatar &&
               !client.avatar->pending_death && !client.avatar->respawning && player.held < 9;
    };
    const auto busy = [&] { return unavailable("Player inventory is not yet available."); };

    auto context = command_source(roster);
    if (config_.data) context.inventory_data = config_.data->game.get();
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
    std::optional<ResolveLoot> opens;
    std::optional<SlotRead> read;
    if (!request->block.empty()) {
        const auto slot = request->origin.number;
        auto copied = server::resolve_container_slot(request->block, slot, context, commands_, false);
        if (!copied) return block_error(copied.error(), slot);
        stack = std::move(copied->stack);
        opens = copied->opens;
    } else if (!request->source.empty()) {
        auto* source = command_target(sender, request->source);
        if (!source || !current_roster(*source)) return missing();
        if (!ready(*source)) return busy();
        const auto inv = command_inventory(*source, engine);
        if (!inv) return busy();
        const int id = request->origin.number;
        const auto* value = request->origin.read(*inv, source->held);
        if (!value) return fail({numeric_arguments("commands.item.source.no_such_slot", {id}, modern)});
        stack = *value;
        if (bundle_.rules->id == portal_rules)
            read = SlotRead{source->key(), *request->origin.index(source->held), stack.empty() ? ItemStack{} : stack};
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
        const auto first = commands_.next_admission();
        const InsertItem write{pos, static_cast<std::uint8_t>(slot), stack, true, read};
        if (opens && opens->pos != pos) {
            // The source read and the destination assignment are one
            // admission group. A same-chest write opens its own source.
            if (!commands_.can_admit(2) || !reserve_payload(bytes)) return unavailable("Command queue is full.");
            auto staged = commands_;
            if (!staged.admit(*opens, sender.dimension) || !staged.admit(write, sender.dimension))
                return unavailable("Cannot queue the container change.");
            commands_ = std::move(staged);
        } else {
            if (!reserve_payload(bytes, read ? 2 : 1)) return unavailable("Command queue is full.");
            if (!commands_.admit(write, sender.dimension)) return unavailable("Cannot queue the container change.");
        }
        player_notices_.push_back({first, commands_.next_admission() - 1, sender.id, std::move(reply), PlayerNotice::Kind::item});
        return;
    }

    const auto player = [&](PlayerKey key) -> const Player& { return players_.at(online_.at({key.hi, key.lo})); };
    for (const auto key : targets) {
        const auto& target = player(key);
        if (!current_roster(target)) return missing();
        if (!ready(target)) return busy();
    }
    const auto slot = request->destination;
    if (slot.number >= 200 && slot.number < 200 + ender_slots && bundle_.rules->id != portal_rules)
        return unavailable("Ender chest writes require v15.");
    const auto single = targets.size() == 1;
    auto arguments = Tag::list(TagType::compound);
    if (!slot.index(0) || !slot.allows(stack) || (slot.extra && (!avatars() || bundle_.rules->id != portal_rules))) {
        arguments.push(item_label(stack, modern, tables_, wire));
        arguments.push(wrapped(Tag::int_(slot.number)));
        return fail({translated("commands.item.target.no_changed.known_item", std::move(arguments))});
    }
    if (!commands_.can_admit(targets.size() + opens.has_value()) || !reserve_payload(bytes, targets.size() * (read ? 2 : 1)))
        return unavailable("Command queue is full.");
    arguments.push(single ? display_name(player(targets.front()), modern) :
                            wrapped(Tag::int_(static_cast<int>(targets.size()))));
    arguments.push(item_label(stack, modern, tables_, wire));
    auto reply = Tag::compound();
    reply.set("with", std::move(arguments));
    reply.set("translate", Tag::string(single ? "commands.item.entity.set.success.single" :
                                                 "commands.item.entity.set.success.multiple"));
    const auto first = commands_.next_admission();
    if (opens && !commands_.admit(*opens, sender.dimension)) return unavailable("Cannot open the source inventory.");
    for (const auto key : targets) {
        const auto& target = player(key);
        replace_slot(target, *slot.index(target.held), stack, read);
    }
    player_notices_.push_back({first, commands_.next_admission() - 1, sender.id,
                               wire_.system_chat(reply), PlayerNotice::Kind::item});
}
} // namespace circuit::view
