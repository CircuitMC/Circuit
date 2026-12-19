// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/runtime/engine.hpp>
#include <array>
#include <vector>

using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("visible events and command prefixes keep love feedback in order without adding touches") {
    const TraceRecord start{{4, Phase::commands, 3, 0}, TraceKind::command_applied, {}, 17};
    const TraceRecord love{{4, Phase::commands, 3, 1}, TraceKind::animal_love_started, {-2, -60, 3}, 8};
    const TraceRecord slot{{4, Phase::commands, 3, 2}, TraceKind::player_slot_changed, {}, 1, 2, 36ULL << 48};
    const TraceRecord hidden{{4, Phase::commands, 4, 0}, TraceKind::level_random_draw, {}};
    const std::array trace{start, love, slot, hidden};
    const std::vector expected{start, love, slot};
    require(circuit::runtime::visible_events(trace) == expected, "only the random draw is private");
    const auto prefix = circuit::runtime::capture_command_prefix(4, 3, trace, {});
    require(prefix.events == expected && prefix.slots.size() == 1 && prefix.slots.front().slot == 36,
            "the event precedes the single changed slot");
    const auto alone = circuit::runtime::capture_command_prefix(4, 3, std::array{start, love}, {});
    require(alone.events == std::vector{start, love} && alone.slots.empty(), "feedback needs no slot change");
}

CIRCUIT_TEST("birth feedback shares the acting root and is visible before the new entity") {
    const TraceRecord hidden{{8, Phase::entities, 19, 0}, TraceKind::level_random_draw, {}};
    const TraceRecord birth{{8, Phase::entities, 19, 1}, TraceKind::animal_bred, {-2, -60, 3}, 19, 42, 17};
    const TraceRecord child{{8, Phase::entities, 19, 2}, TraceKind::entity_spawned, birth.pos, 42};
    const std::array trace{hidden, birth, child};
    require(circuit::runtime::visible_events(trace) == std::vector{birth, child},
            "project the parent before announcing the newborn");
}

CIRCUIT_TEST("injury is visible on the damage turn before the animal disappears") {
    const TraceRecord hit{{1, Phase::entities, 5, 0}, TraceKind::animal_void_hurt, {2, -129, 3}, 5, 0, 4};
    require(circuit::runtime::visible_events(std::array{hit}) == std::vector{hit}, "a hit needs no removal");
}

CIRCUIT_TEST("a successful dye has an actor and an immediately visible color transition") {
    static_assert(static_cast<unsigned>(TraceKind::sheep_dyed) == 62);
    static_assert(static_cast<unsigned>(TraceKind::sheep_wool_changed) == 63);
    const TraceRecord dye{{4, Phase::commands, 2, 1}, TraceKind::sheep_dyed, {0, 1, 2}, 4294967299ULL, 5, 7};
    const TraceRecord coat{{4, Phase::commands, 2, 2}, TraceKind::sheep_wool_changed, dye.pos, dye.a, 0, 15};
    require(circuit::runtime::visible_events(std::array{dye, coat}) == std::vector{dye, coat}, "both in order");
    require(describe(coat) == "t=4 commands root=2 seq=2 sheep_wool_changed pos=(0,1,2) a=4294967299 b=0 c=15",
            "white is an explicit new color and the identity retains its high bits");
}

CIRCUIT_TEST("shearing feedback precedes the wool and allows a dispenser without an actor") {
    const TraceRecord clip{{8, Phase::commands, 9, 1}, TraceKind::sheep_sheared, {8, -60, 4}, 21, 3, 5};
    const TraceRecord wool{{8, Phase::commands, 9, 2}, TraceKind::entity_spawned, {8, -59, 4}, 22};
    const std::array trace{clip, wool};
    require(circuit::runtime::visible_events(trace) == std::vector{clip, wool}, "first visible before the wool");
    const TraceRecord block{{8, Phase::block_events, 3, 1}, TraceKind::sheep_sheared, {8, -60, 4}, 21};
    require(circuit::runtime::visible_events(std::array{block}) == std::vector{block}, "no player key needed");
}

CIRCUIT_TEST("grazing feedback does not depend on a terrain change or a player") {
    const TraceRecord start{{23, Phase::entities, 7, 1}, TraceKind::sheep_grazing, {8, -60, 4}, 21};
    require(circuit::runtime::visible_events(std::array{start}) == std::vector{start}, "visible at the first turn");
}

CIRCUIT_TEST("a lethal landing remains visible before the first post-impact turn") {
    const TraceRecord hit{{21, Phase::entities, 5, 0}, TraceKind::animal_fall_hurt, {4, -56, 8}, 5, 0, 8};
    require(circuit::runtime::visible_events(std::array{hit}) == std::vector{hit}, "one visible impact");
}

CIRCUIT_TEST("animal arrow damage remains visible without a surviving shot") {
    const TraceRecord hit{{21, Phase::entities, 11, 0}, TraceKind::animal_arrow_hurt, {4, -56, 8}, 5, 0, 4};
    require(circuit::runtime::visible_events(std::array{hit}) == std::vector{hit}, "visible before the death clock");
}

CIRCUIT_TEST("a delayed burn remains visible without a shooter") {
    const TraceRecord hit{{22, Phase::entities, 11, 0}, TraceKind::animal_arrow_burn, {4, -56, 8}, 5, 0, 1};
    require(circuit::runtime::visible_events(std::array{hit}) == std::vector{hit}, "standalone burn");
}

CIRCUIT_TEST("a delayed animal impact retains its sound position before the health change") {
    const TraceRecord sound{{2, Phase::entities, 8, 0}, TraceKind::animal_arrow_sound, {4, -56, 8}, 6, 7, 8};
    const TraceRecord hurt{{2, Phase::entities, 8, 1}, TraceKind::animal_magic_hurt, {4, -56, 8}, 6, 4, 8};
    require(circuit::runtime::visible_events(std::array{sound, hurt}) == std::vector{sound, hurt},
            "two adjacent records remain visible");
}

CIRCUIT_TEST("a snowball contacts an animal without inventing an arrow wound") {
    const TraceRecord sound{{4, Phase::entities, 8, 0}, TraceKind::animal_arrow_sound, {4, -56, 8}, 6, 7, 8};
    const TraceRecord origin{{4, Phase::entities, 8, 1}, TraceKind::player_arrow_source, {4, -56, 8}, 11, 7, 9};
    const TraceRecord hit{{4, Phase::entities, 8, 2}, TraceKind::animal_snowball_hit, {4, -56, 8}, 6, 8, 8};
    const TraceRecord burst{{4, Phase::entities, 8, 3}, TraceKind::snowball_hit, {4, -56, 8}, 9, 7, 1};
    require(circuit::runtime::visible_events(std::array{sound, origin, hit, burst}) ==
            std::vector{sound, origin, hit, burst}, "separate victim and projectile identities");
}

CIRCUIT_TEST("an egg hatch and the final impact are separate visible events") {
    const TraceRecord hatch{{4, Phase::entities, 8, 0}, TraceKind::egg_hatched, {2, -60, 8}, 7, 4, 2};
    const TraceRecord burst{{4, Phase::entities, 8, 1}, TraceKind::egg_hit, {2, -60, 8}, 7, 9, 0};
    require(circuit::runtime::visible_events(std::array{hatch, burst}) == std::vector{hatch, burst},
            "do not merge either record away");
}

CIRCUIT_TEST("a bottle burst precedes orb creation and projectile removal") {
    const TraceRecord hit{{7, Phase::entities, 9, 0}, TraceKind::bottle_hit, {2, -58, 0}, 9, 7, 0};
    const TraceRecord orb{{7, Phase::entities, 9, 1}, TraceKind::entity_spawned, {1, -58, 0}, 10};
    const TraceRecord gone{{7, Phase::entities, 9, 2}, TraceKind::entity_removed, hit.pos, 9};
    require(circuit::runtime::visible_events(std::array{hit, orb, gone}) == std::vector{hit, orb, gone},
            "the original impact cell survives a shifted orb");
}

CIRCUIT_TEST("a pearl identifies the owner before player damage and retirement") {
    const TraceRecord hit{{8, Phase::entities, 4, 0}, TraceKind::pearl_hit, {1, 65, 9}, 4, 17, 24};
    const TraceRecord hurt{{8, Phase::entities, 4, 1}, TraceKind::player_hurt, {1, 65, 8}, 17, 24, 5};
    const TraceRecord gone{{8, Phase::entities, 4, 2}, TraceKind::entity_removed, hit.pos, 4};
    require(circuit::runtime::visible_events(std::array{hit, hurt, gone}) == std::vector{hit, hurt, gone},
            "retain both locations and the player identity");
}

CIRCUIT_TEST("a splash potion burst preserves its signed color bits before removal") {
    const TraceRecord hit{{7, Phase::entities, 9, 0}, TraceKind::splash_hit, {2, -58, 0}, 9, 2007, 0xff334455U};
    const TraceRecord gone{{7, Phase::entities, 9, 1}, TraceKind::entity_removed, hit.pos, 9};
    require(circuit::runtime::visible_events(std::array{hit, gone}) == std::vector{hit, gone},
            "the observer gets the original impact event and ARGB");
}

CIRCUIT_TEST("splash potion damage preserves distinct owner, source and victim before the level event") {
    const TraceRecord sound{{8, Phase::entities, 9, 0}, TraceKind::animal_arrow_sound, {1, -60, 0}, 5};
    const TraceRecord source{{8, Phase::entities, 9, 1}, TraceKind::player_splash_source, {2, -60, 0}, 4, 7, 9};
    const TraceRecord harm{{8, Phase::entities, 9, 2}, TraceKind::animal_splash_hurt, sound.pos, 5, 3, 8};
    const TraceRecord hit{{8, Phase::entities, 9, 3}, TraceKind::splash_hit, source.pos, 9, 2007, 0xff334455U};
    require(animal_arrow_event::valid_source(source.kind, 0) &&
            !animal_arrow_event::valid_source(source.kind, animal_arrow_event::wither) &&
            !animal_arrow_event::valid_source(source.kind, animal_arrow_event::instant_damage), "distinct source");
    require(circuit::runtime::visible_events(std::array{sound, source, harm, hit}) ==
            std::vector{sound, source, harm, hit}, "impact feedback in recorded order");
}
