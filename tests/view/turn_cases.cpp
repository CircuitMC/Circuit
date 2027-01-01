// SPDX-License-Identifier: AGPL-3.0-only
// What a viewer is told of bodies that fall, against recordings of official
// servers (tools/probe/topics/seen/walkers).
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
        static const std::set<std::string> here{"zombie", "armor_stand", "oak_boat", "minecart", "item", "tnt", "snowball", "egg",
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
    require(compared == 12, "the falls of the recording");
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
        if (kind == "ominous_item_spawner" || kind == "evoker_fangs") return {};
        avatar::Host host(("java-" + version).c_str(), contracts::portal_rules, nullptr, 1, true);
        host.join();
        host.command("difficulty normal");
        if (summoned) host.command(std::format("summon {} 4.5 11 4.5 {{Motion:[0.1d,0.3d,0.0d]}}", kind));
        else {
            host.command("item replace entity @s weapon.mainhand with " + kind);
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
    require(compared == 12, "the throws of the recording");
}

CIRCUIT_TEST("viewers follow thrown and shot things in the turns of the recordings, 1.21.4") { thrown("1.21.4"); }
CIRCUIT_TEST("viewers follow thrown and shot things in the turns of the recordings, 1.21.8") { thrown("1.21.8"); }
CIRCUIT_TEST("viewers follow a falling body in the turns of the recordings, 1.21.4") { fall("1.21.4"); }
CIRCUIT_TEST("viewers follow a falling body in the turns of the recordings, 1.21.8") { fall("1.21.8"); }

// Both releases keep a way of up to 0.002762 blocks for themselves (seen/tiny).
CIRCUIT_TEST("very short ways are told when they add up") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) for (const std::string kind : {"item_display", "cow"}) {
        avatar::Host host(version, contracts::portal_rules, nullptr, 1, true);
        host.join();
        host.command(std::format("summon {} 4.5 0 4.5 {{NoAI:1b,NoGravity:1b}}", kind));
        const std::vector moves{host.packet("move_entity_pos"), host.packet("move_entity_pos_rot"), host.packet("move_entity_rot"),
                                host.packet("entity_position_sync")};
        for (int i = 0; i < 6; ++i) host.tick();
        host.selected(moves);
        const auto moved = [&](std::string place) {
            host.command("tp @e[type=" + kind + "] " + place);
            std::vector<std::string> rows;
            for (int i = 0; i < 4; ++i) host.tick();
            for (const auto& packet : host.selected(moves)) {
                protocol::Reader in(packet);
                const auto name = in.varint().value();
                (void)in.varint();
                rows.push_back((name == moves[0] ? "pos " : name == moves[2] ? "rot " : "other ") + hex(in.rest()));
            }
            return rows;
        };
        const auto first = moved("4.5027 0.0 4.5");
        require(first.empty(), kind + " keeps 0.0027 blocks for itself");
        const auto second = moved("4.5028 0.0 4.5");
        require(second.size() == 1 && second[0].starts_with("pos 000b00000000"), kind + " tells 0.0028 blocks");
        require(moved("4.504 0.0 4.5").empty() && moved("4.505 0.0 4.5").empty(), kind + " keeps the next 0.0022");
        const auto third = moved("4.506 0.0 4.5");
        require(third.size() == 1 && third[0].starts_with("pos 000e00000000"), kind + " tells the sum of its steps");
    }
}
} // namespace
} // namespace circuit::test
