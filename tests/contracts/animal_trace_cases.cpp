// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/trace.hpp>

using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("event identifiers retain their high byte without renumbering the original records") {
    static_assert(static_cast<unsigned>(TraceKind::command_applied) == 1);
    static_assert(static_cast<unsigned>(TraceKind::dragon_phase) == 222);
    constexpr auto upper = static_cast<TraceKind>(257);
    static_assert(static_cast<unsigned>(upper) == 257);
    const TraceRecord old{{2, Phase::commands, 3, 4}, TraceKind::command_applied, {}, 7};
    auto next = old;
    next.kind = upper;
    require(next != old && first_divergence({&old, 1}, {&next, 1}) == 0, "the full event number participates in equality");
}

CIRCUIT_TEST("the love trace names the target and its level without changing the level event record") {
    static_assert(static_cast<unsigned>(TraceKind::level_event) == 27);
    static_assert(static_cast<unsigned>(TraceKind::player_hurt) == 36);
    static_assert(static_cast<unsigned>(TraceKind::animal_love_started) == 37);
    const TraceRecord love{{12, Phase::commands, 9, 1}, TraceKind::animal_love_started, {-1, 60, 3},
                           4294967297ULL, 0, 0, DimensionId::the_end};
    require(describe(love) == "t=12 commands root=9 seq=1 animal_love_started pos=(-1,60,3) in minecraft:the_end a=4294967297 b=0 c=0",
            "the entity id keeps its high bits and the dimension belongs to the target");
    const TraceRecord local{{12, Phase::block_events, 0, 0}, TraceKind::level_event, {2, 3, 5}, 1503};
    require(describe(local) == "t=12 block_events root=0 seq=0 level_event pos=(2,3,5) a=1503 b=0 c=0",
            "a level event is local by default");
    const TraceRecord global{{13, Phase::block_events, 0, 0}, TraceKind::level_event, {2, 3, 5}, 1038, 0, 1};
    require(describe(global) == "t=13 block_events root=0 seq=0 level_event pos=(2,3,5) a=1038 b=0 c=1",
            "the global flag is distinct from event data");
}

CIRCUIT_TEST("a birth names the acting parent, offspring and partner with distinct full identities") {
    static_assert(static_cast<unsigned>(TraceKind::animal_bred) == 38);
    const TraceRecord birth{{100, Phase::entities, 4294967299ULL, 1}, TraceKind::animal_bred, {-2, -60, 3},
                            4294967299ULL, 4294967301ULL, 4294967298ULL};
    require(describe(birth) == "t=100 entities root=4294967299 seq=1 animal_bred pos=(-2,-60,3) "
                               "a=4294967299 b=4294967301 c=4294967298", "birth record with three entity ids");
}

CIRCUIT_TEST("void injury records the loss of the last two points before movement") {
    static_assert(static_cast<unsigned>(TraceKind::animal_void_hurt) == 39);
    const TraceRecord hit{{21, Phase::entities, 7, 0}, TraceKind::animal_void_hurt, {2, -147, 3}, 7, 0, 2};
    require(describe(hit) == "t=21 entities root=7 seq=0 animal_void_hurt pos=(2,-147,3) a=7 b=0 c=2",
            "a fatal hit carries both values");
}

CIRCUIT_TEST("shearing feedback identifies the sheep and both halves of the optional player key") {
    static_assert(static_cast<unsigned>(TraceKind::sheep_sheared) == 41);
    const TraceRecord clip{{21, Phase::commands, 7, 1}, TraceKind::sheep_sheared, {8, -60, 4},
                           4294967297ULL, 4294967298ULL, 4294967299ULL};
    require(describe(clip) == "t=21 commands root=7 seq=1 sheep_sheared pos=(8,-60,4) "
                              "a=4294967297 b=4294967298 c=4294967299", "a complete target and key");
}

CIRCUIT_TEST("grazing identifies the sheep at the opening of the action") {
    static_assert(static_cast<unsigned>(TraceKind::sheep_grazing) == 42);
    const TraceRecord start{{23, Phase::entities, 7, 1}, TraceKind::sheep_grazing, {8, -60, 4}, 4294967297ULL};
    require(describe(start) == "t=23 entities root=7 seq=1 sheep_grazing pos=(8,-60,4) "
                               "a=4294967297 b=0 c=0", "one persistent target, no actor");
}

CIRCUIT_TEST("landing injuries identify the feet and both health values without assuming a void hit") {
    static_assert(static_cast<unsigned>(TraceKind::animal_fall_hurt) == 44);
    const TraceRecord hit{{12, Phase::entities, 7, 0}, TraceKind::animal_fall_hurt, {4, -56, 8}, 7, 8, 10};
    require(describe(hit) == "t=12 entities root=7 seq=0 animal_fall_hurt pos=(4,-56,8) a=7 b=8 c=10",
            "the identity and the actual change reach the observer");
}

CIRCUIT_TEST("blast impulses distinguish zero motion from a player outside the radius") {
    static_assert(static_cast<unsigned>(TraceKind::player_blast) == 45);
    const TraceRecord victim{{7, Phase::commands, 2, 4}, TraceKind::player_blast, {8, -60, 8}, 123, 4};
    require(describe(victim) == "t=7 commands root=2 seq=4 player_blast pos=(8,-60,8) a=123 b=4 c=0",
            "both halves identify the player beside a respawn point");
}

CIRCUIT_TEST("animal arrow injuries record the victim independently of the shooter's presence") {
    static_assert(static_cast<unsigned>(TraceKind::animal_arrow_hurt) == 48);
    const TraceRecord hit{{21, Phase::entities, 11, 0}, TraceKind::animal_arrow_hurt, {4, -56, 8}, 5, 6, 10};
    require(describe(hit) == "t=21 entities root=11 seq=0 animal_arrow_hurt pos=(4,-56,8) a=5 b=6 c=10",
            "event root and persistent victim do not alias");
}

CIRCUIT_TEST("a delayed arrow burn identifies its animal after the projectile is gone") {
    static_assert(static_cast<unsigned>(TraceKind::animal_arrow_burn) == 53);
    const TraceRecord hit{{22, Phase::entities, 11, 0}, TraceKind::animal_arrow_burn, {4, -56, 8}, 5, 6, 7};
    require(describe(hit) == "t=22 entities root=11 seq=0 animal_arrow_burn pos=(4,-56,8) a=5 b=6 c=7",
            "separate from direct impact");
}

CIRCUIT_TEST("an embedded potion arrow identifies the projectile when its color expires") {
    static_assert(static_cast<unsigned>(TraceKind::arrow_faded) == 54);
    const TraceRecord faded{{602, Phase::entities, 13, 1}, TraceKind::arrow_faded, {4, -56, 8}, 7};
    require(describe(faded) == "t=602 entities root=13 seq=1 arrow_faded pos=(4,-56,8) a=7 b=0 c=0",
            "arrow identity survives the change of carried item");
}

CIRCUIT_TEST("delayed potion damage and the animal sound position have independent records") {
    static_assert(static_cast<unsigned>(TraceKind::animal_magic_hurt) == 55);
    static_assert(static_cast<unsigned>(TraceKind::animal_arrow_sound) == 56);
    const TraceRecord hurt{{2, Phase::entities, 8, 1}, TraceKind::animal_magic_hurt, {4, -56, 8}, 6, 4, 8};
    const TraceRecord sound{{2, Phase::entities, 8, 0}, TraceKind::animal_arrow_sound, {4, -56, 8}, 6, 7, 8};
    require(describe(hurt) == "t=2 entities root=8 seq=1 animal_magic_hurt pos=(4,-56,8) a=6 b=4 c=8" &&
            describe(sound) == "t=2 entities root=8 seq=0 animal_arrow_sound pos=(4,-56,8) a=6 b=7 c=8",
            "different position precision and health fields");
}

CIRCUIT_TEST("the animal impact prefix distinguishes delayed damage sources from fire and direct arrows") {
    using namespace animal_arrow_event;
    static_assert(wither == 2048 && instant_damage == 4096);
    constexpr auto flags = (std::uint64_t{0xfffffffd} << 32) | 0x702U;
    require(valid_source(TraceKind::animal_magic_hurt, flags) &&
            valid_source(TraceKind::animal_magic_hurt, flags | wither) &&
            valid_source(TraceKind::animal_magic_hurt, flags | instant_damage) &&
            !valid_source(TraceKind::animal_magic_hurt, flags | wither | instant_damage),
            "poison, wither and instant damage are mutually exclusive");
    for (auto kind : {TraceKind::player_arrow_source, TraceKind::animal_arrow_burn})
        require(valid_source(kind, flags) && !valid_source(kind, flags | wither) &&
                !valid_source(kind, flags | instant_damage), "no potion bits on other hits");
    require(!valid_source(TraceKind::animal_arrow_hurt, flags), "a direct shot needs its shooter first");
}

CIRCUIT_TEST("endermite projectile contacts have a stable name and a full victim identity") {
    static_assert(static_cast<unsigned>(TraceKind::endermite_projectile_hurt) == 77);
    const TraceRecord hit{{23, Phase::entities, 13, 9}, TraceKind::endermite_projectile_hurt,
                          {1, -60, 4}, 4294967297ULL, 8, 8};
    require(describe(hit) == "t=23 entities root=13 seq=9 endermite_projectile_hurt pos=(1,-60,4) a=4294967297 b=8 c=8",
            "a zero-damage projectile still connects");
}
