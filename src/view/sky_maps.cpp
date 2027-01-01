// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "calendar_feedback.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::view {
using namespace contracts;
void Sessions::broadcast(const net::Bytes& packet, net::Outbox& out) const {
    if (players_.empty()) return;
    const auto frame = out.share(packet);
    for (const auto& [id, _] : players_) out.send(id, frame);
}

void Sessions::calendar_command(const Player& p, const std::vector<std::string_view>& args, net::Outbox& out,
                                const runtime::Engine& engine) {
    using namespace command_feedback;
    const bool modern = bundle_.protocol == 772;
    const auto send = [&](const Tag& message) { out.send(p.id, wire_.system_chat(message)); };
    const auto parsed = server::parse_calendar(args);
    if (!parsed) {
        send(red_line(calendar_error(parsed.error(), modern)));
        std::string input(args.front());
        for (std::size_t i = 1; i < args.size(); ++i) {
            input += ' ';
            input += args[i];
        }
        return send(context(input, parsed.error().cursor, modern, ""));
    }
    const auto sky = engine.globals();
    const auto result = parsed->resolve(engine.time(), day_time_.value_or(sky.day_time));
    if (!result) return;
    const auto enqueue = [&](CommandBody body) {
        const auto admission = commands_.admit(std::move(body), DimensionId::overworld);
        if (!admission) {
            send(protocol::nbt::colored_text("Circuit could not queue the change.", "red"));
            return false;
        }
        actions_.emplace(*admission, Action{p.id});
        return true;
    };
    if (const auto* weather = std::get_if<SetWeather>(&result->change)) {
        if (!enqueue(*weather)) return;
    } else if (const auto* time = std::get_if<SetDayTime>(&result->change)) {
        if (!enqueue(*time)) return;
        day_time_ = time->time;
        broadcast(wire_.set_time(engine.time(), *day_time_, daylight_.value_or(sky.daylight_cycle)), out);
    }
    if (rule_set("sendCommandFeedback")) send(calendar_reply(*result, modern));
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
    const auto rain = [&](net::Bytes packet) {
        const auto frame = out.share(std::move(packet));
        for (const auto& [id, p] : players_)
            if (p.dimension == DimensionId::overworld) out.send(id, frame);
    };
    if (current.rain_level != weather_.rain_level) rain(wire_.game_event(7, current.rain_level));
    if (current.thunder_level != weather_.thunder_level) rain(wire_.game_event(8, current.thunder_level));
    if (current.rain_visible() != weather_.rain_visible()) {
        rain(wire_.game_event(current.rain_visible() ? 1 : 2, 0));
        rain(wire_.game_event(7, current.rain_level));
        rain(wire_.game_event(8, current.thunder_level));
    }
    weather_ = current;
}

namespace {
server::Wire::MapPatch patch(const std::vector<std::uint8_t>& data, const std::vector<std::uint8_t>* sent) {
    constexpr auto side = gameplay::map_side;
    if (!sent) return {0, 0, side, side, data};
    if (sent == &data) return {};
    const auto& previous = *sent;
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
    using Marker = gameplay::MapMarker;
    struct Audience {
        std::map<net::ConnId, bool> peers; // true for inventory holders
        std::map<EntityView::Target, std::pair<BlockPos, Direction>> frames;
        std::vector<const ComponentPatch*> decorations;
    };
    std::map<int, Audience> holders;
    const auto& codec = wire_.components();
    const auto decoration = codec.type_id("map_decorations");
    auto present = [&](const ItemStack& item, net::ConnId id, bool carried) -> Audience* {
        if (item.item != gameplay::items::filled_map || item.empty()) return nullptr;
        const auto number = codec.varint_of(item.components, "map_id");
        if (!number || *number < 0) return nullptr;
        auto& group = holders[*number];
        group.peers.try_emplace(id, carried);
        if (decoration && std::ranges::any_of(item.components.added(),
            [&](const auto& part) { return part.type == *decoration; }))
            group.decorations.push_back(&item.components);
        return &group;
    };
    for (const auto& [id, client] : clients_)
        for (const auto& item : client.items) present(item, id, true);
    view_.map_frames([&](net::ConnId id, EntityView::Target target, BlockPos p, Direction d, const ItemStack& item) {
        if (!clients_.contains(id)) return;
        if (auto* group = present(item, id, false))
            group->frames.try_emplace(target, p, d);
    });
    for (auto& [id, c] : clients_) {
        // Moving the item to a crafting slot or the cursor retains the
        // snapshot. A nearby frame can also keep it active without a slot.
        for (auto i = c.maps.begin(); c.maps.size() > 128 && i != c.maps.end();) {
            const auto entry = holders.find(i->first);
            if (entry != holders.end() && entry->second.peers.contains(id)) ++i;
            else i = c.maps.erase(i);
        }
    }
    for (const auto& [n, audience] : holders) try {
        const auto* map = engine.map(n);
        if (!map) continue;
        std::vector<std::pair<MapKey, Marker>> live;
        const bool ceiling = map->dimension == DimensionId::the_nether;
        const auto heading = ceiling ? gameplay::ceiling_heading(engine.globals().day_time) : std::uint8_t{};
        if (projects(map->dimension) && map->tracking_position) {
            for (const auto& [id, carried] : audience.peers) {
                if (!carried) continue;
                const auto& health = clients_.at(id).health;
                if (health && std::get<0>(*health) <= 0) continue;
                const auto& p = players_.at(id);
                if (p.dimension != map->dimension) continue;
                if (auto marker = gameplay::player_marker_on(*map, p.position.x, p.position.z, p.yaw)) {
                    if (ceiling && marker->type == gameplay::player_marker) marker->direction = heading;
                    live.emplace_back(id, *marker);
                }
            }
            std::set<BlockPos> active;
            for (const auto& [target, frame] : audience.frames) {
                if (target.first != map->dimension) continue;
                const auto& [p, face] = frame;
                const auto angle = face == Direction::south ? 0.f : face == Direction::west ? 90.f :
                                   face == Direction::north ? 180.f : 270.f;
                if (auto m = gameplay::positioned_marker(*map, gameplay::frame_marker, p.x, p.z, angle)) {
                    if (ceiling) {
                        const auto saved = std::ranges::find(map->frames, p, &gameplay::MapFrame::pos);
                        m->direction = saved != map->frames.end() && saved->facing < 16 ? saved->facing : heading;
                    }
                    if (active.insert(p).second) live.emplace_back(std::pair{p, true}, *m);
                }
            }
            for (const auto& frame : map->frames) {
                if (active.contains(frame.pos)) continue;
                if (auto m = gameplay::positioned_marker(*map, gameplay::frame_marker,
                        frame.pos.x, frame.pos.z, static_cast<float>(frame.angle))) {
                    if (ceiling && frame.facing < 16) m->direction = frame.facing;
                    live.emplace_back(std::pair{frame.pos, true}, *m);
                }
            }
        }
        // A decoration on a stack is inserted once by its NBT key. It
        // remains on the map when a plain copy takes the stack's place, so
        // clients could add them without end. Every viewer is sent all.
        constexpr std::size_t max_pins = 4096;
        if (projects(map->dimension)) {
            for (const auto& pin : map->banners) {
                if (auto mark = gameplay::positioned_marker(*map, 10 + pin.dye, pin.pos.x + .5, pin.pos.z + .5, 180.f)) {
                    mark->direction = pin.facing;
                    mark->label = pin.label;
                    live.emplace_back(std::pair{pin.pos, false}, std::move(*mark));
                }
            }
        }
        auto& chart = chart_marks_[n];
        std::vector<ComponentPatch> shown;
        for (const auto* patch : audience.decorations) {
            if (std::ranges::contains(shown, *patch)) continue;
            shown.push_back(*patch);
            if (chart.pins.size() >= max_pins || std::ranges::contains(chart.read, *patch)) continue;
            for (const auto& item : codec.map_points(*patch)) {
                if (chart.pins.size() >= max_pins) break;
                const auto type = gameplay::decoration_type(item.type);
                if (!type || chart.pins.contains(item.key)) continue;
                auto pin = gameplay::positioned_marker(*map, *type, item.x, item.z, item.rotation);
                if (pin) {
                    if (ceiling) pin->direction = heading;
                    chart.pins.insert(item.key);
                    live.emplace_back(item.key, *pin);
                }
            }
        }
        chart.read = std::move(shown);
        std::map<MapKey, std::size_t> positions;
        for (std::size_t i = 0; i < live.size(); ++i) positions.emplace(live[i].first, i);
        std::erase_if(chart.entries, [&](const auto& entry) {
            return !std::holds_alternative<std::string>(entry.first) && !positions.contains(entry.first);
        });
        for (auto& entry : chart.entries) {
            if (std::holds_alternative<std::string>(entry.first)) continue;
            const auto it = positions.find(entry.first);
            entry.second = live[it->second].second;
            positions.erase(it);
        }
        for (auto& e : live) if (positions.contains(e.first)) chart.entries.push_back(std::move(e));
        std::vector<Marker> markers;
        for (const auto& e : chart.entries) markers.push_back(e.second);
        limit_names(markers);
        const std::vector<Marker> hidden;
        if (!chart.colors || *chart.colors != map->colors)
            chart.colors = std::make_shared<const std::vector<std::uint8_t>>(map->colors);
        for (const auto& [id, carried] : audience.peers) {
            const auto& visible = players_.at(id).dimension == map->dimension ? markers : hidden;
            auto& sent = clients_.at(id).maps[n];
            const auto delta = patch(*chart.colors, sent.colors.get());
            const bool moved = !sent.colors || visible != sent.markers;
            if (sent.colors && !delta.columns) sent.colors = chart.colors;
            if (!moved && !delta.columns) continue;
            std::optional<std::span<const Marker>> which;
            if (moved) which = visible;
            out.send(id, wire_.map_item_data(n, map->scale, map->locked, which, delta));
            if (moved) sent.markers = visible;
            if (delta.columns) sent.colors = chart.colors;
        }
    } catch (const std::exception& e) {
        if (!tolerate(e, "a map", "It is not updated.")) throw;
    }
    std::erase_if(chart_marks_, [&](const auto& e) {
        return !holders.contains(e.first) && std::ranges::none_of(clients_, [&](const auto& entry) {
            return entry.second.maps.contains(e.first);
        });
    });
}

} // namespace circuit::view
