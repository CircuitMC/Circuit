// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>

namespace circuit::view {
using namespace contracts;
namespace {
std::optional<int> duration(std::string_view text, int scale) {
    if (text.empty()) return {};
    switch (text.back()) {
    case 'd': scale = 24000; text.remove_suffix(1); break;
    case 's': scale = 20; text.remove_suffix(1); break;
    case 't': scale = 1; text.remove_suffix(1); break;
    }
    if (text.empty() || text.find_first_not_of("0123456789.") != std::string_view::npos) return {};
    float value{};
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || end != text.data() + text.size()) return {};
    const auto ticks = std::round(value * static_cast<float>(scale));
    if (!std::isfinite(ticks) || static_cast<double>(ticks) > INT32_MAX) return {};
    return static_cast<int>(ticks);
}
} // namespace

void Sessions::broadcast(const net::Bytes& packet, net::Outbox& out) const {
    if (players_.empty()) return;
    const auto frame = out.share(packet);
    for (const auto& [id, _] : players_) out.send(id, frame);
}

void Sessions::calendar_command(const Player& p, const std::vector<std::string_view>& args, net::Outbox& out,
                                const runtime::Engine& engine) {
    namespace nbt = protocol::nbt;
    const auto reply = [&](std::string key, std::optional<int> number = {}) {
        auto message = nbt::Tag::compound();
        message.set("translate", nbt::Tag::string(std::move(key)));
        if (number) {
            auto with = nbt::Tag::list(nbt::TagType::int_);
            with.push(nbt::Tag::int_(*number));
            message.set("with", std::move(with));
        }
        out.send(p.id, wire_.system_chat(message));
    };
    if (args.size() < 2 || args.size() > 3) return;
    if (args[0] == "weather") {
        WeatherKind kind;
        if (args[1] == "clear") kind = WeatherKind::clear;
        else if (args[1] == "rain") kind = WeatherKind::rain;
        else if (args[1] == "thunder") kind = WeatherKind::thunder;
        else return;
        const auto ticks = args.size() == 2 ? 0 : duration(args[2], 20).value_or(-1);
        if (args.size() == 3 && ticks <= 0) return;
        admit(SetWeather{kind, ticks}, {p.id});
        reply("commands.weather.set." + std::string(args[1]));
        return;
    }
    if (args.size() != 3) return;
    const auto sky = engine.globals();
    const auto current = day_time_.value_or(sky.day_time);
    if (args[1] == "query") {
        std::int64_t value;
        if (args[2] == "gametime") value = static_cast<int>(engine.time() % INT32_MAX);
        else if (args[2] == "daytime") value = current % 24000;
        else if (args[2] == "day") value = current / 24000 % INT32_MAX;
        else return;
        reply("commands.time.query", static_cast<int>(value));
        return;
    }
    if (args[1] != "add" && args[1] != "set") return;
    auto ticks = duration(args[2], 1);
    if (args[1] == "set") {
        if (args[2] == "day") ticks = 1000;
        if (args[2] == "noon") ticks = 6000;
        if (args[2] == "night") ticks = 13000;
        if (args[2] == "midnight") ticks = 18000;
    }
    const auto start = args[1] == "add" ? current : 0;
    if (!ticks || start >= INT64_MAX - *ticks) return;
    day_time_ = start + *ticks;
    admit(SetDayTime{*day_time_}, {p.id});
    broadcast(wire_.set_time(engine.time(), *day_time_, daylight_.value_or(sky.daylight_cycle)), out);
    reply("commands.time.set", args[1] == "add" ? static_cast<int>(*day_time_ % 24000) : *ticks);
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
