// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/protocol/sound_tables.hpp"
#include "../../src/view/sound_cue.hpp"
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
