// SPDX-License-Identifier: AGPL-3.0-only
#include "voices.hpp"
#include "cow_breeding.hpp"
#include "internal.hpp"
#include <circuit/contracts/mob_voice.hpp>
#include <circuit/contracts/wildlife.hpp>
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/rng.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::voices {
namespace {
using contracts::DimensionId;
using contracts::mob_voice::Cue;
using contracts::mob_voice::Voice;
using contracts::wildlife::as;
namespace wildlife = contracts::wildlife;

struct Body {
    float health{};
    std::uint8_t hurt{};
    bool silent{}, young{};
};

Body body(const Entity& e) {
    if (e.fish_family()) return {e.fish().health, e.fish().hurt_time, e.fish().silent, false};
    if (e.undead_family()) return {e.undead().health, e.undead().hurt_time, e.undead().silent,
                                   !e.skeleton_family() && e.zombie().baby};
    if (e.kind == EntityKind::endermite) return {e.endermite().health, e.endermite().hurt_time, false, false};
    if (e.has_ground_body()) {
        const auto& m = e.hostile_mob();
        const bool young = e.kind == EntityKind::villager ? e.resident().age < 0 :
                           e.kind == EntityKind::cat ? e.mob().cat().profile.age < 0 :
                           equipped_kind(e.kind) && young_equipped(e);
        return {m.health, m.hurt_time, m.silent, young};
    }
    if (!animal_species(e.kind)) return {};
    const auto& a = e.animal();
    return {a.injury.dead(e.kind) ? 0.f : 1.f, a.injury.hurt_time, a.pig.read().silent, a.timers.age < 0};
}

template<class T> const T& view(const Entity& e) { return as<T>(e.mob().equipped().profile); }

bool pursuing(const Entity& e) {
    return e.mob().activity.target != contracts::PlayerKey{} || e.mob().victim != entity::Uuid{};
}

// minecraft.wiki, "Fox": at night, while no player is within 16 blocks of
// its box. One in ten is a guess: the recordings have 8 screeches and 183
// other calls, without telling day from night or how far the player was.
bool screeches(RuleContext& ctx, const Entity& e, Rng& random) {
    if (ctx.dimension() != DimensionId::overworld || ctx.sky().darken < 4) return false;
    const auto around = entity_box(e).inflate(16., 16., 16.);
    for (const auto& p : ctx.presences())
        if (!p.spectator && player::body(p.position, ctx.player_pose(p.player)).intersects(around)) return false;
    return !random.bounded(10);
}

// What the creature says now, if anything.
std::optional<Cue> words(RuleContext& ctx, const Entity& e, const Body& own, Rng& random) {
    const auto wet = [&] { return water_at(ctx, entity_box(e)).inside; };
    const auto say = [](Voice v) { return Cue{.voice = v}; };
    switch (e.kind) {
    case EntityKind::allay: return say(e.mob().equipped().profile.gear[0].empty() ? Voice::allay_empty : Voice::allay_laden);
    case EntityKind::armadillo: return say(Voice::armadillo);
    case EntityKind::axolotl: return say(wet() ? Voice::axolotl_water : Voice::axolotl_air);
    case EntityKind::bat: return say(Voice::bat);
    case EntityKind::blaze: return say(Voice::blaze);
    case EntityKind::bogged: return say(Voice::bogged);
    case EntityKind::camel: return say(Voice::camel);
    case EntityKind::cat: {
        const auto& cat = e.mob().cat().profile;
        if (!cat.owner) return say(Voice::cat_stray);
        // minecraft.wiki, "Cat": purrs in love, otherwise a quarter chance.
        return say(cat.in_love ? Voice::cat_purr : random.bounded(4) ? Voice::cat : Voice::cat_purreow);
    }
    case EntityKind::chicken: return say(Voice::chicken);
    case EntityKind::cod: return say(Voice::cod);
    case EntityKind::cow: case EntityKind::mooshroom: return say(Voice::cow);
    case EntityKind::creaking: return say(Voice::creaking);
    case EntityKind::dolphin: return say(wet() ? Voice::dolphin_water : Voice::dolphin);
    case EntityKind::donkey: return say(Voice::donkey);
    case EntityKind::drowned: return say(wet() ? Voice::drowned_water : Voice::drowned);
    case EntityKind::elder_guardian: return say(wet() ? Voice::elder_guardian : Voice::elder_guardian_land);
    case EntityKind::guardian: return say(wet() ? Voice::guardian : Voice::guardian_land);
    case EntityKind::enderman: return say(e.mob().enderman.aggressive ? Voice::enderman_scream : Voice::enderman);
    case EntityKind::endermite: return say(Voice::endermite);
    case EntityKind::evoker: return say(Voice::evoker);
    case EntityKind::fox:
        if (view<wildlife::Fox>(e).sleeping) return say(Voice::fox_sleep);
        return say(screeches(ctx, e, random) ? Voice::fox_screech : Voice::fox);
    case EntityKind::frog: return say(Voice::frog);
    case EntityKind::ghast: return say(Voice::ghast);
    case EntityKind::glow_squid: return say(Voice::glow_squid);
    case EntityKind::goat: return say(view<wildlife::Goat>(e).screaming ? Voice::goat_screaming : Voice::goat);
    case EntityKind::happy_ghast: return say(Voice::happy_ghast);
    case EntityKind::hoglin: {
        // One that shakes in another dimension sounds as it does in flight.
        const auto& state = e.mob().equipped();
        const auto& nether = std::get<contracts::NetherData>(state.profile.data);
        if (state.flee || (!e.mob().no_ai && !nether.immune && ctx.dimension() != DimensionId::the_nether))
            return say(Voice::hoglin_retreat);
        return say(pursuing(e) ? Voice::hoglin_angry : Voice::hoglin);
    }
    case EntityKind::horse: return say(Voice::horse);
    case EntityKind::husk: return say(Voice::husk);
    case EntityKind::illusioner: return say(Voice::illusioner);
    case EntityKind::llama: case EntityKind::trader_llama: return say(Voice::llama);
    case EntityKind::mule: return say(Voice::mule);
    case EntityKind::ocelot: return say(Voice::ocelot);
    case EntityKind::panda: {
        const auto mood = view<wildlife::Panda>(e).personality();
        // Pandas of the other personalities never made these two sounds.
        return say(mood == 6 ? Voice::panda_aggressive : mood == 2 ? Voice::panda_worried : Voice::panda);
    }
    case EntityKind::phantom: return say(Voice::phantom);
    case EntityKind::pig: return say(Voice::pig);
    case EntityKind::piglin:
        // Its anger has a sound of its own; none followed during a fight.
        if (pursuing(e)) return {};
        return say(Voice::piglin);
    case EntityKind::piglin_brute: return say(pursuing(e) ? Voice::piglin_brute_angry : Voice::piglin_brute);
    case EntityKind::pillager: return say(Voice::pillager);
    case EntityKind::polar_bear: return say(own.young ? Voice::polar_bear_young : Voice::polar_bear);
    case EntityKind::pufferfish:
        // The registry of 1.21.8 has no such sound, and none was heard there.
        if (ctx.bundle().protocol != 769) return {};
        return say(Voice::pufferfish);
    case EntityKind::rabbit: return say(Voice::rabbit);
    case EntityKind::ravager: return say(Voice::ravager);
    case EntityKind::salmon: return say(Voice::salmon);
    case EntityKind::sheep: return say(Voice::sheep);
    case EntityKind::shulker:
        if (!std::get<contracts::ShulkerData>(e.mob().equipped().profile.data).peek) return {};
        return say(Voice::shulker);
    case EntityKind::silverfish: return say(Voice::silverfish);
    case EntityKind::skeleton: return say(Voice::skeleton);
    case EntityKind::skeleton_horse: return say(Voice::skeleton_horse);
    case EntityKind::sniffer: return say(Voice::sniffer);
    case EntityKind::snow_golem: return say(Voice::snow_golem);
    case EntityKind::spider: case EntityKind::cave_spider: return say(Voice::spider);
    case EntityKind::squid: return say(Voice::squid);
    case EntityKind::stray: return say(Voice::stray);
    case EntityKind::strider: return say(Voice::strider);
    case EntityKind::tropical_fish: return say(Voice::tropical_fish);
    case EntityKind::turtle:
        // Adults that stood on the ground breathed, hanging ones did not.
        if (own.young || !e.on_ground || wet()) return {};
        return say(Voice::turtle);
    case EntityKind::vex: return say(Voice::vex);
    case EntityKind::villager: return say(Voice::villager);
    case EntityKind::vindicator: return say(Voice::vindicator);
    case EntityKind::wandering_trader: return say(Voice::wandering_trader);
    case EntityKind::warden: {
        const auto& state = e.mob().warden.read();
        if (state.buried()) return {};
        return say(state.visible_anger >= 80 ? Voice::warden_angry :
                   state.visible_anger >= 40 ? Voice::warden_agitated : Voice::warden);
    }
    case EntityKind::witch: return say(Voice::witch);
    case EntityKind::wither: return say(Voice::wither);
    case EntityKind::wither_skeleton: return say(Voice::wither_skeleton);
    case EntityKind::wolf: {
        const auto& wolf = view<wildlife::Wolf>(e);
        auto cue = say(Voice::wolf);
        cue.set = wolf.voice;
        // 176 of 479 calls that were no growl were a pant or a whine. Tame
        // wolves whined with 8 points of health and panted with 40. The limit
        // between them is that of the sound table of minecraft.wiki, "Wolf";
        // the text of the same page says below 20 points.
        if (wolf.anger || pursuing(e)) cue.voice = Voice::wolf_growl;
        else if (!random.bounded(3))
            cue.voice = wolf.owner != contracts::PlayerKey{} && own.health <= 9.f ? Voice::wolf_whine : Voice::wolf_pant;
        return cue;
    }
    case EntityKind::zoglin: return say(pursuing(e) ? Voice::zoglin_angry : Voice::zoglin);
    case EntityKind::zombie: return say(Voice::zombie);
    case EntityKind::zombie_horse: return say(Voice::zombie_horse);
    case EntityKind::zombie_villager: return say(Voice::zombie_villager);
    case EntityKind::zombified_piglin:
        return say(e.piglin().anger_time ? Voice::zombified_piglin_angry : Voice::zombified_piglin);
    default: return {};
    }
}

} // namespace

unsigned pause(EntityKind kind) noexcept {
    using enum EntityKind;
    switch (kind) {
    case allay: case bat: case blaze: case bogged: case cave_spider: case creaking: case drowned: case enderman:
    case endermite: case evoker: case ghast: case husk: case illusioner: case phantom: case piglin: case piglin_brute:
    case pillager: case ravager: case shulker: case silverfish: case skeleton: case spider: case stray: case vex:
    case villager: case vindicator: case wandering_trader: case warden: case witch: case wither: case wither_skeleton:
    case zoglin: case zombie: case zombie_villager: case zombified_piglin: return 80;
    case armadillo: case axolotl: case cat: case chicken: case cod: case cow: case dolphin: case fox: case frog:
    case glow_squid: case goat: case happy_ghast: case hoglin: case mooshroom: case panda: case pig: case polar_bear:
    case pufferfish: case rabbit: case salmon: case sheep: case sniffer: case snow_golem: case squid: case strider:
    case tropical_fish: case turtle: case wolf: return 120;
    case guardian: case elder_guardian: return 160;
    case camel: case donkey: case horse: case llama: case mule: case skeleton_horse: case trader_llama:
    case zombie_horse: return 400;
    // Ten on each server made one sound each. The earliest then said nothing
    // for the 586 ticks left, so the pause is at least that long.
    case ocelot: return 586;
    // Parrots answer for themselves (flock.cpp). Creepers, slimes, magma
    // cubes, bees, golems of iron, giants, breezes and tadpoles are silent.
    default: return 0;
    }
}

void speak(RuleContext& ctx, EntityId id) {
    const auto* e = ctx.peek_entity(id);
    if (!e || e->returns) return;
    const auto rest = pause(e->kind);
    if (!rest) return;
    const auto own = body(*e);
    if (!(own.health > 0.f)) return;
    const auto now = ctx.now();
    auto from = e->voice;
    if (!from) from = now;
    else if (e->last_tick && e->last_tick + 1 < now) from += now - e->last_tick - 1; // It stood still meanwhile.
    if (own.hurt >= 9) from = now + rest + 1;
    else if (from < now) {
        const auto who = e->uuid == entity::Uuid{} ? entity::Uuid{0, id.value} : e->uuid;
        auto random = Rng::derive({who.high, who.low, now, 0x766f696365ULL});
        if (random.bounded(1000) < now - from) {
            from = now + rest + 1;
            if (auto cue = own.silent ? std::nullopt : words(ctx, *e, own, random)) {
                const auto share = [&] { return static_cast<float>(random.next() >> 40) * 0x1p-24f; };
                const auto first = share();
                cue->pitch = (first - share()) * .2f + (own.young ? 1.5f : 1.f);
                const auto eighths = [](double d) { return static_cast<std::int32_t>(8 * d); };
                cue->x8 = eighths(e->position.x);
                cue->y8 = eighths(e->position.y);
                cue->z8 = eighths(e->position.z);
                const auto cell = contracts::block_of(e->position);
                ctx.record(TraceKind::mob_voice, cell, id.value, place(*cue, cell), tone(*cue));
            }
        }
    }
    if (from != e->voice) ctx.entity(id)->voice = from;
}

} // namespace circuit::gameplay::detail::voices
