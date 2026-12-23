// SPDX-License-Identifier: AGPL-3.0-only
#include "sensor_data.hpp"
#include <algorithm>
#include <bit>
#include <stdexcept>

namespace circuit::server {
namespace {
using protocol::nbt::Tag;
using Type = protocol::nbt::TagType;
using namespace gameplay::vibration;

const char* block_id(bool tuned) {
    return tuned ? "minecraft:calibrated_sculk_sensor" : "minecraft:sculk_sensor";
}

Tag uuid(entity::Uuid id) {
    const auto word = [](std::uint64_t n) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(n)); };
    return Tag::int_array({word(id.high >> 32), word(id.high), word(id.low >> 32), word(id.low)});
}

bool identifier(const Tag* tag, entity::Uuid& result, bool allow_zero = false) {
    if (!tag) return true;
    if (tag->type() != Type::int_array || tag->array().size() != 4) return false;
    const auto pair = [&](int index) {
        return static_cast<std::uint64_t>(tag->array()[index]) << 32 |
               static_cast<std::uint32_t>(tag->array()[index + 1]);
    };
    result = {pair(0), pair(2)};
    return allow_zero || result != entity::Uuid{};
}

constexpr auto tendrils = "minecraft:sculk_sensor_tendrils_clicking";
constexpr auto shrieker_id = "minecraft:sculk_shrieker";

Tag write_event(const Pending& pending) {
    const auto& signal = pending.signal;
    auto event = Tag::compound();
    event.set("distance", Tag::float_(pending.distance));
    auto point = Tag::list(Type::double_);
    for (const auto d : {signal.origin.x, signal.origin.y, signal.origin.z}) point.push(Tag::double_(d));
    event.set("pos", std::move(point));
    if (signal.source != entity::Uuid{}) event.set("source", uuid(signal.source));
    if (signal.projectile_owner != entity::Uuid{}) event.set("projectile_owner", uuid(signal.projectile_owner));
    event.set("game_event", Tag::string(signal.event == Event::tendrils
        ? tendrils : std::string(events.at(std::to_underlying(signal.event)).name)));
    return event;
}

bool keys(const Tag& tag, std::initializer_list<std::string_view> allowed) {
    return tag.type() == Type::compound && std::ranges::all_of(tag.keys(), [&](const auto& key) {
        return std::ranges::find(allowed, key) != allowed.end();
    });
}

bool read_event(const Tag& event, Pending& pending) {
    if (!keys(event, {"distance", "pos", "game_event", "source", "projectile_owner"})) return false;
    const auto* point = event.find("pos");
    const auto* distance = event.find("distance");
    const auto* id = event.find("game_event");
    if (!point || point->type() != Type::list || point->element() != Type::double_ || point->items().size() != 3 ||
        !distance || distance->type() != Type::float_ || !id || id->type() != Type::string) return false;
    const auto entry = std::ranges::find(events, id->text(), &Entry::name);
    auto& s = pending.signal;
    if (entry != events.end()) s.event = static_cast<Event>(entry - events.begin());
    else if (id->text() == tendrils) s.event = Event::tendrils;
    else return false;
    s.origin = {point->items()[0].real(), point->items()[1].real(), point->items()[2].real()};
    pending.distance = static_cast<float>(distance->real());
    return identifier(event.find("source"), s.source) && identifier(event.find("projectile_owner"), s.projectile_owner);
}

Tag write_listener(const std::optional<Pending>& pending, int version, contracts::BlockPos pos,
                   const char* type, const char* field, std::uint8_t value) {
    if (version != 769 && version != 772) throw std::invalid_argument("invalid listener version");
    auto data = Tag::compound();
    if (version == 772) data.set("components", Tag::compound());
    data.set(field, Tag::int_(value));
    data.set("listener", vibration_listener(pending));
    data.set("x", Tag::int_(pos.x));
    data.set("y", Tag::int_(pos.y));
    data.set("z", Tag::int_(pos.z));
    data.set("id", Tag::string(type));
    return data;
}

bool read_listener(const Tag& src, int version, const char* type, const char* field, std::uint8_t& value,
                   unsigned radius, std::optional<Pending>& pending) {
    if ((version != 769 && version != 772) ||
        !keys(src, {"x","y","z","id","keepPacked","components","listener",field})) return {};
    const auto* id = src.find("id");
    if (!id || id->type() != Type::string || id->text() != type) return {};
    if (const auto* extra = src.find("components"); extra && !keys(*extra, {})) return {};
    if (const auto* packed = src.find("keepPacked"); packed && (packed->type() != Type::byte_ || packed->integer())) return {};
    if (const auto* last = src.find(field)) {
        if (last->type() != Type::int_ || last->integer() < 0 || last->integer() > 15) return {};
        value = static_cast<std::uint8_t>(last->integer());
    }
    return read_vibration_listener(src, radius, pending);
}
} // namespace

Tag vibration_listener(const std::optional<Pending>& pending) {
    const bool selected = pending && !pending->delay;
    auto listener = Tag::compound();
    auto selector = Tag::compound();
    if (selected && pending->tick > INT64_MAX) throw std::invalid_argument("invalid vibration selection time");
    selector.set("tick", Tag::long_(selected ? static_cast<std::int64_t>(pending->tick) : -1));
    if (selected) selector.set("event", write_event(*pending));
    listener.set("selector", std::move(selector));
    listener.set("event_delay", Tag::int_(pending ? pending->delay : 0));
    if (pending && !selected) listener.set("event", write_event(*pending));
    return listener;
}

bool read_vibration_listener(const Tag& src, unsigned radius, std::optional<Pending>& pending) {
    pending.reset();
    if (const auto* listener = src.find("listener")) {
        if (!keys(*listener, {"selector","event","event_delay"})) return {};
        const auto* selector = listener->find("selector");
        const auto* delay = listener->find("event_delay");
        if (!selector || !keys(*selector, {"tick","event"}) || !delay || delay->type() != Type::int_ ||
            delay->integer() < 0 || delay->integer() > radius) return {};
        const auto* tick = selector->find("tick");
        const auto* selected = selector->find("event");
        const auto* current = listener->find("event");
        if (!tick || tick->type() != Type::long_ || (selected ? tick->integer() < 0 : tick->integer() != -1) ||
            bool(current) != (delay->integer() != 0) || (selected && current)) return {};
        if (selected || current) {
            auto& event = pending.emplace();
            if (!read_event(selected ? *selected : *current, event)) return {};
            if (selected) event.tick = static_cast<std::uint64_t>(tick->integer());
            else event.delay = static_cast<std::uint8_t>(delay->integer());
        }
    }
    return true;
}

Tag sensor_data(const Sensor& sensor, int version, contracts::BlockPos pos) {
    if (!sensor.valid()) throw std::invalid_argument("invalid sensor");
    return write_listener(sensor.pending, version, pos, block_id(sensor.calibrated),
                          "last_vibration_frequency", sensor.last);
}

Tag shrieker_data(const Shrieker& s, int version, contracts::BlockPos pos) {
    if (!s.valid()) throw std::invalid_argument("invalid shrieker");
    return write_listener(s.pending, version, pos, shrieker_id, "warning_level", s.warning);
}

std::optional<SensorRecord> read_sensor_data(const Tag& src, int version, bool tuned) {
    Sensor sensor{.calibrated = tuned};
    if (!read_listener(src, version, block_id(tuned), "last_vibration_frequency", sensor.last,
                       sensor.radius(), sensor.pending) || !sensor.valid()) return {};
    return SensorRecord(std::move(sensor));
}

std::optional<ShriekerRecord> read_shrieker_data(const Tag& src, int version) {
    Shrieker s;
    if (!read_listener(src, version, shrieker_id, "warning_level", s.warning, 8, s.pending) || !s.valid())
        return {};
    return ShriekerRecord(std::move(s));
}
namespace {
constexpr std::array<const char*,6> sides{"down", "up", "north", "south", "west", "east"};
constexpr auto catalyst_id = "minecraft:sculk_catalyst";

bool list_of(const Tag& values, Type type, std::size_t max) {
    return values.type() == Type::list && values.items().size() <= max &&
           (values.element() == type || (values.element() == Type::end && values.items().empty()));
}
} // namespace

Tag catalyst_data(const gameplay::catalyst::Cursors& cursors, int version, contracts::BlockPos pos) {
    auto values = Tag::list(cursors.empty() ? Type::end : Type::compound);
    for (const auto& c : cursors) {
        auto record = Tag::compound();
        record.set("charge", Tag::int_(c.charge));
        record.set("pos", Tag::int_array({c.pos.x, c.pos.y, c.pos.z}));
        record.set("decay_delay", Tag::int_(c.decay_delay));
        record.set("update_delay", Tag::int_(c.update_delay));
        if (c.faces) {
            auto names = Tag::list(*c.faces ? Type::string : Type::end);
            for (std::size_t i = 0; i < sides.size(); ++i)
                if (*c.faces & (1U << i)) names.push(Tag::string(sides[i]));
            record.set("facings", std::move(names));
        }
        values.push(std::move(record));
    }
    auto data = Tag::compound();
    data.set("cursors", std::move(values));
    if (version == 772) data.set("components", Tag::compound());
    data.set("x", Tag::int_(pos.x));
    data.set("y", Tag::int_(pos.y));
    data.set("z", Tag::int_(pos.z));
    data.set("id", Tag::string(catalyst_id));
    return data;
}

std::optional<gameplay::catalyst::Record> read_catalyst_data(const Tag& src, int version) {
    using namespace gameplay::catalyst;
    if ((version != 769 && version != 772) || !keys(src, {"x","y","z","id","keepPacked","components","cursors"}))
        return {};
    const auto* id = src.find("id");
    if (!id || id->type() != Type::string || id->text() != catalyst_id) return {};
    if (const auto* extra = src.find("components"); extra && !keys(*extra, {})) return {};
    if (const auto* packed = src.find("keepPacked"); packed && (packed->type() != Type::byte_ || packed->integer())) return {};
    const auto* entries = src.find("cursors");
    if (!entries) return Record::idle();
    if (!list_of(*entries, Type::compound, 32)) return {};
    Cursors records;
    for (const auto& tag : entries->items()) {
        if (!keys(tag, {"pos","charge","decay_delay","update_delay","facings"})) return {};
        const auto* pos = tag.find("pos");
        const auto* charge = tag.find("charge");
        if (!pos || pos->type() != Type::int_array || pos->array().size() != 3 ||
            !charge || charge->type() != Type::int_ || charge->integer() < 1 || charge->integer() > 1000)
            return {};
        auto& c = records.emplace_back();
        c.pos = {static_cast<int>(pos->array()[0]), static_cast<int>(pos->array()[1]), static_cast<int>(pos->array()[2])};
        if (!contracts::within_border(c.pos) || c.pos.y < -4096 || c.pos.y >= 4096) return {};
        c.charge = static_cast<std::uint16_t>(charge->integer());
        c.decay_delay = 1;
        const auto delay = [&](const char* field, std::uint16_t& value) {
            const auto* number = tag.find(field);
            if (!number) return true;
            if (number->type() != Type::int_ || number->integer() < 0 || number->integer() > UINT16_MAX) return false;
            value = static_cast<std::uint16_t>(number->integer());
            return true;
        };
        if (!delay("update_delay", c.update_delay) || !delay("decay_delay", c.decay_delay)) return {};
        if (const auto* list = tag.find("facings")) {
            if (!list_of(*list, Type::string, sides.size())) return {};
            auto& mask = c.faces.emplace();
            for (const auto& name : list->items()) {
                const auto found = std::ranges::find(sides, name.text());
                if (found == sides.end()) return {};
                const auto bit = 1U << (found - sides.begin());
                if (mask & bit) return {};
                mask |= bit;
            }
        }
    }
    return records.empty() ? Record::idle() : Record(std::move(records));
}
protocol::nbt::Tag conduit_data(const gameplay::conduit::State& c, int version,
                                std::optional<contracts::BlockPos> pos) {
    if (version != 769 && version != 772) throw std::invalid_argument("invalid conduit version");
    auto data = Tag::compound();
    if (c.target) data.set("Target", uuid(*c.target));
    if (pos) {
        if (version == 772) data.set("components", Tag::compound());
        data.set("x", Tag::int_(pos->x));
        data.set("y", Tag::int_(pos->y));
        data.set("z", Tag::int_(pos->z));
        data.set("id", Tag::string("minecraft:conduit"));
    }
    return data;
}

std::optional<gameplay::conduit::State> read_conduit_data(const Tag& src, int version) {
    if ((version != 769 && version != 772) ||
        !keys(src, {"x","y","z","id","keepPacked","components","Target"})) return {};
    const auto* id = src.find("id");
    if (!id || id->type() != Type::string || id->text() != "minecraft:conduit") return {};
    if (const auto* extra = src.find("components"); extra && !keys(*extra, {})) return {};
    if (const auto* packed = src.find("keepPacked"); packed && (packed->type() != Type::byte_ || packed->integer())) return {};
    gameplay::conduit::State state;
    if (const auto* target = src.find("Target"); target && !identifier(target, state.target.emplace(), true)) return {};
    return state;
}

protocol::nbt::Tag gateway_data(const gameplay::gateway::State& g, int version,
                                std::optional<contracts::BlockPos> pos) {
    if (!g.valid() || (version != 769 && version != 772)) throw std::invalid_argument("invalid end gateway");
    auto data = Tag::compound();
    if (g.exact) data.set("ExactTeleport", Tag::byte(1));
    if (pos) {
        if (version == 772) data.set("components", Tag::compound());
        data.set("x", Tag::int_(pos->x));
        data.set("y", Tag::int_(pos->y));
        data.set("z", Tag::int_(pos->z));
        data.set("id", Tag::string("minecraft:end_gateway"));
    }
    if (g.exit) data.set("exit_portal", Tag::int_array({g.exit->x, g.exit->y, g.exit->z}));
    data.set("Age", Tag::long_(g.age));
    return data;
}

std::optional<gameplay::gateway::State> read_gateway_data(const Tag& src, int version) {
    if ((version != 769 && version != 772) ||
        !keys(src, {"x","y","z","id","keepPacked","components","Age","ExactTeleport","exit_portal"})) return {};
    const auto* id = src.find("id");
    if (!id || id->type() != Type::string || id->text() != "minecraft:end_gateway") return {};
    if (const auto* extra = src.find("components"); extra && !keys(*extra, {})) return {};
    if (const auto* packed = src.find("keepPacked"); packed && (packed->type() != Type::byte_ || packed->integer())) return {};
    gameplay::gateway::State g;
    if (const auto* age = src.find("Age")) {
        if (age->type() != Type::long_) return {};
        g.age = age->integer();
    }
    if (const auto* exact = src.find("ExactTeleport")) {
        if (exact->type() != Type::byte_ || (exact->integer() != 0 && exact->integer() != 1)) return {};
        g.exact = exact->integer() != 0;
    }
    if (const auto* exit = src.find("exit_portal")) {
        if (exit->type() != Type::int_array || exit->array().size() != 3) return {};
        const auto& v = exit->array();
        g.exit = contracts::BlockPos{static_cast<int>(v[0]), static_cast<int>(v[1]), static_cast<int>(v[2])};
    }
    if (!g.valid()) return {};
    return g;
}
} // namespace circuit::server
