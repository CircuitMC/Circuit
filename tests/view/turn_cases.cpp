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
        static const std::set<std::string> here{"zombie", "armor_stand", "oak_boat", "minecart", "item"};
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
    require(compared == 5, "the falls of the recording");
}

CIRCUIT_TEST("viewers follow a falling body in the turns of the recordings, 1.21.4") { fall("1.21.4"); }
CIRCUIT_TEST("viewers follow a falling body in the turns of the recordings, 1.21.8") { fall("1.21.8"); }
} // namespace
} // namespace circuit::test
