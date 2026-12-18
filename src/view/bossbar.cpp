// SPDX-License-Identifier: AGPL-3.0-only
#include "bossbar.hpp"
#include "command_feedback.hpp"
#include "title.hpp"
#include <algorithm>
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

std::expected<BossTitle, CommandError> name(std::string_view input, std::size_t offset, bool modern) {
    const auto tag = command_component(input, offset, modern);
    if (!tag) return std::unexpected(tag.error());
    if (tag->type() == TagType::string) return BossTitle{tag->text()};
    const auto* literal = tag->find("text");
    if (!literal || tag->find("extra"))
        return std::unexpected(CommandError{translated("argument.component.invalid"), offset});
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

Tag component(const BossTitle& name) {
    if (name.color.empty() && !name.present) return Tag::string(name.text);
    auto tag = Tag::compound();
    if (!name.color.empty()) tag.set("color", Tag::string(name.color));
    const auto style = [&](Attribute attr) {
        if (name.present & attr.bit) tag.set(attr.key, Tag::boolean((name.enabled & attr.bit) != 0));
    };
    style(attributes[0]); // Underlining precedes the text in a literal component.
    tag.set("text", Tag::string(name.text));
    for (const auto& attr : std::span(attributes).subspan(1)) style(attr);
    return tag;
}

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
} // namespace

std::expected<Write, CommandError> boss_write(bool permitted, int protocol, std::string_view text, PlayerKey sender,
                                              std::span<const server::CommandPlayer> players) {
    const auto reject = [](std::size_t cursor) {
        return std::unexpected(CommandError{translated("command.unknown.argument"), cursor});
    };
    if (!permitted || (protocol != 769 && protocol != 772) || text.size() > 1024 || illegal_chat_text(text) ||
        !text.starts_with("bossbar "))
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
    std::string key = id.contains(':') ? std::string(id) : "minecraft:" + std::string(id);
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
        auto parsed = name(args, cursor, protocol == 772);
        if (!parsed) return std::unexpected(parsed.error());
        if (verb == "add") return finish(Write::Create{std::move(*parsed)});
        return finish(Write::Rename{std::move(*parsed)});
    }
    if (option == "players") {
        Write::Players selected;
        if (args == "@a") {
            if (players.empty() || players.size() > contracts::max_boss_players) return reject(cursor);
            selected.members.reserve(players.size());
            for (const auto& player : players) selected.members.push_back(player.key);
            std::ranges::sort(selected.members);
        } else if (!args.empty()) {
            const auto target = server::select_command_player(args, sender, players);
            if (!target) return std::unexpected(CommandError{translated("argument.entity.notfound.player")});
            selected.members.push_back(*target);
        } else if (field + option.size() != text.size()) {
            return reject(cursor);
        }
        return finish(std::move(selected));
    }
    if (option == "value" || option == "max") {
        std::int32_t number{};
        const auto* end = args.data() + args.size();
        const auto [next, error] = std::from_chars(args.data(), end, number);
        if (error != std::errc{} || next != end) return reject(cursor);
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
    const auto number = [&](std::int32_t n) {
        auto part = Tag::compound();
        part.set("", Tag::int_(n));
        args.push(std::move(part));
    };
    std::string key = "commands.bossbar.";
    if (std::holds_alternative<Write::Create>(update)) key += "create.success";
    else if (std::holds_alternative<Write::Remove>(update)) key += "remove.success";
    else if (std::holds_alternative<Write::Rename>(update)) key += "set.name.success";
    else if (std::holds_alternative<Write::Color>(update)) key += "set.color.success";
    else if (std::holds_alternative<Write::Overlay>(update)) key += "set.style.success";
    else if (std::holds_alternative<Write::Value>(update)) {
        key += "set.value.success";
        number(bar.value);
    } else if (std::holds_alternative<Write::Maximum>(update)) {
        key += "set.max.success";
        number(bar.maximum);
    } else if (std::holds_alternative<Write::Visible>(update)) {
        key += bar.visible ? "set.visible.success.visible" : "set.visible.success.hidden";
    } else if (names.empty()) {
        key += "set.players.success.none";
    } else {
        key += "set.players.success.some";
        number(static_cast<std::int32_t>(names.size()));
        if (names.size() == 1) args.push(names.front());
        else {
            auto list = Tag::compound();
            auto children = Tag::list(TagType::compound);
            for (const auto& player : names) {
                if (!children.items().empty()) {
                    auto separator = Tag::compound();
                    separator.set("color", Tag::string("gray"));
                    separator.set("text", Tag::string(", "));
                    children.push(std::move(separator));
                }
                children.push(player);
            }
            list.set("extra", std::move(children));
            list.set("text", Tag::string(""));
            args.push(std::move(list));
        }
    }
    auto result = Tag::compound();
    result.set("with", std::move(args));
    result.set("translate", Tag::string(std::move(key)));
    return result;
}

} // namespace circuit::view
