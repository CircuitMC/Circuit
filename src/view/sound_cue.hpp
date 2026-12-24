// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>
#include <stdexcept>
#include <string_view>

namespace circuit::view {

// A sound of both releases. A packet names it by its holder, which is the
// index of its registry plus one. Zero marks a release without the sound.
struct SoundCue {
    std::string_view early, late;
    int first, second;
    [[nodiscard]] constexpr int holder(std::int32_t protocol) const { return protocol == 769 ? first : second; }
};

inline constexpr SoundCue sound_cues[]{
    {"entity.camel.dash", "entity.camel.dash", 235, 237},
    {"entity.camel.dash_ready", "entity.camel.dash_ready", 236, 238},
    {"entity.camel.eat", "entity.camel.eat", 238, 240},
    {"entity.camel.saddle", "entity.camel.saddle", 240, 242},
    {"entity.camel.sit", "entity.camel.sit", 241, 243},
    {"entity.camel.stand", "entity.camel.stand", 242, 244},
    {"entity.donkey.angry", "entity.donkey.angry", 444, 447},
    {"entity.donkey.chest", "entity.donkey.chest", 445, 448},
    {"entity.donkey.eat", "entity.donkey.eat", 447, 450},
    {"", "block.dried_ghast.place", 0, 458},
    {"", "block.dried_ghast.place_in_water", 0, 459},
    {"", "block.dried_ghast.transition", 0, 460},
    {"", "entity.happy_ghast.equip", 0, 735},
    {"", "entity.happy_ghast.unequip", 0, 736},
    {"", "entity.happy_ghast.harness_goggles_up", 0, 737},
    {"", "entity.happy_ghast.harness_goggles_down", 0, 738},
    {"entity.horse.angry", "entity.horse.angry", 740, 765},
    {"entity.horse.armor", "entity.horse.armor", 741, 766},
    {"", "item.horse_armor.unequip", 0, 767},
    {"entity.horse.eat", "entity.horse.eat", 744, 770},
    {"entity.horse.jump", "entity.horse.jump", 747, 773},
    {"entity.horse.saddle", "entity.horse.saddle", 749, 775},
    {"", "item.lead.untied", 0, 839},
    {"entity.leash_knot.break", "item.lead.untied", 803, 839},
    {"", "item.lead.tied", 0, 840},
    {"entity.leash_knot.place", "item.lead.tied", 804, 840},
    {"", "item.lead.break", 0, 841},
    {"entity.llama.angry", "entity.llama.angry", 810, 847},
    {"entity.llama.chest", "entity.llama.chest", 811, 848},
    {"entity.llama.eat", "entity.llama.eat", 813, 850},
    {"entity.llama.spit", "entity.llama.spit", 815, 852},
    {"entity.llama.swag", "entity.llama.swag", 817, 854},
    {"entity.mule.angry", "entity.mule.angry", 887, 925},
    {"entity.mule.chest", "entity.mule.chest", 888, 926},
    {"entity.mule.eat", "entity.mule.eat", 890, 928},
    {"", "entity.pig.saddle", 0, 1142},
    {"event.raid.horn", "event.raid.horn", 1179, 1218},
    {"", "item.shears.snip", 0, 1298},
    {"entity.strider.happy", "entity.strider.happy", 1344, 1385},
    {"entity.strider.retreat", "entity.strider.retreat", 1345, 1386},
    {"entity.strider.eat", "entity.strider.eat", 1350, 1391},
    {"", "entity.strider.saddle", 0, 1392},
    {"", "item.saddle.unequip", 0, 1728},
};

// Resolves a sound while compiling; an unknown name does not compile.
consteval SoundCue sound_cue(std::string_view early, std::string_view late) {
    for (const auto& cue : sound_cues) if (cue.early == early && cue.late == late) return cue;
    throw std::invalid_argument("unknown sound");
}
consteval SoundCue sound_cue(std::string_view name) { return sound_cue(name, name); }

} // namespace circuit::view
