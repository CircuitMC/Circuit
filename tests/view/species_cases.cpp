// SPDX-License-Identifier: AGPL-3.0-only
// What a player is sent about the behavior of single species.
#include "scene_fixture.hpp"
#include <circuit/contracts/mob_voice.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::test::scene;
namespace mob_voice = circuit::contracts::mob_voice;
namespace protocol = circuit::protocol;

struct Packet {
    std::string_view name;
    int category{};
    Vec3 at;
    float volume{}, pitch{};
};

std::vector<Packet> sounds(Scene& h) {
    std::vector<Packet> result;
    for (const auto& frame : h.selected({h.packet("sound")})) {
        auto opened = protocol::open_packet(frame).value();
        auto& r = opened.fields;
        Packet p;
        const auto holder = r.varint().value();
        require(holder > 0, "a registered sound");
        p.name = protocol::detail::sound_table(h.bundle.protocol)[static_cast<std::size_t>(holder - 1)];
        p.category = r.varint().value();
        const auto x = r.i32().value(), y = r.i32().value(), z = r.i32().value();
        p.at = {x / 8., y / 8., z / 8.};
        p.volume = r.f32().value();
        p.pitch = r.f32().value();
        result.push_back(p);
    }
    return result;
}

CIRCUIT_TEST("a voice reaches the players in earshot with its name, category, volume, pitch and place") {
    struct Row { std::string_view kind, name; int category; float volume; double heard, beyond; };
    // A sound louder than one carries 16 blocks for each unit; the loaded
    // area ends before the range of a warden does.
    constexpr std::array rows{Row{"cow", "minecraft:entity.cow.ambient", 6, .4f, 14., 18.},
                              Row{"zombie", "minecraft:entity.zombie.ambient", 5, 1.f, 14., 18.},
                              Row{"warden", "minecraft:entity.warden.ambient", 5, 4.f, 30., 0.}};
    for (const auto* game : releases) for (const auto& row : rows) for (const bool near : {true, false}) {
        if (!near && !row.beyond) continue;
        const double distance = near ? row.heard : row.beyond;
        Scene h(game);
        h.run("time set midnight"); // By day the zombie burns.
        h.run(std::format("summon {} {:.2f} 20.3 .5 {{NoAI:1b,NoGravity:1b,PersistenceRequired:1b}}", row.kind, distance + .5));
        h.stand({.5, 20.3, .5});
        std::vector<Packet> found;
        int records{};
        for (int i = 0; i < 900; ++i) {
            h.tick();
            records += static_cast<int>(of_kind(h.engine->events(), TraceKind::mob_voice).size());
            for (const auto& p : sounds(h)) if (p.name == row.name) found.push_back(p);
        }
        require(records > 0, std::format("the {} makes a sound within 900 ticks", row.kind));
        require(near ? static_cast<int>(found.size()) == records : found.empty(),
                std::format("{} of {} sounds of a {} at {}", found.size(), records, row.kind, distance));
        for (const auto& p : found)
            require(p.category == row.category && p.volume == row.volume && p.pitch >= .8f && p.pitch <= 1.2f &&
                    std::abs(p.at.x - distance - .5) < .126 && std::abs(p.at.y - 20.3) < .126,
                    std::format("the packet of a {}", row.kind));
    }
}

CIRCUIT_TEST("every voice has a sound in the registry of each version that makes it") {
    const auto holds = [](std::int32_t version, const mob_voice::Cue& cue) {
        return std::ranges::contains(protocol::detail::sound_table(version), cue.sound());
    };
    for (std::size_t v = 0; v < mob_voice::sounds.size(); ++v) {
        const mob_voice::Cue cue{.voice = static_cast<mob_voice::Voice>(v)};
        require(holds(769, cue) == (cue.voice != mob_voice::Voice::happy_ghast), cue.sound());
        require(holds(772, cue) == (cue.voice != mob_voice::Voice::pufferfish), cue.sound());
        if (!mob_voice::sounds[v].name.starts_with("wolf.")) continue;
        for (std::uint8_t set = 0; set < mob_voice::wolf_sets.size(); ++set) {
            const mob_voice::Cue other{.voice = cue.voice, .set = set};
            require(holds(772, other) && holds(769, other) == (set == mob_voice::classic), other.sound());
        }
    }
}

} // namespace
