// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/protocol/sound_tables.hpp"
#include "../../src/server/wire.hpp"
#include "../../src/view/sound_cue.hpp"
#include <circuit/protocol/framing.hpp>
#include <format>

using namespace circuit;
using test::require;

CIRCUIT_TEST("every named sound maps back from its holder to its name on both protocols") {
    for (const auto& cue : view::sound_cues) {
        require(cue.first || cue.second, "a sound of at least one release");
        for (const int version : {769, 772}) {
            const auto names = protocol::detail::sound_table(version);
            const auto name = version == 769 ? cue.early : cue.late;
            const auto holder = cue.holder(version);
            require(name.empty() == !holder, std::format("a name goes with a holder: {} on {}", name, version));
            if (!holder) continue;
            require(holder > 0 && static_cast<std::size_t>(holder) <= names.size(), std::format("a holder of {} on {}", name, version));
            const auto found = names[static_cast<std::size_t>(holder) - 1];
            require(found == std::format("minecraft:{}", name), std::format("holder {} on {} is {} and not {}", holder, version, found, name));
        }
    }
}

CIRCUIT_TEST("happy ghast and ghastling packets select the named sounds on protocol 772") {
    using Voice = server::Wire::HostileVoice;
    const server::Wire wire(772);
    const auto names = protocol::detail::sound_table(772);
    const auto check = [&](const protocol::Bytes& bytes, std::string_view sound) {
        auto packet = protocol::open_packet(bytes).value();
        const auto holder = packet.fields.varint().value();
        require(holder > 0 && static_cast<std::size_t>(holder) <= names.size() &&
                names[static_cast<std::size_t>(holder) - 1] == sound, sound);
    };
    for (auto voice : {Voice::happy_ghast, Voice::ghastling}) {
        const auto kind = voice == Voice::happy_ghast ? "happy_ghast" : "ghastling";
        check(wire.spawn_egg_sound({}, 4, -480, 4, 1.f, 0, voice), std::format("minecraft:entity.{}.ambient", kind));
        check(wire.hostile_hurt_sound(voice, false, 4, -480, 4, 1.f, 0), std::format("minecraft:entity.{}.hurt", kind));
        check(wire.hostile_hurt_sound(voice, true, 4, -480, 4, 1.f, 0), std::format("minecraft:entity.{}.death", kind));
    }
    check(wire.ghastling_sound(3, 0), "minecraft:entity.ghastling.spawn");
}
