// SPDX-License-Identifier: AGPL-3.0-only
// The sounds creatures make without a cause. The kinds, names, volumes,
// categories and pauses are those of ten still creatures of each kind over
// 600 ticks on both official servers.
#include "species_scene.hpp"
#include <circuit/contracts/mob_voice.hpp>
#include <circuit/gameplay/entity_clock.hpp>
#include <map>

namespace {
using namespace circuit::test;
using namespace circuit::test::species;
namespace mob_voice = circuit::contracts::mob_voice;
using enum EntityKind;

struct Heard {
    std::uint64_t tick{};
    mob_voice::Cue cue;
};
using Hearing = std::map<std::uint64_t, std::vector<Heard>>;

Hearing listen(Scene& scene, int ticks) {
    Hearing result;
    for (int i = 0; i < ticks; ++i) {
        const auto state = scene.step();
        for (const auto& e : of_kind(scene.strict->events(), TraceKind::mob_voice)) {
            const auto cue = mob_voice::decode(e.pos, e.b, e.c);
            require(cue.has_value(), "a voice that can be read");
            result[e.a].push_back({state.time, *cue});
        }
    }
    return result;
}

struct Kind {
    EntityKind kind;
    std::string_view sound; // empty: silent
    float volume{1};
    bool hostile{};
    std::uint64_t pause{120};
};

// In the air, without AI, an item or an owner.
constexpr std::array kinds{
    Kind{allay, "allay.ambient_without_item", .4f, false, 80}, Kind{armadillo, "armadillo.ambient"},
    Kind{axolotl, "axolotl.idle_air"}, Kind{bat, "bat.ambient", .1f, false, 80}, Kind{blaze, "blaze.ambient", 1, true, 80},
    Kind{bogged, "bogged.ambient", 1, true, 80}, Kind{camel, "camel.ambient", .8f, false, 400},
    Kind{cat, "cat.stray_ambient"}, Kind{cave_spider, "spider.ambient", 1, true, 80}, Kind{chicken, "chicken.ambient"},
    Kind{cod, "cod.ambient"}, Kind{cow, "cow.ambient", .4f}, Kind{creaking, "creaking.ambient", 1, true, 80},
    Kind{dolphin, "dolphin.ambient"}, Kind{donkey, "donkey.ambient", .8f, false, 400},
    Kind{drowned, "drowned.ambient", 1, true, 80}, Kind{elder_guardian, "elder_guardian.ambient_land", 1, true, 160},
    Kind{enderman, "enderman.ambient", 1, true, 80}, Kind{endermite, "endermite.ambient", 1, true, 80},
    Kind{evoker, "evoker.ambient", 1, true, 80}, Kind{fox, "fox.ambient"}, Kind{frog, "frog.ambient"},
    Kind{ghast, "ghast.ambient", 5, true, 80}, Kind{glow_squid, "glow_squid.ambient", .4f}, Kind{goat, "goat.ambient"},
    Kind{guardian, "guardian.ambient_land", 1, true, 160}, Kind{happy_ghast, "happy_ghast.ambient"},
    Kind{hoglin, "hoglin.ambient", 1, true}, Kind{horse, "horse.ambient", .8f, false, 400},
    Kind{husk, "husk.ambient", 1, true, 80}, Kind{illusioner, "illusioner.ambient", 1, true, 80},
    Kind{llama, "llama.ambient", .8f, false, 400}, Kind{mooshroom, "cow.ambient", .4f},
    Kind{mule, "mule.ambient", .8f, false, 400}, Kind{ocelot, "ocelot.ambient", 1, false, 586}, Kind{panda, "panda.ambient"},
    Kind{phantom, "phantom.ambient", 1, true, 80}, Kind{pig, "pig.ambient"}, Kind{piglin, "piglin.ambient", 1, true, 80},
    Kind{piglin_brute, "piglin_brute.ambient", 1, true, 80}, Kind{pillager, "pillager.ambient", 1, true, 80},
    Kind{polar_bear, "polar_bear.ambient"}, Kind{pufferfish, "puffer_fish.ambient"}, Kind{rabbit, "rabbit.ambient"},
    Kind{ravager, "ravager.ambient", 1, true, 80}, Kind{salmon, "salmon.ambient"}, Kind{sheep, "sheep.ambient"},
    Kind{silverfish, "silverfish.ambient", 1, true, 80}, Kind{skeleton, "skeleton.ambient", 1, true, 80},
    Kind{skeleton_horse, "skeleton_horse.ambient", .8f, false, 400}, Kind{sniffer, "sniffer.idle"},
    Kind{snow_golem, "snow_golem.ambient"}, Kind{spider, "spider.ambient", 1, true, 80}, Kind{squid, "squid.ambient", .4f},
    Kind{stray, "stray.ambient", 1, true, 80}, Kind{strider, "strider.ambient"},
    Kind{trader_llama, "llama.ambient", .8f, false, 400}, Kind{tropical_fish, "tropical_fish.ambient"},
    Kind{vex, "vex.ambient", 1, true, 80}, Kind{villager, "villager.ambient", 1, false, 80},
    Kind{vindicator, "vindicator.ambient", 1, true, 80}, Kind{wandering_trader, "wandering_trader.ambient", 1, false, 80},
    Kind{warden, "warden.ambient", 4, true, 80}, Kind{witch, "witch.ambient", 1, true, 80},
    Kind{wither, "wither.ambient", 1, true, 80}, Kind{wither_skeleton, "wither_skeleton.ambient", 1, true, 80},
    Kind{wolf, "wolf.ambient", .4f}, Kind{zoglin, "zoglin.ambient", 1, true, 80}, Kind{zombie, "zombie.ambient", 1, true, 80},
    Kind{zombie_horse, "zombie_horse.ambient", .8f, false, 400}, Kind{zombie_villager, "zombie_villager.ambient", 1, true, 80},
    Kind{zombified_piglin, "zombified_piglin.ambient", 1, true, 80},
    // Without a sound for 600 ticks.
    Kind{creeper, ""}, Kind{slime, ""}, Kind{magma_cube, ""}, Kind{bee, ""}, Kind{iron_golem, ""}, Kind{giant, ""},
    Kind{shulker, ""}, Kind{breeze, ""}, Kind{turtle, ""}, Kind{tadpole, ""}, Kind{armor_stand, ""}};

CIRCUIT_TEST("each kind makes its own sound with the recorded pause, volume and category, or none") {
    for (const auto game : games) {
        Scene scene(game, 3);
        auto state = scene.step();
        std::map<std::uint64_t, const Kind*> who;
        for (std::size_t n = 0; n < kinds.size(); ++n) {
            if (kinds[n].kind == happy_ghast && scene.bundle.protocol == 769) continue;
            auto& e = put(state, kinds[n].kind, {30.5 + static_cast<double>(n % 10) * 5., 70. + static_cast<double>(n / 10) * 6., 8.5},
                          4411, true);
            e.air = 20000; // Fish would suffocate otherwise.
            who[e.id.value] = &kinds[n];
        }
        scene.open(state);
        const auto heard = listen(scene, 600);
        for (const auto& [id, kind] : who) {
            const auto found = heard.find(id);
            // The sound of a pufferfish is gone from the newer version.
            const bool silent = kind->sound.empty() || (kind->kind == pufferfish && scene.bundle.protocol == 772);
            const auto name = entity_descriptor(kind->kind)->wire_type;
            require(silent == (found == heard.end()), std::format("{} {}", name, silent ? "is silent" : "is heard"));
            if (silent) continue;
            for (std::size_t i = 0; i < found->second.size(); ++i) {
                const auto& [tick, cue] = found->second[i];
                const auto& sound = mob_voice::sounds[std::to_underlying(cue.voice)];
                // A wolf without an owner also pants, a fox at night also screeches.
                require(sound.name == kind->sound || (kind->kind == wolf && sound.name == "wolf.pant") ||
                        (kind->kind == fox && sound.name == "fox.screech"),
                        std::format("{} says {}", name, sound.name));
                require(sound.volume == (sound.name == "fox.screech" ? 2.f : kind->volume) && sound.hostile == kind->hostile && cue.pitch >= .8f && cue.pitch <= 1.2f,
                        std::format("volume, category and pitch of {}", name));
                if (i) require(tick - found->second[i - 1].tick >= kind->pause + 2,
                               std::format("{} is quiet for {} ticks", name, kind->pause));
            }
        }
    }
}

CIRCUIT_TEST("the gaps between two sounds spread like the recorded ones, and the first comes without a pause") {
    // Quarters of 3244 gaps on both official servers: 25, 37 and 53 ticks
    // after the pause, 39.6 on average; 780 first sounds came after 40.7.
    Scene scene(games[1], 3);
    auto state = scene.step();
    constexpr int herd = 200;
    for (int i = 0; i < herd; ++i) put(state, zombie, {30.5 + i % 40, 70. + 4. * (i / 40), 8.5}, 4411 + i, true);
    scene.open(state);
    const auto heard = listen(scene, 500);
    require(heard.size() == herd, "every one is heard");
    double first{}, gaps{};
    int count{};
    std::uint64_t longest{};
    for (const auto& [id, list] : heard) {
        first += static_cast<double>(list.front().tick - state.time);
        for (std::size_t i = 1; i < list.size(); ++i) {
            const auto gap = list[i].tick - list[i - 1].tick;
            gaps += static_cast<double>(gap) - 80.;
            longest = std::max(longest, gap);
            ++count;
        }
    }
    require(std::abs(first / herd - 40.7) < 5., std::format("first sound after {} ticks", first / herd));
    require(count > 500 && std::abs(gaps / count - 39.6) < 4., std::format("{} gaps of 80 + {} ticks", count, gaps / count));
    require(longest < 80 + 200, "the chance keeps growing");
}

CIRCUIT_TEST("a sound draws nothing from the creature, stops for a hit and survives a save") {
    for (const auto game : games) {
        Scene scene(game);
        auto state = scene.step();
        const auto calm = put(state, zombie, feet, 4411, true).id;
        auto& mute = put(state, zombie, {feet.x + 4., feet.y, feet.z}, 4412, true);
        mute.zombie().silent = true;
        const auto quiet = mute.id;
        const auto stream = entity_in(state, calm)->own_random;
        scene.open(state);
        const auto heard = listen(scene, 300);
        require(heard.contains(calm.value) && !heard.contains(quiet.value), "Silent mutes a creature");
        state = scene.step();
        require(entity_in(state, calm)->own_random == stream, "the private stream is untouched");
        require(entity_in(state, quiet)->voice != 0, "a mute creature keeps the same clock");
        scene.save(state);
        auto& struck = *std::ranges::find(state.level(level).entities, calm, &Entity::id);
        struck.zombie().hurt_time = 10;
        struck.zombie().activity.last_hit = 1.f;
        struck.voice = 1;
        scene.open(state);
        const auto after = scene.step();
        require(entity_in(after, calm)->voice == entity_in(after, calm)->last_tick + 81 && of_kind(scene.strict->events(), TraceKind::mob_voice).empty(),
                "a hit starts the pause");
        auto back = *entity_in(after, calm);
        restart_entity_clock(back, scene.bundle);
        require(!back.voice, "a creature that loads again starts anew");
    }
}

struct Mood {
    std::string_view name;
    EntityKind kind;
    void (*dress)(Entity&, const VersionBundle&);
    std::vector<std::string_view> sounds;
    bool wet{}, young{};
};

template<class T> T& wild(Entity& e) { return wildlife::as<T>(e.mob().edit_equipped().profile); }

CIRCUIT_TEST("water, an owner, love, anger and age choose another sound") {
    const auto plain = [](Entity&, const VersionBundle&) {};
    const std::vector moods{
        Mood{"drowned in water", drowned, plain, {"drowned.ambient_water"}, true},
        Mood{"axolotl in water", axolotl, plain, {"axolotl.idle_water"}, true},
        Mood{"dolphin in water", dolphin, plain, {"dolphin.ambient_water"}, true},
        Mood{"guardian in water", guardian, plain, {"guardian.ambient"}, true},
        Mood{"laden allay", allay, [](Entity& e, const VersionBundle&) {
            e.mob().edit_equipped().profile.gear[0] = {items::stone, 1}; }, {"allay.ambient_with_item"}},
        Mood{"tame cat", cat, [](Entity& e, const VersionBundle&) { e.mob().edit_cat().profile.owner = visitor; },
             {"cat.ambient", "cat.purreow"}},
        Mood{"cat in love", cat, [](Entity& e, const VersionBundle&) {
            e.mob().edit_cat().profile.owner = visitor;
            e.mob().edit_cat().profile.in_love = 600; }, {"cat.purr"}},
        Mood{"screaming goat", goat, [](Entity& e, const VersionBundle&) { wild<wildlife::Goat>(e).screaming = true; },
             {"goat.screaming.ambient"}},
        Mood{"aggressive panda", panda, [](Entity& e, const VersionBundle&) {
            wild<wildlife::Panda>(e).main = wild<wildlife::Panda>(e).hidden = 6; }, {"panda.aggressive_ambient"}},
        Mood{"worried panda", panda, [](Entity& e, const VersionBundle&) {
            wild<wildlife::Panda>(e).main = wild<wildlife::Panda>(e).hidden = 2; }, {"panda.worried_ambient"}},
        Mood{"sleeping fox", fox, [](Entity& e, const VersionBundle&) { wild<wildlife::Fox>(e).sleeping = true; }, {"fox.sleep"}},
        Mood{"young polar bear", polar_bear, [](Entity& e, const VersionBundle&) {
            e.mob().edit_equipped().profile.age = -24000; }, {"polar_bear.ambient_baby"}, false, true},
        Mood{"young zombie", zombie, [](Entity& e, const VersionBundle&) { e.zombie().baby = true; }, {"zombie.ambient"}, false, true},
        Mood{"calf", cow, [](Entity& e, const VersionBundle&) { e.animal().timers.age = -24000; }, {"cow.ambient"}, false, true},
        Mood{"weak tame wolf", wolf, [](Entity& e, const VersionBundle&) { wild<wildlife::Wolf>(e).owner = visitor; },
             {"wolf.ambient", "wolf.whine"}},
        Mood{"angry zombified piglin", zombified_piglin, [](Entity& e, const VersionBundle&) {
            e.piglin() = {.angry_at = visitor, .anger_time = 6000}; }, {"zombified_piglin.angry"}},
    };
    for (const auto game : games) {
        Scene scene(game, 3);
        std::vector<CommandBody> pools;
        constexpr int each = 6; // enough for a sound that comes one time in four
        for (std::size_t n = 0; n < moods.size(); ++n) for (int i = 0; i < each; ++i)
            if (moods[n].wet) pools.push_back(place({30 + 5 * i, 70 + 6 * static_cast<int>(n), 8}, blocks::water_source()));
        auto state = scene.step(pools);
        std::map<std::uint64_t, const Mood*> who;
        for (std::size_t n = 0; n < moods.size(); ++n) for (int i = 0; i < each; ++i) {
            auto& e = put(state, moods[n].kind, {30.5 + 5. * i, 70. + 6. * static_cast<double>(n), 8.5}, 4411 + i, true);
            e.air = 20000;
            moods[n].dress(e, scene.bundle);
            who[e.id.value] = &moods[n];
        }
        scene.open(state);
        const auto heard = listen(scene, 420);
        std::map<const Mood*, std::vector<std::string_view>> said;
        for (const auto& [id, list] : heard) for (const auto& [tick, cue] : list) {
            const auto& mood = *who.at(id);
            const auto name = mob_voice::sounds[std::to_underlying(cue.voice)].name;
            said[&mood].push_back(name);
            require(std::ranges::contains(mood.sounds, name), std::format("a {} says {}", mood.name, name));
            require(mood.young ? cue.pitch >= 1.3f && cue.pitch <= 1.7f : cue.pitch >= .8f && cue.pitch <= 1.2f,
                    std::format("pitch {} of a {}", cue.pitch, mood.name));
        }
        for (const auto& mood : moods) for (const auto name : mood.sounds)
            require(std::ranges::contains(said[&mood], name), std::format("a {} never said {}", mood.name, name));
    }
}

CIRCUIT_TEST("the record of a voice keeps its place on both sides of zero and refuses other values") {
    for (const Vec3 at : {Vec3{.3, 64.9, 12.99}, Vec3{-.05, -3.2, -7.95}, Vec3{-30000.5, 319.99, 30000.}}) {
        const auto eighths = [](double d) { return static_cast<std::int32_t>(8 * d); };
        const mob_voice::Cue cue{mob_voice::Voice::wolf_growl, 5, eighths(at.x), eighths(at.y), eighths(at.z), 1.61f};
        const auto cell = block_of(at);
        require(mob_voice::decode(cell, place(cue, cell), tone(cue)) == cue, "the same place, set and pitch");
        require(cue.sound() == "minecraft:entity.wolf_puglin.growl", "a set of wolf sounds");
    }
    const mob_voice::Cue cow{.voice = mob_voice::Voice::cow};
    const auto b = place(cow, {}), c = tone(cow);
    require(mob_voice::decode({}, b, c) == cow && cow.sound() == "minecraft:entity.cow.ambient", "a plain cue");
    require(!mob_voice::decode({}, b | 255, c) && !mob_voice::decode({}, (b & ~0xff00ULL) | 0x100, c) &&
            !mob_voice::decode({}, b | 0xf0000, c) && !mob_voice::decode({}, b | 1ULL << 28, c) &&
            !mob_voice::decode({}, b, c | 1ULL << 32) && !mob_voice::decode({}, b, 0), "nothing else is a voice");
}

} // namespace
