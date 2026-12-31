// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/apiary.hpp>
#include <circuit/gameplay/animal_name.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/living.hpp>

// The effects of a bee in a hive, in the form of the rules and in that of
// the saved hive.
namespace circuit::gameplay::hive_resident {

inline std::vector<effects::Effect> effects_of(const contracts::apiary::Bee& bee) {
    std::vector<effects::Effect> list;
    for (const auto& saved : bee.effects) {
        auto& effect = list.emplace_back(effects::Effect{saved.id, {}});
        for (const auto& l : saved.levels)
            effect.levels.push_back({l.amplifier, l.duration, l.ambient, l.particles, l.icon});
    }
    return list;
}

inline void keep_effects(contracts::apiary::Bee& bee, const std::vector<effects::Effect>& list) {
    bee.effects.clear();
    for (const auto& effect : list) {
        auto& saved = bee.effects.emplace_back(contracts::apiary::Effect{effect.id, {}});
        for (const auto& l : effect.levels)
            saved.levels.push_back({l.amplifier, l.duration, l.ambient, l.particles, l.icon});
    }
}

// Whether the rules can bring this bee out again. The form alone is checked
// by Bee::valid().
inline bool valid(const contracts::apiary::Bee& bee) {
    return bee.valid() && (!bee.has(contracts::apiary::Bee::extra_field) ||
                           (AnimalName::valid_text(bee.name) && bee.frozen <= damage::frozen_max &&
                            living::valid_effects(effects_of(bee))));
}
inline bool valid(const contracts::apiary::Hive& hive) {
    return hive.valid() && std::ranges::all_of(hive.bees, [](const auto& bee) { return valid(bee); });
}
// Names are kept in the encoding of one protocol.
inline bool fits(const contracts::apiary::Hive& hive, std::int32_t protocol) {
    return std::ranges::all_of(hive.bees, [&](const auto& bee) { return bee.name.empty() || bee.name.protocol() == protocol; });
}

} // namespace circuit::gameplay::hive_resident
