// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// The sounds creatures make from time to time without a cause. The names,
// volumes and categories are those of the packets of both official servers,
// except for a guardian, a dolphin and a laden allay, whose sounds in water
// or with an item minecraft.wiki lists ("Guardian", "Dolphin", "Allay").
namespace circuit::contracts::mob_voice {

enum class Voice : std::uint8_t {
    allay_empty, allay_laden, armadillo, axolotl_air, axolotl_water, bat, blaze, bogged, camel, cat,
    cat_stray, cat_purr, cat_purreow, chicken, cod, cow, creaking, dolphin, dolphin_water, donkey, drowned,
    drowned_water, elder_guardian, elder_guardian_land, enderman, enderman_scream, endermite, evoker, fox,
    fox_screech, fox_sleep, frog, ghast, glow_squid, goat, goat_screaming, guardian, guardian_land,
    happy_ghast, hoglin, hoglin_angry, hoglin_retreat, horse, husk, illusioner, llama, mule, ocelot, panda,
    panda_aggressive, panda_worried, phantom, pig, piglin, piglin_brute, piglin_brute_angry, pillager,
    polar_bear, polar_bear_young, pufferfish, rabbit, ravager, salmon, sheep, shulker, silverfish, skeleton,
    skeleton_horse, sniffer, snow_golem, spider, squid, stray, strider, tropical_fish, turtle, vex, villager,
    vindicator, wandering_trader, warden, warden_agitated, warden_angry, witch, wither, wither_skeleton, wolf,
    wolf_pant, wolf_whine, wolf_growl, zoglin, zoglin_angry, zombie, zombie_horse, zombie_villager,
    zombified_piglin, zombified_piglin_angry
};

struct MobSound {
    std::string_view name; // after "minecraft:entity."
    float volume;
    bool hostile; // otherwise neutral
};
inline constexpr std::array sounds{
    MobSound{"allay.ambient_without_item", .4f, false},
    MobSound{"allay.ambient_with_item", .4f, false},
    MobSound{"armadillo.ambient", 1.f, false},
    MobSound{"axolotl.idle_air", 1.f, false},
    MobSound{"axolotl.idle_water", 1.f, false},
    MobSound{"bat.ambient", .1f, false},
    MobSound{"blaze.ambient", 1.f, true},
    MobSound{"bogged.ambient", 1.f, true},
    MobSound{"camel.ambient", .8f, false},
    MobSound{"cat.ambient", 1.f, false},
    MobSound{"cat.stray_ambient", 1.f, false},
    MobSound{"cat.purr", 1.f, false},
    MobSound{"cat.purreow", 1.f, false},
    MobSound{"chicken.ambient", 1.f, false},
    MobSound{"cod.ambient", 1.f, false},
    MobSound{"cow.ambient", .4f, false},
    MobSound{"creaking.ambient", 1.f, true},
    MobSound{"dolphin.ambient", 1.f, false},
    MobSound{"dolphin.ambient_water", 1.f, false},
    MobSound{"donkey.ambient", .8f, false},
    MobSound{"drowned.ambient", 1.f, true},
    MobSound{"drowned.ambient_water", 1.f, true},
    MobSound{"elder_guardian.ambient", 1.f, true},
    MobSound{"elder_guardian.ambient_land", 1.f, true},
    MobSound{"enderman.ambient", 1.f, true},
    MobSound{"enderman.scream", 1.f, true},
    MobSound{"endermite.ambient", 1.f, true},
    MobSound{"evoker.ambient", 1.f, true},
    MobSound{"fox.ambient", 1.f, false},
    MobSound{"fox.screech", 2.f, false},
    MobSound{"fox.sleep", 1.f, false},
    MobSound{"frog.ambient", 1.f, false},
    MobSound{"ghast.ambient", 5.f, true},
    MobSound{"glow_squid.ambient", .4f, false},
    MobSound{"goat.ambient", 1.f, false},
    MobSound{"goat.screaming.ambient", 1.f, false},
    MobSound{"guardian.ambient", 1.f, true},
    MobSound{"guardian.ambient_land", 1.f, true},
    MobSound{"happy_ghast.ambient", 1.f, false},
    MobSound{"hoglin.ambient", 1.f, true},
    MobSound{"hoglin.angry", 1.f, true},
    MobSound{"hoglin.retreat", 1.f, true},
    MobSound{"horse.ambient", .8f, false},
    MobSound{"husk.ambient", 1.f, true},
    MobSound{"illusioner.ambient", 1.f, true},
    MobSound{"llama.ambient", .8f, false},
    MobSound{"mule.ambient", .8f, false},
    MobSound{"ocelot.ambient", 1.f, false},
    MobSound{"panda.ambient", 1.f, false},
    MobSound{"panda.aggressive_ambient", 1.f, false},
    MobSound{"panda.worried_ambient", 1.f, false},
    MobSound{"phantom.ambient", 1.f, true},
    MobSound{"pig.ambient", 1.f, false},
    MobSound{"piglin.ambient", 1.f, true},
    MobSound{"piglin_brute.ambient", 1.f, true},
    MobSound{"piglin_brute.angry", 1.f, true},
    MobSound{"pillager.ambient", 1.f, true},
    MobSound{"polar_bear.ambient", 1.f, false},
    MobSound{"polar_bear.ambient_baby", 1.f, false},
    MobSound{"puffer_fish.ambient", 1.f, false},
    MobSound{"rabbit.ambient", 1.f, false},
    MobSound{"ravager.ambient", 1.f, true},
    MobSound{"salmon.ambient", 1.f, false},
    MobSound{"sheep.ambient", 1.f, false},
    MobSound{"shulker.ambient", 1.f, true},
    MobSound{"silverfish.ambient", 1.f, true},
    MobSound{"skeleton.ambient", 1.f, true},
    MobSound{"skeleton_horse.ambient", .8f, false},
    MobSound{"sniffer.idle", 1.f, false},
    MobSound{"snow_golem.ambient", 1.f, false},
    MobSound{"spider.ambient", 1.f, true},
    MobSound{"squid.ambient", .4f, false},
    MobSound{"stray.ambient", 1.f, true},
    MobSound{"strider.ambient", 1.f, false},
    MobSound{"tropical_fish.ambient", 1.f, false},
    MobSound{"turtle.ambient_land", 1.f, false},
    MobSound{"vex.ambient", 1.f, true},
    MobSound{"villager.ambient", 1.f, false},
    MobSound{"vindicator.ambient", 1.f, true},
    MobSound{"wandering_trader.ambient", 1.f, false},
    MobSound{"warden.ambient", 4.f, true},
    MobSound{"warden.agitated", 4.f, true},
    MobSound{"warden.angry", 4.f, true},
    MobSound{"witch.ambient", 1.f, true},
    MobSound{"wither.ambient", 1.f, true},
    MobSound{"wither_skeleton.ambient", 1.f, true},
    MobSound{"wolf.ambient", .4f, false},
    MobSound{"wolf.pant", .4f, false},
    MobSound{"wolf.whine", .4f, false},
    MobSound{"wolf.growl", .4f, false},
    MobSound{"zoglin.ambient", 1.f, true},
    MobSound{"zoglin.angry", 1.f, true},
    MobSound{"zombie.ambient", 1.f, true},
    MobSound{"zombie_horse.ambient", .8f, false},
    MobSound{"zombie_villager.ambient", 1.f, true},
    MobSound{"zombified_piglin.ambient", 1.f, true},
    MobSound{"zombified_piglin.angry", 1.f, true},
};
static_assert(sounds.size() == std::to_underlying(Voice::zombified_piglin_angry) + 1U);

// The sound sets of wolves on 1.21.8, by registry id. The classic one has
// the names without an infix, which are the only ones on 1.21.4.
inline constexpr std::array<std::string_view, 7> wolf_sets{"angry", "big", "", "cute", "grumpy", "puglin", "sad"};
inline constexpr std::uint8_t classic = 2;

struct Cue {
    Voice voice{};
    std::uint8_t set{classic}; // wolf_sets
    std::int32_t x8{}, y8{}, z8{}; // the place of the packet, in eighths of a block
    float pitch{1};
    bool operator==(const Cue&) const = default;

    [[nodiscard]] std::string sound() const {
        const auto name = sounds[std::to_underlying(voice)].name;
        const auto infix = wolf_sets[set];
        if (infix.empty()) return "minecraft:entity." + std::string(name);
        return "minecraft:entity.wolf_" + std::string(infix) + std::string(name.substr(4));
    }
};

// Trace fields b and c. pos is the cell of the creature's feet; truncation
// toward zero leaves each coordinate up to a whole block past its cell.
[[nodiscard]] inline std::uint64_t place(const Cue& cue, BlockPos cell) noexcept {
    const auto part = [](std::int32_t eighths, std::int32_t block) {
        return static_cast<std::uint64_t>(eighths - block * 8) & 15U;
    };
    return std::to_underlying(cue.voice) | std::uint64_t{cue.set} << 8 | part(cue.x8, cell.x) << 16 |
           part(cue.y8, cell.y) << 20 | part(cue.z8, cell.z) << 24;
}
[[nodiscard]] inline std::uint64_t tone(const Cue& cue) noexcept { return std::bit_cast<std::uint32_t>(cue.pitch); }

[[nodiscard]] inline std::optional<Cue> decode(BlockPos cell, std::uint64_t b, std::uint64_t c) noexcept {
    const auto voice = static_cast<std::uint8_t>(b);
    const auto set = static_cast<std::uint8_t>(b >> 8);
    if (voice >= sounds.size() || set >= wolf_sets.size() || b >> 28 || c >> 32) return {};
    const auto wolf = voice >= std::to_underlying(Voice::wolf) && voice <= std::to_underlying(Voice::wolf_growl);
    if (set != classic && !wolf) return {};
    const auto part = [b](unsigned shift) { return static_cast<std::int32_t>(b >> shift & 15U); };
    if (part(16) > 8 || part(20) > 8 || part(24) > 8) return {};
    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(c));
    if (!(pitch >= .75f && pitch <= 1.75f)) return {};
    return Cue{static_cast<Voice>(voice), set, cell.x * 8 + part(16), cell.y * 8 + part(20), cell.z * 8 + part(24), pitch};
}

} // namespace circuit::contracts::mob_voice
