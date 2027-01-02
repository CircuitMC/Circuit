// SPDX-License-Identifier: AGPL-3.0-only
#include "bossbar.hpp"
#include "../server/styled_literal.hpp"
#include "command_feedback.hpp"
#include "title.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <iterator>
#include <stdexcept>

namespace circuit::view {
namespace {
using namespace command_feedback;
using contracts::BossTitle;
using contracts::PlayerKey;
using gameplay::BossBar;
using server::Wire;
using Write = contracts::BossMutation;
constexpr std::string_view colors[]{"pink", "blue", "red", "green", "yellow", "purple", "white"};
// The interactive name in chat uses the text color palette, independently of the HUD.
constexpr std::string_view label_colors[]{"red", "blue", "dark_red", "green", "yellow", "dark_blue", "white"};
constexpr std::string_view styles[]{"progress", "notched_6", "notched_10", "notched_12", "notched_20"};

constexpr struct Attribute {
    const char* key;
    BossTitle::Style bit;
} attributes[]{
    {"underlined", BossTitle::underlined}, {"bold", BossTitle::bold}, {"italic", BossTitle::italic},
    {"strikethrough", BossTitle::strikethrough}, {"obfuscated", BossTitle::obfuscated}
};

std::expected<BossTitle, CommandError> name(std::string_view input, std::size_t offset, bool modern, const ResolveText* resolve) {
    const auto tag = command_component(input, offset, modern, resolve);
    if (!tag) return std::unexpected(tag.error());
    if (tag->type() == TagType::string) return BossTitle{tag->text()};
    const auto* literal = tag->find("text");
    const auto plain = [](const std::string& key) {
        return key == "text" || key == "color" || std::ranges::contains(attributes, key, [](const auto& a) { return std::string_view(a.key); });
    };
    if (!literal || !std::ranges::all_of(tag->keys(), plain)) {
        if (auto whole = server::rich::title(*tag)) return std::move(*whole);
        return std::unexpected(CommandError{translated("argument.component.invalid"), offset});
    }
    BossTitle title{literal->text()};
    if (const auto* color = tag->find("color")) title.color = color->text();
    for (const auto& [key, bit] : attributes) {
        if (const auto* item = tag->find(key)) {
            title.present |= bit;
            if (item->integer()) title.enabled |= bit;
        }
    }
    return title;
}

Tag component(const BossTitle& name) { return server::styled_literal(name); }

protocol::Bytes add(const Wire& wire, protocol::Uuid id, const BossBar& bar) {
    return wire.boss_add(id, component(bar.name), bar.progress(), static_cast<Wire::BossColor>(bar.color),
                         static_cast<Wire::BossOverlay>(bar.overlay), {bar.darken_screen, bar.play_music, bar.create_fog});
}

Tag label(std::string_view id, const BossBar& bar, bool modern) {
    auto result = Tag::compound(), hover = Tag::compound();
    if (!modern) hover.set("contents", Tag::string(std::string(id)));
    hover.set("action", Tag::string("show_text"));
    if (modern) hover.set("value", Tag::string(std::string(id)));
    else result.set("hoverEvent", std::move(hover));
    auto text = component(bar.name);
    auto with = Tag::list(text.type());
    with.push(std::move(text));
    result.set("with", std::move(with));
    result.set("color", Tag::string(std::string(label_colors[static_cast<unsigned>(bar.color)])));
    result.set("insertion", Tag::string(std::string(id)));
    if (modern) result.set("hover_event", std::move(hover));
    result.set("translate", Tag::string("chat.square_brackets"));
    return result;
}

bool accessible(bool permitted, int protocol, std::string_view text) {
    return permitted && (protocol == 769 || protocol == 772) && text.size() <= 1024 &&
           !illegal_chat_text(text) && text.starts_with("bossbar ");
}

std::string qualify(std::string_view id) {
    return id.contains(':') ? std::string(id) : "minecraft:" + std::string(id);
}

void number(Tag& args, std::int32_t value) {
    auto part = Tag::compound();
    part.set("", Tag::int_(value));
    args.push(std::move(part));
}

void counted(Tag& args, std::size_t count, auto item) {
    if (count == 0) return;
    number(args, static_cast<std::int32_t>(count));
    if (count == 1) {
        args.push(item(0));
        return;
    }
    auto list = Tag::compound();
    auto children = Tag::list(TagType::compound);
    for (std::size_t i = 0; i < count; ++i) {
        if (i) {
            auto separator = Tag::compound();
            separator.set("color", Tag::string("gray"));
            separator.set("text", Tag::string(", "));
            children.push(std::move(separator));
        }
        children.push(item(i));
    }
    list.set("extra", std::move(children));
    list.set("text", Tag::string(""));
    args.push(std::move(list));
}

Tag message(std::string key, Tag args) {
    auto result = Tag::compound();
    if (!args.items().empty()) result.set("with", std::move(args));
    result.set("translate", Tag::string(std::move(key)));
    return result;
}

Tag unknown(std::string_view id, bool modern) {
    return diagnostic({}, {translated("commands.bossbar.unknown", strings({id}))}, modern).message;
}
} // namespace

std::expected<BossRead, CommandError> boss_read(bool permitted, int protocol, std::string_view text) {
    if (!accessible(permitted, protocol, text))
        return std::unexpected(CommandError{translated("command.unknown.command"), 0});
    const auto reject = [](std::size_t cursor) {
        return std::unexpected(CommandError{translated("command.unknown.argument"), cursor});
    };
    using enum BossRead::Field;
    if (text == "bossbar list") return BossRead{list, {}};
    constexpr std::string_view prefix = "bossbar get ";
    if (!text.starts_with(prefix)) return reject(8);
    const auto split = text.find(' ', prefix.size());
    if (split == text.npos) return reject(text.size());
    auto id = qualify(text.substr(prefix.size(), split - prefix.size()));
    if (!contracts::valid_boss_id(id)) return reject(prefix.size());
    const auto field = text.substr(split + 1);
    if (field == "value") return BossRead{value, std::move(id)};
    if (field == "max") return BossRead{maximum, std::move(id)};
    if (field == "visible") return BossRead{visible, std::move(id)};
    if (field == "players") return BossRead{players, std::move(id)};
    return reject(split + 1);
}

Tag boss_query(const BossRead& read, const gameplay::BossBars& bars, const gameplay::BossOrder& order,
               bool modern, std::span<const Tag> online) {
    using enum BossRead::Field;
    auto args = Tag::list(TagType::compound);
    if (!online.empty() && read.field != players) throw std::logic_error("unexpected boss bar audience");
    if (read.field == list) {
        std::array<std::string_view, gameplay::BossBars::max_bars> keys;
        std::array<const BossBar*, gameplay::BossBars::max_bars> items;
        std::size_t count{};
        for (const auto& [id, bar] : bars.entries()) {
            keys[count] = id;
            items[count++] = &bar;
        }
        if (!read.id.empty() || !order.valid(std::span(keys).first(count)))
            throw std::logic_error("invalid boss bar order");
        counted(args, count, [&](std::size_t i) {
            const auto rank = order.ranks[i];
            return label(keys[rank], *items[rank], modern);
        });
        return message(count ? "commands.bossbar.list.bars.some" : "commands.bossbar.list.bars.none", std::move(args));
    }
    const auto* bar = bars.find(read.id);
    if (!bar) return unknown(read.id, modern);
    args.push(label(read.id, *bar, modern));
    switch (read.field) {
    case value:
        number(args, bar->value);
        return message("commands.bossbar.get.value", std::move(args));
    case maximum:
        number(args, bar->maximum);
        return message("commands.bossbar.get.max", std::move(args));
    case visible:
        return message(bar->visible ? "commands.bossbar.get.visible.visible" : "commands.bossbar.get.visible.hidden",
                       std::move(args));
    case players:
        if (online.size() > bar->players.size()) throw std::logic_error("invalid boss bar audience");
        counted(args, online.size(), [&](std::size_t i) { return online[i]; });
        return message(online.empty() ? "commands.bossbar.get.players.none" : "commands.bossbar.get.players.some",
                       std::move(args));
    case list: break;
    }
    throw std::logic_error("invalid boss bar field");
}

std::expected<Write, CommandError> boss_write(bool permitted, int protocol, std::string_view text, PlayerKey sender,
                                              std::span<const server::CommandPlayer> players,
                                              const gameplay::Scoreboard* scores,
                                              std::vector<PlayerKey>* recipient_order, const ResolveText* resolve) {
    if (recipient_order) recipient_order->clear();
    const auto reject = [](std::size_t cursor) {
        return std::unexpected(CommandError{translated("command.unknown.argument"), cursor});
    };
    if (!accessible(permitted, protocol, text))
        return std::unexpected(CommandError{translated("command.unknown.command"), 0});
    std::size_t cursor = 8;
    const auto word = [&] {
        const auto rest = text.substr(cursor);
        const auto part = rest.substr(0, rest.find(' '));
        cursor += part.size() + (part.size() < rest.size());
        return part;
    };
    const auto verb = word();
    const auto at = cursor;
    const auto id = word();
    auto key = qualify(id);
    if (!contracts::valid_boss_id(key)) return reject(at);
    if (verb == "remove") {
        if (at + id.size() != text.size()) return reject(cursor);
        return Write{std::move(key), Write::Remove{}};
    }
    if (verb != "add" && verb != "set") return reject(8);
    const auto field = cursor;
    const auto option = verb == "add" ? std::string_view("name") : word();
    const auto args = text.substr(cursor);
    const auto finish = [&](decltype(Write::write) data) -> std::expected<Write, CommandError> {
        Write command{std::move(key), std::move(data)};
        if (!command.valid()) return reject(cursor);
        return command;
    };
    if (option == "name") {
        auto parsed = name(args, cursor, protocol == 772, resolve);
        if (!parsed) return std::unexpected(parsed.error());
        if (verb == "add") return finish(Write::Create{std::move(*parsed)});
        return finish(Write::Rename{std::move(*parsed)});
    }
    if (option == "players") {
        Write::Players selected;
        if (args.starts_with('@')) {
            auto matches = server::match_player_selector(args, sender, players, true, true, {}, scores,
                                                         server::SelectorReadiness::settled);
            if (!matches) {
                if (const auto error = server::player_selector_error(args))
                    return std::unexpected(CommandError{translated(std::string(error->reason)), cursor + error->offset});
                if (server::valid_player_selector(args, true))
                    return std::unexpected(CommandError{Tag::string("Wait for the player selection to settle.")});
                return reject(cursor);
            }
            if (matches->size() > contracts::max_boss_players) return reject(cursor);
            selected.members.reserve(matches->size());
            for (const auto* match : *matches) selected.members.push_back(match->key);
        } else if (!args.empty()) {
            const auto target = server::select_command_player(args, sender, players);
            if (!target) return std::unexpected(CommandError{translated("argument.entity.notfound.player")});
            selected.members.push_back(*target);
        } else if (field + option.size() != text.size()) {
            return reject(cursor);
        }
        // A successful empty selection removes the previous audience. Save
        // canonical membership but use the selection order for this reply.
        if (recipient_order) *recipient_order = selected.members;
        std::ranges::sort(selected.members);
        auto command = finish(std::move(selected));
        if (!command && recipient_order) recipient_order->clear();
        return command;
    }
    if (option == "value" || option == "max") {
        std::int32_t number{};
        const auto* end = args.data() + args.size();
        const auto [next, error] = std::from_chars(args.data(), end, number);
        if (error != std::errc{} || next != end) return reject(cursor);
        if (const auto low = option == "max" ? 1 : 0; number < low) {
            return std::unexpected(CommandError{numeric_arguments("argument.integer.low", {low, number}, protocol == 772), cursor});
        }
        if (option == "max") return finish(Write::Maximum{number});
        return finish(Write::Value{number});
    }
    if (option == "visible") {
        if (args != "true" && args != "false") return reject(cursor);
        return finish(Write::Visible{args == "true"});
    }
    if (option == "color") {
        const auto found = std::ranges::find(colors, args);
        if (found == std::end(colors)) return reject(cursor);
        return finish(Write::Color{static_cast<contracts::BossColor>(found - colors)});
    }
    if (option == "style") {
        const auto found = std::ranges::find(styles, args);
        if (found == std::end(styles)) return reject(cursor);
        return finish(Write::Overlay{static_cast<contracts::BossOverlay>(found - styles)});
    }
    return reject(field);
}

std::optional<protocol::Bytes> boss_join(const Wire& wire, protocol::Uuid id, const BossBar& bar, PlayerKey player) {
    if (!bar.shown_to(player)) return {};
    return add(wire, id, bar);
}

std::vector<BossDelivery> boss_changes(const Wire& wire, protocol::Uuid id, const BossBar* before, const BossBar* after) {
    std::vector<BossDelivery> result;
    const auto members = [](const BossBar* bar) -> std::span<const PlayerKey> {
        if (bar && bar->visible) return bar->players;
        return {};
    };
    const auto old = members(before), current = members(after);
    if (old.empty() && current.empty()) return result;
    std::vector<PlayerKey> removed, added;
    std::ranges::set_difference(old, current, std::back_inserter(removed));
    std::ranges::set_difference(current, old, std::back_inserter(added));
    if (!removed.empty()) result.push_back({std::move(removed), wire.boss_remove(id)});
    if (!added.empty()) result.push_back({std::move(added), add(wire, id, *after)});
    if (!before || !after || old.empty() || current.empty()) return result;

    const bool name = before->name != after->name;
    const bool progress = before->progress() != after->progress();
    const bool style = before->color != after->color || before->overlay != after->overlay;
    const bool flags = before->darken_screen != after->darken_screen || before->play_music != after->play_music ||
                       before->create_fog != after->create_fog;
    if (!name && !progress && !style && !flags) return result;
    std::vector<PlayerKey> shared;
    std::ranges::set_intersection(old, current, std::back_inserter(shared));
    if (shared.empty()) return result;
    if (name) result.push_back({shared, wire.boss_name(id, component(after->name))});
    if (progress) result.push_back({shared, wire.boss_progress(id, after->progress())});
    if (style) result.push_back({shared, wire.boss_style(id, static_cast<Wire::BossColor>(after->color),
                                                      static_cast<Wire::BossOverlay>(after->overlay))});
    if (flags) result.push_back({shared, wire.boss_flags(id, {after->darken_screen, after->play_music, after->create_fog})});
    return result;
}

Tag boss_success(const Write& change, const BossBar& bar, bool modern, std::span<const Tag> names) {
    const auto& update = change.write;
    if (std::holds_alternative<Write::Players>(update) && names.size() != bar.players.size())
        throw std::logic_error("incomplete boss bar audience");
    auto args = Tag::list(TagType::compound);
    args.push(label(change.id, bar, modern));
    std::string key = "commands.bossbar.";
    if (std::holds_alternative<Write::Create>(update)) key += "create.success";
    else if (std::holds_alternative<Write::Remove>(update)) key += "remove.success";
    else if (std::holds_alternative<Write::Rename>(update)) key += "set.name.success";
    else if (std::holds_alternative<Write::Color>(update)) key += "set.color.success";
    else if (std::holds_alternative<Write::Overlay>(update)) key += "set.style.success";
    else if (std::holds_alternative<Write::Value>(update)) {
        key += "set.value.success";
        number(args, bar.value);
    } else if (std::holds_alternative<Write::Maximum>(update)) {
        key += "set.max.success";
        number(args, bar.maximum);
    } else if (std::holds_alternative<Write::Visible>(update)) {
        key += bar.visible ? "set.visible.success.visible" : "set.visible.success.hidden";
    } else if (names.empty()) {
        key += "set.players.success.none";
    } else {
        key += "set.players.success.some";
        counted(args, names.size(), [&](std::size_t i) { return names[i]; });
    }
    return message(std::move(key), std::move(args));
}

Tag boss_failure(gameplay::BossError error, const Write& change, bool modern) {
    using enum gameplay::BossError;
    switch (error) {
    case missing: return unknown(change.id, modern);
    case duplicate:
        return diagnostic({}, {translated("commands.bossbar.create.failed", strings({change.id}))}, modern).message;
    case capacity: return protocol::nbt::colored_text("Boss bar capacity exceeded", "red");
    case invalid_image: case invalid_command: throw std::logic_error("invalid boss bar outcome");
    case unchanged: break;
    }
    const auto& update = change.write;
    std::string key = "commands.bossbar.set.";
    if (std::holds_alternative<Write::Rename>(update)) key += "name.unchanged";
    else if (std::holds_alternative<Write::Color>(update)) key += "color.unchanged";
    else if (std::holds_alternative<Write::Overlay>(update)) key += "style.unchanged";
    else if (std::holds_alternative<Write::Value>(update)) key += "value.unchanged";
    else if (std::holds_alternative<Write::Maximum>(update)) key += "max.unchanged";
    else if (std::holds_alternative<Write::Players>(update)) key += "players.unchanged";
    else if (const auto* flag = std::get_if<Write::Visible>(&update))
        key += flag->visible ? "visibility.unchanged.visible" : "visibility.unchanged.hidden";
    else throw std::logic_error("invalid unchanged boss bar outcome");
    return diagnostic({}, {translated(std::move(key))}, modern).message;
}

} // namespace circuit::view
