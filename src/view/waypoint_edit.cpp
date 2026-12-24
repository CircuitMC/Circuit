// SPDX-License-Identifier: AGPL-3.0-only
#include "waypoint_edit.hpp"
#include "command_feedback.hpp"
#include <circuit/contracts/score.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <format>

namespace circuit::view::waypoint_edit {
namespace {
using namespace command_feedback;
using Action = WaypointChange::Action;

constexpr std::int32_t colors[]{
    0, 0x0000aa, 0x00aa00, 0x00aaaa, 0xaa0000, 0xaa00aa, 0xffaa00, 0xaaaaaa,
    0x555555, 0x5555ff, 0x55ff55, 0x55ffff, 0xff5555, 0xff55ff, 0xffff55, 0xffffff};
static_assert(std::size(colors) + 1 == std::size(contracts::team_colors));

std::string_view local(std::string_view id) {
    if (id.starts_with("minecraft:")) id.remove_prefix(10);
    return id;
}

Tag attribute(const Request& request) {
    return translated(request.effect.action == Action::receive ? "attribute.name.waypoint_receive_range" :
                                                               "attribute.name.waypoint_transmit_range");
}

std::optional<double> decimal(std::string_view text) {
    double n{};
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n, std::chars_format::fixed);
    if (ec != std::errc{} || end != text.data() + text.size() || !std::isfinite(n)) return {};
    return n;
}

std::optional<std::int32_t> hex_color(std::string_view value) {
    if (value.size() != 3 && value.size() != 6) return {};
    std::uint32_t rgb{};
    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), rgb, 16);
    if (ec != std::errc{} || end != value.data() + value.size()) return {};
    if (value.size() == 3) rgb = ((rgb >> 8) * 0x110000) | (((rgb >> 4) & 15) * 0x1100) | ((rgb & 15) * 0x11);
    return std::bit_cast<std::int32_t>(rgb | 0xff000000u);
}
} // namespace

bool range_id(std::string_view name) {
    return local(name) == "waypoint_transmit_range" || local(name) == "waypoint_receive_range";
}

std::optional<std::int32_t> team_color(unsigned index) {
    if (index >= std::size(colors)) return {};
    return colors[index];
}

std::expected<Request, CommandError> parse(std::string_view text, std::span<const std::string_view> args) {
    const auto error = [&](std::size_t i, Tag detail = {}) {
        const bool end = args.size() <= i;
        if (detail.type() == TagType::end) detail = translated(end ? "command.unknown.command" : "command.unknown.argument");
        return std::unexpected(CommandError{std::move(detail), end ? text.size() :
                                            static_cast<std::size_t>(args[i].data() - text.data())});
    };
    if (args.empty()) return error(0);
    Request request{};
    auto& change = request.effect;
    if (args[0] == "attribute") {
        if (args.size() < 3 || !range_id(args[2])) return error(2);
        request.target = args[1];
        change.action = local(args[2]) == "waypoint_receive_range" ? Action::receive : Action::transmit;
        if (args.size() < 4) return error(3);
        const bool base = args[3] == "base";
        const auto i = base ? 4u : 3u;
        if (args.size() <= i) return error(i);
        if (args[i] == "get") {
            if (args.size() > i + 2) return error(i + 2);
            if (args.size() == i + 2 && !decimal(args.back())) return error(i + 1, translated("parsing.double.expected"));
            request.query = base ? Query::base : Query::value;
        } else if (base && args[i] == "reset") {
            if (args.size() > i + 1) return error(i + 1);
            request.reset = true;
        } else if (base && args[i] == "set") {
            if (args.size() != i + 2) return error(std::min<std::size_t>(args.size(), i + 2));
            auto value = decimal(args.back());
            if (!value) return error(i + 1, translated("parsing.double.expected"));
            change.range = *value;
        } else return error(i);
        return request;
    }
    if (args.size() < 2 || args[1] != "modify") return error(1);
    if (args.size() < 5) return error(args.size());
    request.target = args[2];
    if (args[3] != "style" && args[3] != "color") return error(3);
    if (args[4] == "reset") {
        if (args.size() > 5) return error(5);
        change.action = args[3] == "style" ? Action::clear_style : Action::clear_color;
    } else if (args[3] == "style") {
        if (args[4] != "set") return error(4);
        if (args.size() != 6) return error(args.size() < 6 ? 5 : 6);
        auto name = args[5].contains(':') ? std::string(args[5]) : "minecraft:" + std::string(args[5]);
        if (!contracts::valid_storage_id(name)) return error(5, translated("argument.id.invalid"));
        if (name == "minecraft:default") change.action = Action::clear_style;
        else {
            change.action = Action::style;
            change.icon.style = std::move(name);
        }
    } else {
        change.action = Action::color;
        request.hex = args[4] == "hex";
        const auto index = request.hex ? 5u : 4u;
        if (args.size() <= index) return error(index);
        if (args.size() > index + 1) return error(index + 1);
        const auto value = args[index];
        if (request.hex) change.icon.color = hex_color(value);
        else {
            const auto* found = std::ranges::find(contracts::team_colors, value);
            change.icon.color = team_color(found - std::begin(contracts::team_colors));
        }
        if (!change.icon.color)
            return error(index, translated(request.hex ? "argument.hexcolor.invalid" : "argument.color.invalid",
                                           strings({value.starts_with('#') ? std::string_view{} : value})));
    }
    return request;
}

Tag missing_attribute(const Request& request, Tag name) {
    auto args = Tag::list(TagType::compound);
    args.push(std::move(name));
    args.push(attribute(request));
    return translated("commands.attribute.failed.no_attribute", std::move(args));
}

Tag feedback(const Request& request, Tag name, double range) {
    auto args = Tag::list(TagType::compound);
    const auto& effect = request.effect;
    if (request.range()) {
        args.push(attribute(request));
        args.push(std::move(name));
        auto value = Tag::compound();
        value.set("", Tag::double_(range));
        args.push(std::move(value));
        const auto key = request.query == Query::value ? "value.get" : request.query == Query::base ? "base_value.get" :
                         request.reset ? "base_value.reset" : "base_value.set";
        return translated(std::format("commands.attribute.{}.success", key), std::move(args));
    }
    if (effect.action == Action::clear_color) return translated("commands.waypoint.modify.color.reset");
    if (effect.action != Action::color) return translated("commands.waypoint.modify.style");
    auto label = Tag::compound();
    const auto rgb = static_cast<std::uint32_t>(*effect.icon.color) & 0xffffff;
    const auto color = request.hex ? std::format("{:06X}", rgb) :
        std::string(contracts::team_colors[std::ranges::find(colors, *effect.icon.color) - std::begin(colors)]);
    label.set("color", Tag::string(request.hex ? "#" + color : color));
    label.set("text", Tag::string(color));
    args.push(std::move(label));
    return translated("commands.waypoint.modify.color", std::move(args));
}
} // namespace circuit::view::waypoint_edit
