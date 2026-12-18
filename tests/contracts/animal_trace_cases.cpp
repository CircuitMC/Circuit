// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/trace.hpp>

using namespace circuit::contracts;
using circuit::test::require;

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
