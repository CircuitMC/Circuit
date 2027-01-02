// SPDX-License-Identifier: AGPL-3.0-only
// What a viewer is told of bodies that fall, against recordings of official
// servers (tools/probe/topics/seen/walkers, throws and shots).
#include "avatar_fixture.hpp"
#include "probe.hpp"
#include <format>

namespace circuit::test {
namespace {
constexpr std::array told{"move_entity_pos", "move_entity_pos_rot", "move_entity_rot", "entity_position_sync", "set_entity_motion",
                          "set_entity_data", "damage_event"};

std::string hex(std::span<const std::byte> bytes) {
    std::string text;
    for (auto byte : bytes) text += std::format("{:02x}", std::to_integer<int>(byte));
    return text;
}

// Creatures look around at random, which their heads and angles show.
// This server makes the first step of a body in the tick in which it shows
// it, an official one tells it two ticks later: the first two ticks are one
// here. A wound is told in its own tick.
std::string line(int tick, std::string_view name, std::string_view fields) {
    if (name == "entity_position_sync") return std::format("{} full", tick); // the floors differ
    if (name == "set_entity_data" || name == "damage_event") return std::format("{} {}", tick, name);
    return std::format("{} {} {}", tick, name, fields);
}

void fall(const std::string& version) {
    int compared{};
    replay_probe("seen/walkers", version, [&](const std::string& scene, const auth::Json& value) -> std::string {
        if (!scene.starts_with("falling ")) return {};
        const auto name = scene.substr(8);
        static const std::set<std::string> here{"zombie", "armor_stand", "oak_boat", "minecart", "item", "snowball", "egg",
                                                "ender_pearl", "firework_rocket", "wind_charge", "arrow"};
        if (!here.contains(name)) return {};
        std::vector<std::string> official, own;
        for (const auto& row : value.items()) {
            const auto& packet = row.items()[1].as_string();
            if (std::ranges::contains(told, packet))
                official.push_back(line(std::max(1, static_cast<int>(row.items()[0].as_number())), packet, row.items()[2].as_string()));
        }
        avatar::Host host(("java-" + version).c_str(), contracts::portal_rules, nullptr, 1, true);
        host.join();
        host.command("difficulty normal");
        host.command("time set 18000"); // zombies burn by day
        for (int i = 0; i < 5; ++i) host.tick();
        // The sand and the anvil before them lie under the last three.
        const int height = name == "zombie" || name == "armor_stand" ? 15 : 13;
        host.command(std::format("summon {} 4.5 {} 4.5 {}", name, height, name == "item" ? "{Item:{id:\"minecraft:stone\",count:1}}" : "{}"));
        int first = -1, number{};
        for (int tick = 0; tick < 70; ++tick) {
            host.tick();
            if (tick % 20 == 0) host.answer();
            std::vector<int> ids{host.packet("add_entity")};
            for (const auto* packet : told) ids.push_back(host.packet(packet));
            for (const auto& packet : host.selected(ids)) {
                protocol::Reader in(packet);
                const auto id = in.varint().value(), who = in.varint().value();
                if (id == host.packet("add_entity")) {
                    first = tick;
                    number = who;
                } else if (first >= 0 && who == number) {
                    const auto name = *std::ranges::find(told, id, [&](const char* n) { return host.packet(n); });
                    const int late = id == host.packet("damage_event") ? 1 : 2;
                    own.push_back(line(tick == first ? 1 : tick - first + late, name, hex(in.rest())));
                }
            }
        }
        ++compared;
        // An item at rest falls for four ticks at a time, which ones depends on its number.
        const auto late = [&](const std::string& text) { return std::stoi(text) >= (name == "item" ? 41 : 60); };
        std::erase_if(official, late);
        std::erase_if(own, late);
        if (own == official) return {};
        std::string text;
        for (std::size_t i = 0; i < std::max(own.size(), official.size()); ++i) {
            const auto a = i < official.size() ? official[i] : "-", b = i < own.size() ? own[i] : "-";
            if (a != b) text += std::format("\n  official {} | own {}", a, b);
        }
        return text;
    });
    require(compared == 11, "the falls of the recording");
}

// The names of the packets of every tick after a body appeared, as the scene has them.
std::vector<std::string> followed(avatar::Host& host, int ticks) {
    static const std::map<std::string_view, std::string_view> names{{"move_entity_pos", "pos"}, {"move_entity_pos_rot", "pos_rot"},
        {"move_entity_rot", "rot"}, {"entity_position_sync", "full"}, {"set_entity_motion", "motion"}, {"set_entity_data", "data"},
        {"projectile_power", "projectile_power"}, {"remove_entities", "remove"}};
    std::vector<int> ids{host.packet("add_entity")};
    for (const auto& [name, brief] : names) ids.push_back(host.packet(name));
    host.selected(ids);
    std::vector<std::string> rows;
    int first = -1, number{};
    for (int tick = 0; tick < ticks; ++tick) {
        host.tick();
        if (tick % 20 == 0) host.answer();
        std::string text;
        bool removed{};
        for (const auto& packet : host.selected(ids)) {
            protocol::Reader in(packet);
            const auto id = in.varint().value();
            auto who = in.varint().value();
            if (id == host.packet("add_entity") && first < 0) {
                first = tick;
                number = who;
                continue;
            }
            const bool gone = id == host.packet("remove_entities");
            if (gone) who = in.varint().value();
            if (first < 0 || who != number) continue;
            const auto& brief = std::ranges::find(names, id, [&](const auto& row) { return host.packet(row.first); })->second;
            // The first tick holds the appearance with its data and motion as well.
            text += (text.empty() ? "" : " ") + std::string(brief);
            removed |= gone;
        }
        if (first < 0 || text.empty()) continue;
        if (tick == first) text = text.substr(std::min(text.find("pos"), text.size()));
        rows.push_back(std::format("{} {}", tick == first ? 1 : tick - first + 2, text));
        if (removed) break;
    }
    return rows;
}

void thrown(const std::string& version) {
    int compared{};
    replay_probe("seen/throws", version, [&](const std::string& scene, const auth::Json& value) -> std::string {
        const bool summoned = scene.starts_with("summoned ");
        if (!summoned && !(scene.starts_with("alice throws ") && scene.ends_with(" at -60 degrees"))) return {};
        const auto begin = summoned ? 9 : 13;
        const auto kind = scene.substr(begin, scene.find(' ', begin) - begin);
        // These stay where they are, and a potion without contents is not given here.
        if (kind == "ominous_item_spawner" || kind == "evoker_fangs" || kind == "splash_potion") return {};
        avatar::Host host(("java-" + version).c_str(), contracts::portal_rules, nullptr, 1, true);
        host.join();
        host.command("difficulty normal");
        for (int i = 0; i < 5; ++i) host.tick();
        if (summoned) host.command(std::format("summon {} 4.5 11 4.5 {{Motion:[0.1d,0.3d,0.0d]}}", kind));
        else {
            static const std::map<std::string, std::uint16_t> items{{"snowball", items::snowball}, {"egg", items::egg},
                {"ender_pearl", items::ender_pearl}, {"experience_bottle", items::experience_bottle},
                {"wind_charge", items::wind_charge}, {"fishing_rod", items::fishing_rod}};
            host.give(36, items.at(kind));
            for (int i = 0; i < 5; ++i) host.tick();
            host.input(host.play("use_item").varint(0).varint(1).f32(0).f32(-60).take());
        }
        auto own = followed(host, 30);
        std::vector<std::string> official;
        for (const auto& row : value.find("packets")->items())
            if (const auto tick = static_cast<int>(row.items()[0].as_number()); tick > 0)
                official.push_back(std::format("{} {}", tick, row.items()[1].as_string()));
        // The ways end in other ticks, because the places are others.
        const auto late = [](const std::string& text) { return std::stoi(text) > 14; };
        std::erase_if(official, late);
        std::erase_if(own, late);
        ++compared;
        if (own == official) return {};
        std::string text;
        for (const auto& row : official) text += "\n  official " + row;
        for (const auto& row : own) text += "\n  own " + row;
        return text;
    });
    require(compared == 11, "the throws of the recording");
}

// What the witness of a shot is told, tick by tick, as the scene has it. An official server tells of a move in the next
// tick, of a wound or an end in its own. This one tells both at the end of the same tick.
std::vector<std::string> witnessed(avatar::Host& host, int ticks, int cow) {
    static const std::map<std::string_view, std::string_view> names{{"move_entity_pos", "pos"}, {"move_entity_pos_rot", "pos_rot"},
        {"move_entity_rot", "rot"}, {"entity_position_sync", "full"}, {"set_entity_motion", "motion"}, {"rotate_head", "head"},
        {"set_entity_data", "data"}, {"damage_event", "damage"}, {"entity_event", "event"}, {"remove_entities", "remove"}, {"sound", "sound"}};
    std::vector<int> ids{host.packet("add_entity")};
    for (const auto& [name, brief] : names) ids.push_back(host.packet(name));
    std::map<int, std::string> bodies{{cow, "cow"}};
    std::vector<std::string> rows;
    int first = -1, shots{};
    for (int tick = 0; tick < ticks; ++tick) {
        host.tick();
        if (tick % 20 == 0) host.answer();
        for (const auto& packet : host.selected(ids)) {
            protocol::Reader in(packet);
            const auto id = in.varint().value();
            if (id == host.packet("add_entity")) {
                const auto who = in.varint().value();
                bodies[who] = ++shots == 1 ? "shot" : std::format("shot {}", shots);
                if (first < 0) first = tick;
                rows.push_back("0 " + bodies[who] + " add");
                continue;
            }
            if (first < 0) continue;
            const std::string brief(std::ranges::find(names, id, [&](const auto& row) { return host.packet(row.first); })->second);
            const int now = tick - first + 1;
            if (brief == "sound") {
                rows.push_back(std::format("{} sound", now));
                continue;
            }
            if (brief == "remove") (void)in.varint();
            const auto who = brief == "event" ? in.i32().value() : in.varint().value();
            const auto body = bodies.find(who);
            if (body == bodies.end()) continue;
            if (brief == "event") rows.push_back(std::format("{} {} event {}", now, body->second, in.u8().value()));
            else if (brief == "remove" || brief == "damage") rows.push_back(std::format("{} {} {}", now, body->second, brief));
            else {
                // What official servers tell of a shot in its first two ticks is told in the tick of its appearance, or in the
                // next one if it is news by then.
                const auto at = std::format("{} {} ", body->second != "cow" && tick <= first + 1 ? now : now + 1, body->second);
                const auto text = brief == "data" ? "data " + hex(in.rest()) : brief;
                rows.push_back(at + text);
            }
        }
    }
    return rows;
}

void shot(const std::string& version) {
    int compared{};
    replay_probe("seen/shots", version, [&](const std::string& scene, const auth::Json& value) -> std::string {
        static const std::map<std::string, std::string> cows{{"an arrow in a cow", "arrow"}, {"three arrows in a cow", "arrow"},
            {"a burning arrow in a cow", "arrow"}, {"a spectral arrow in a cow", "spectral_arrow"}, {"a trident in a cow", "trident"}};
        static const std::map<std::string, std::pair<std::uint16_t, int>> draws{{"a full draw, far", {items::bow, 25}},
            {"a short draw", {items::bow, 6}}, {"a trident, far", {items::trident, 16}}};
        const auto cow = cows.find(scene);
        const auto draw = draws.find(scene);
        if (cow == cows.end() && draw == draws.end()) return {};
        avatar::Host host(("java-" + version).c_str(), contracts::portal_rules, nullptr, 1, true);
        host.join();
        host.command("difficulty normal");
        for (int i = 0; i < 5; ++i) host.tick();
        int last = 48, number = -1;
        if (cow != cows.end()) {
            host.selected({});
            host.command("summon cow 8.5 0 4.5 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b}");
            host.tick();
            const auto seen = host.selected({host.packet("add_entity")});
            require(seen.size() == 1, "one cow");
            number = protocol::open_packet(seen.front())->fields.varint().value();
            // As old as the one of the recording, whose place is told again in the 60th tick after its first.
            int rest{};
            for (const auto& row : value.items())
                for (const auto& what : row.items()[1].items())
                    if (what.as_string() == "cow pos") rest = static_cast<int>(row.items()[0].as_number());
            for (int i = rest; i < 60; ++i) host.tick();
            const std::string extra = scene.contains("burning") ? "Fire:100s," : "";
            for (int i = 0; i < (scene.starts_with("three") ? 3 : 1); ++i)
                host.command(std::format("summon {} 3.2 0.7 {} {{{}Motion:[1.45d,0.0d,0.0d]}}", cow->second, 4.5 + .2 * i, extra));
        } else {
            last = 22; // the floor is nearer than in the recording
            host.give(36, draw->second.first);
            host.give(45, items::arrow);
            for (int i = 0; i < 5; ++i) host.tick();
            host.input(host.play("use_item").varint(0).varint(1).f32(0).f32(-60).take());
            for (int i = 0; i < draw->second.second; ++i) host.tick();
            host.input(host.play("player_action").varint(5).i64(0).u8(0).varint(2).take());
        }
        host.selected({});
        auto own = witnessed(host, last + 2, number);
        std::vector<std::string> official;
        for (const auto& row : value.items())
            for (const auto& what : row.items()[1].items()) {
                const auto tick = static_cast<int>(row.items()[0].as_number());
                const auto& text = what.as_string();
                official.push_back(std::format("{} {}", tick ? tick : text.ends_with(" add") ? 0 : 1, text));
            }
        // The witness of the recording stands too far away to hear the bow.
        // A cow may moo before it is hit.
        if (scene.contains("burning")) last = 24; // the health after a burn is told a tick later here
        const auto other = [&](const std::string& text) {
            return std::stoi(text) > last || (text.ends_with(" sound") && (draw != draws.end() || std::stoi(text) < 4));
        };
        std::erase_if(official, other);
        std::erase_if(own, other);
        // Official servers visit the bodies of one tick in no order.
        const auto sort = [](std::vector<std::string>& rows) {
            std::ranges::stable_sort(rows, {}, [](const std::string& text) {
                const auto body = text.contains(" cow ") ? 0 : text.contains(" sound") ? 1 : text.contains("shot 2") ? 3 : text.contains("shot 3") ? 4 : 2;
                return std::pair{std::stoi(text), body};
            });
        };
        sort(official);
        sort(own);
        ++compared;
        if (own == official) return {};
        std::string text;
        for (const auto& row : official) text += "\n  official " + row;
        for (const auto& row : own) text += "\n  own " + row;
        return text;
    });
    require(compared == 8, "the shots of the recording");
}

CIRCUIT_TEST("a witness of shots and of a cow that they hit is told as in the recordings, 1.21.4") { shot("1.21.4"); }
CIRCUIT_TEST("a witness of shots and of a cow that they hit is told as in the recordings, 1.21.8") { shot("1.21.8"); }
CIRCUIT_TEST("viewers follow thrown and shot things in the turns of the recordings, 1.21.4") { thrown("1.21.4"); }
CIRCUIT_TEST("viewers follow thrown and shot things in the turns of the recordings, 1.21.8") { thrown("1.21.8"); }
CIRCUIT_TEST("viewers follow a falling body in the turns of the recordings, 1.21.4") { fall("1.21.4"); }
CIRCUIT_TEST("viewers follow a falling body in the turns of the recordings, 1.21.8") { fall("1.21.8"); }
} // namespace
} // namespace circuit::test
