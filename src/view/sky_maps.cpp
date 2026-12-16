// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_feedback.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <expected>
#include <limits>

namespace circuit::view {
using namespace contracts;
namespace {
using namespace command_feedback;

// Numeric translation arguments changed from an int array to a list of
// int tags between these two releases, even for a single query result.
Tag numbered(std::string key, std::initializer_list<std::int32_t> values, bool modern) {
    auto args = Tag::list(TagType::int_);
    if (modern) {
        for (const auto value : values) args.push(Tag::int_(value));
    } else args = Tag::int_array(std::vector<std::int32_t>(values));
    auto message = translated(std::move(key));
    message.set("with", std::move(args));
    return message;
}

std::expected<int, Tag> duration(std::string_view text, int minimum, std::size_t& cursor, bool modern) {
    const auto number = text.substr(0, text.find_first_not_of("0123456789.-"));
    if (number.empty()) return std::unexpected(translated("parsing.float.expected"));
    float value{};
    const auto [end, ec] = std::from_chars(number.data(), number.data() + number.size(), value);
    if (end != number.data() + number.size() || (ec != std::errc{} && ec != std::errc::result_out_of_range))
        return std::unexpected(translated("parsing.float.invalid", strings({number})));
    if (ec == std::errc::result_out_of_range) {
        // The validated decimal has no exponent. An out-of-range value
        // with zero integer part underflows. All others saturate below.
        const auto whole = number.substr(0, number.find('.'));
        if (whole.find_first_not_of("-0") != std::string_view::npos)
            value = number.front() == '-' ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
    }
    text.remove_prefix(number.size());
    const auto unit = text.substr(0, text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.+"));
    cursor += number.size() + unit.size();
    int scale = 1; // Both commands default to ticks.
    if (unit == "d") scale = 24000;
    else if (unit == "s") scale = 20;
    else if (!unit.empty() && unit != "t") return std::unexpected(translated("argument.time.invalid_unit"));

    // Round the single-precision product with ties toward positive infinity.
    const float product = value * static_cast<float>(scale);
    const auto rounded = std::floor(static_cast<double>(product) + 0.5);
    const auto ticks = static_cast<int>(std::clamp<double>(rounded, INT32_MIN, INT32_MAX));
    if (ticks < minimum)
        return std::unexpected(numbered("argument.time.tick_count_too_low", {minimum, ticks}, modern));
    if (unit.size() != text.size()) return std::unexpected(translated("command.expected.separator"));
    return ticks;
}
} // namespace

void Sessions::broadcast(const net::Bytes& packet, net::Outbox& out) const {
    if (players_.empty()) return;
    const auto frame = out.share(packet);
    for (const auto& [id, _] : players_) out.send(id, frame);
}

void Sessions::calendar_command(const Player& p, const std::vector<std::string_view>& args, net::Outbox& out,
                                const runtime::Engine& engine) {
    const bool modern = bundle_.protocol == 772;
    const bool weather = args[0] == "weather";
    const auto send = [&](const Tag& message) { out.send(p.id, wire_.system_chat(message)); };
    auto cursor = args[0].size();
    const auto fail = [&](Tag error) {
        send(red_line(std::move(error)));
        std::string input(args.front());
        for (std::size_t i = 1; i < args.size(); ++i) {
            input += ' ';
            input += args[i];
        }
        send(context(input, cursor, modern, ""));
    };
    // Consume exactly one separator, except for a lone trailing space.
    const auto next = [&](std::size_t index) {
        if (index == args.size()) fail(translated("command.unknown.command"));
        else if (index + 1 == args.size() && args[index].empty()) fail(translated("command.unknown.argument"));
        else {
            ++cursor;
            return true;
        }
        return false;
    };
    if (!next(1)) return;
    const auto action = args[1];
    WeatherKind kind{};
    if (weather) {
        if (action == "clear") kind = WeatherKind::clear;
        else if (action == "rain") kind = WeatherKind::rain;
        else if (action == "thunder") kind = WeatherKind::thunder;
        else return fail(translated("command.unknown.argument"));
    } else if (action != "set" && action != "add" && action != "query") {
        return fail(translated("command.unknown.argument"));
    }
    cursor += action.size();

    const auto sky = engine.globals();
    const auto current = day_time_.value_or(sky.day_time);
    int value{}; // An omitted weather duration asks the engine to draw one.
    if (!weather || args.size() != 2) {
        if (!next(2)) return;
        const auto arg = args[2];
        if (action == "query") {
            if (arg == "gametime") value = static_cast<int>(engine.time() % INT32_MAX);
            else if (arg == "daytime") value = static_cast<int>(current % 24000);
            else if (arg == "day") value = static_cast<int>(current / 24000 % INT32_MAX);
            else return fail(translated("command.unknown.argument"));
        } else if (action == "set" && arg == "day") value = 1000;
        else if (action == "set" && arg == "noon") value = 6000;
        else if (action == "set" && arg == "night") value = 13000;
        else if (action == "set" && arg == "midnight") value = 18000;
        else {
            auto ticks = duration(arg, weather ? 1 : 0, cursor, modern);
            if (!ticks) return fail(std::move(ticks.error()));
            value = *ticks;
        }
        if (args.size() > 3) {
            // A parsed number already advanced the cursor through its unit.
            cursor = args[0].size() + action.size() + arg.size() + 2;
            if (args.size() > 4 || !args[3].empty()) ++cursor;
            return fail(translated("command.unknown.argument"));
        }
    }
    if (action == "query") return send(numbered("commands.time.query", {value}, modern));
    const auto enqueue = [&](CommandBody body) {
        const auto admission = commands_.admit(std::move(body), DimensionId::overworld);
        if (!admission) {
            send(protocol::nbt::colored_text("Circuit could not queue the change.", "red"));
            return false;
        }
        actions_.emplace(*admission, Action{p.id});
        return true;
    };
    if (weather) {
        if (enqueue(SetWeather{kind, value})) send(translated("commands.weather.set." + std::string(action)));
        return;
    }
    const auto start = action == "add" ? current : 0;
    if (start >= INT64_MAX - value || !enqueue(SetDayTime{start + value})) return;
    day_time_ = start + value;
    broadcast(wire_.set_time(engine.time(), *day_time_, daylight_.value_or(sky.daylight_cycle)), out);
    send(numbered("commands.time.set", {action == "add" ? static_cast<int>(*day_time_ % 24000) : value}, modern));
}

void Sessions::clock_sync(const runtime::Engine& engine, net::Outbox& out) {
    if (players_.empty() || engine.time() % 20 != 19 || last_clock_ == engine.time()) return;
    const auto sky = engine.globals();
    broadcast(wire_.set_time(engine.time(), day_time_.value_or(sky.day_time), daylight_.value_or(sky.daylight_cycle)), out);
    last_clock_ = engine.time();
}

void Sessions::weather(const runtime::Engine& engine, net::Outbox& out) {
    day_time_.reset();
    daylight_.reset();
    const auto current = engine.globals().weather;
    if (current.rain_level != weather_.rain_level) broadcast(wire_.game_event(7, current.rain_level), out);
    if (current.thunder_level != weather_.thunder_level) broadcast(wire_.game_event(8, current.thunder_level), out);
    if (current.rain_visible() != weather_.rain_visible()) {
        broadcast(wire_.game_event(current.rain_visible() ? 1 : 2, 0), out);
        broadcast(wire_.game_event(7, current.rain_level), out);
        broadcast(wire_.game_event(8, current.thunder_level), out);
    }
    weather_ = current;
}

namespace {
server::Wire::MapPatch patch(const std::vector<std::uint8_t>& data, const std::vector<std::uint8_t>& previous) {
    constexpr auto side = gameplay::map_side;
    if (previous.empty()) return {0, 0, side, side, data};
    std::size_t x0 = side, x1 = 0, z0 = side, z1 = 0;
    for (std::size_t i = 0; i < data.size(); ++i) {
        if (data[i] == previous[i]) continue;
        x0 = std::min(x0, i % side);
        z0 = std::min(z0, i / side);
        x1 = std::max(x1, i % side);
        z1 = i / side;
    }
    if (x0 > x1) return {};
    server::Wire::MapPatch delta{static_cast<std::uint8_t>(x0), static_cast<std::uint8_t>(z0),
                                 static_cast<std::uint8_t>(x1 - x0 + 1), static_cast<std::uint8_t>(z1 - z0 + 1), {}};
    for (auto z = z0; z <= z1; ++z) {
        const auto row = data.data() + side * z;
        delta.colors.insert(delta.colors.end(), row + x0, row + x1 + 1);
    }
    return delta;
}
} // namespace

void Sessions::maps(const runtime::Engine& engine, net::Outbox& out) {
    std::map<int, std::vector<net::ConnId>> holders;
    for (auto& [id, c] : clients_) {
        std::set<int> carried;
        for (const auto& item : c.items)
            if (item.item == gameplay::items::filled_map && !item.empty())
                if (const auto map = wire_.components().varint_of(item.components, "map_id")) carried.insert(*map);
        for (int n : carried) holders[n].push_back(id);
        // Moving a map to a crafting slot or the cursor does not clear
        // the client's map data. Bound inactive snapshots per peer.
        for (auto i = c.maps.begin(); c.maps.size() > 128 && i != c.maps.end();) {
            if (carried.contains(i->first)) ++i;
            else i = c.maps.erase(i);
        }
    }
    for (const auto& [n, audience] : holders) {
        const auto* map = engine.map(n);
        if (!map) continue;
        std::vector<gameplay::MapMarker> markers;
        if (map->dimension == DimensionId::overworld) {
            for (const auto id : audience) {
                const auto& health = clients_.at(id).health;
                if (health && std::get<0>(*health) <= 0) continue;
                const auto& p = players_.at(id);
                if (auto marker = gameplay::player_marker_on(*map, p.position.x, p.position.z, p.yaw)) markers.push_back(*marker);
            }
        }
        for (const auto id : audience) {
            auto& sent = clients_.at(id).maps[n];
            const auto delta = patch(map->colors, sent.colors);
            const bool moved = sent.colors.empty() || markers != sent.markers;
            if (!moved && !delta.columns) continue;
            std::optional<std::span<const gameplay::MapMarker>> which;
            if (moved) which = markers;
            out.send(id, wire_.map_item_data(n, map->scale, map->locked, which, delta));
            if (moved) sent.markers = markers;
            if (delta.columns) sent.colors = map->colors;
        }
    }
}

} // namespace circuit::view
