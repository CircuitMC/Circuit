// SPDX-License-Identifier: AGPL-3.0-only
// Whom a creature takes for its target, from how far, and how often it hits:
// recorded on both official servers with rings of one kind around a player.
#include "species_scene.hpp"
#include "../storage/memory_fs.hpp"
#include <circuit/storage/world_directory.hpp>
#include <span>

namespace {
using namespace circuit::test;
using namespace circuit::test::species;
using enum EntityKind;

struct Reach {
    EntityKind kind;
    double noticed, missed; // blocks: seen to acquire from here, and never from there
};

struct Guise {
    std::string_view name;
    bool sneaking{}, unseen{};
    std::vector<std::pair<std::uint8_t, std::uint16_t>> worn{};
    std::vector<Reach> rows{};
};

CIRCUIT_TEST("a player who sneaks, is invisible or wears a head is noticed from the recorded distances") {
    const std::array guises{
        Guise{"plain", false, false, {}, {{zombie, 34.5, 35.5}, {skeleton, 15.4, 16.5}, {creeper, 15.4, 16.5},
              {piglin, 15.4, 16.5}, {piglin_brute, 11.2, 13.}, {ravager, 31.8, 33.}, {endermite, 15.4, 16.5}}},
        Guise{"sneaking", true, false, {}, {{zombie, 26.7, 29.}, {skeleton, 12.5, 13.}, {spider, 12.5, 13.},
              {creeper, 12.5, 13.}, {piglin, 12.5, 13.}, {piglin_brute, 9.3, 10.}, {ravager, 24.9, 27.}}},
        Guise{"unseen and bare", false, true, {}, {{zombie, 1.6, 2.5}}},
        Guise{"unseen with one piece", false, true, {{8, items::iron_boots}}, {{zombie, 5.6, 8.}, {skeleton, 2.7, 3.}}},
        Guise{"unseen with two pieces", false, true, {{7, items::iron_leggings}, {8, items::iron_boots}},
              {{zombie, 11.6, 17.}, {skeleton, 5.5, 8.}}},
        Guise{"unseen with four pieces", false, true, {{5, items::iron_helmet}, {6, items::iron_chestplate},
              {7, items::iron_leggings}, {8, items::iron_boots}}, {{zombie, 24., 28.}, {skeleton, 10., 12.}}},
        Guise{"zombie head", false, false, {{5, items::zombie_head}}, {{zombie, 17.1, 18.5}, {husk, 34.5, 35.5}, {skeleton, 15.4, 16.5}}},
        Guise{"skeleton skull", false, false, {{5, items::skeleton_skull}}, {{skeleton, 7.4, 9.}, {stray, 15.4, 16.5}}},
        Guise{"creeper head", false, false, {{5, items::creeper_head}}, {{creeper, 7.4, 8.5}, {zombie, 34.5, 35.5}}},
        Guise{"piglin head", false, false, {{5, items::piglin_head}}, {{piglin, 7.5, 12.}, {piglin_brute, 5.4, 7.}}}};
    // A look for a target succeeds one time in ten. Sixty of a kind with
    // streams of their own all look once from the same place.
    constexpr int looks = 60;
    for (const auto game : games) for (const auto& guise : guises) {
        Scene scene(game, 4);
        auto state = scene.with_player();
        auto& inventory = state.players.front();
        for (const auto& [slot, piece] : guise.worn) inventory.slots[slot] = {piece, 1};
        if (guise.unseen) inventory.avatar->living.effects = {{effects::id("invisibility").value(), {{0, 1200}}}};
        std::vector<EntityId> ids;
        for (std::size_t n = 0; n < guise.rows.size(); ++n) for (const auto distance : {guise.rows[n].noticed, guise.rows[n].missed})
            for (int i = 0; i < looks; ++i) {
                const double side = n % 2 ? -1. : 1., tilt = static_cast<double>(n) * .1;
                const Vec3 at{feet.x + side * distance * std::cos(tilt), feet.y, feet.z + distance * std::sin(tilt)};
                ids.push_back(put(state, guise.rows[n].kind, at, 4411 + i).id);
            }
        scene.open(state);
        const auto after = guise.sneaking ? scene.step({PlayerSneak{visitor}}) : scene.step();
        auto id = ids.begin();
        for (const auto& row : guise.rows) for (const bool near : {true, false}) {
            int found{};
            for (int i = 0; i < looks; ++i, ++id) {
                auto body = *entity_in(after, *id);
                found += activity(body).target == visitor;
            }
            require(near ? found > 0 : !found, std::format("{} {}: {} of {} noticed the player at {}", guise.name,
                    entity_descriptor(row.kind)->wire_type, found, looks, near ? row.noticed : row.missed));
        }
    }
}

CIRCUIT_TEST("a creature keeps the player it has while that player starts to sneak") {
    for (const auto game : games) {
        Scene scene(game, 4);
        auto state = scene.with_player();
        const auto id = put(state, zombie, {feet.x + 32., feet.y, feet.z}).id;
        state.level(level).entities.back().zombie().activity.target = visitor;
        scene.open(state);
        const auto after = scene.step({PlayerSneak{visitor}});
        require(entity_in(after, id)->zombie().activity.target == visitor, "the shorter range is for a search only");
    }
}

struct Pace {
    EntityKind kind;
    bool young;
    std::uint8_t ticks;
};
constexpr std::array paces{Pace{zombie, false, 20}, Pace{spider, false, 20}, Pace{vindicator, false, 20},
                           Pace{hoglin, false, 41}, Pace{hoglin, true, 16}, Pace{zoglin, false, 41},
                           Pace{piglin, false, 21}, Pace{piglin_brute, false, 21}, Pace{ravager, false, 29}};

void grow_young(Entity& e) {
    e.mob().edit_equipped().profile.age = -24000;
}

CIRCUIT_TEST("two hits on a player who stands still are as far apart as on both official servers") {
    for (const auto game : games) for (const auto& pace : paces) {
        Scene scene(game);
        auto state = scene.with_player();
        auto& body = put(state, pace.kind, {feet.x, feet.y, feet.z + 1.});
        if (pace.young) grow_young(body);
        activity(body).target = visitor;
        const auto id = body.id;
        const auto home = body.position;
        std::vector<int> hits;
        for (int tick = 0; tick <= pace.ticks; ++tick) {
            // Put both back, so that only the clock decides.
            auto& life = state.players.front().avatar->living;
            life.health = 20.f;
            life.hurt_cooldown = 0;
            life.last_hurt = 0.f;
            auto& actor = *std::ranges::find(state.level(level).entities, id, &Entity::id);
            actor.position = home;
            actor.velocity = {};
            scene.open(state);
            state = scene.step({PlayerPresence{visitor, feet}});
            auto now = *entity_in(state, id);
            if (activity(now).attack_delay == pace.ticks) hits.push_back(tick);
        }
        require(hits == std::vector{0, static_cast<int>(pace.ticks)},
                std::format("{} hits every {} ticks", entity_descriptor(pace.kind)->wire_type, pace.ticks));
        scene.save(state);
    }
}

CIRCUIT_TEST("a boar strikes another creature at its own slow pace") {
    for (const auto game : games) {
        Scene scene(game);
        auto state = scene.step();
        auto& prey = put(state, zombie, {feet.x, feet.y, feet.z + 1.});
        prey.zombie().no_ai = true;
        const auto target = prey.uuid;
        auto& boar = put(state, zoglin, feet);
        boar.mob().victim = target;
        const auto id = boar.id;
        scene.open(state);
        state = scene.step();
        require(entity_in(state, id)->mob().activity.attack_delay == 41, "the same clock for a player and a creature");
        scene.save(state);
    }
}

CIRCUIT_TEST("a delay beyond the pace of a kind cannot be saved") {
    for (const auto& pace : paces) {
        auto body = Entity{pace.kind};
        body.assign_spawn_id({3});
        body.uuid = {21, 3};
        const auto longest = pace.kind == hoglin ? std::uint8_t{41} : pace.ticks;
        activity(body).attack_delay = longest;
        require(!entity_payload_fault(body), "the longest delay of a kind is valid");
        activity(body).attack_delay = static_cast<std::uint8_t>(longest + 1);
        require(entity_payload_fault(body).has_value(), "a longer one is refused");
    }
}

std::string name(EntityKind kind) { return std::string(entity_descriptor(kind)->wire_type); }
Entity& body(WorldDump& state, EntityId id) { return *std::ranges::find(state.level(level).entities, id, &Entity::id); }
BoundActor bound(const Entity& e) { return {e.id, e.uuid.high, e.uuid.low, level}; }
CommandBody order(WorldOperation what) {
    StoredPlacement action{{1, 64, 1}, {1, 64, 1}, 0, false, {}, {}};
    action.return_only = true;
    action.operation = std::move(what);
    return action;
}
// One point of damage in the name of another creature.
CommandBody blame(const Entity& victim, const Entity& culprit) {
    return order(DamageAction{bound(victim), 1.f, "minecraft:mob_attack", {}, bound(culprit), bound(culprit)});
}
void hold(Entity& e, std::uint16_t item) {
    auto gear = e.undead().loadout.get();
    gear.equipment[0] = {item, 1};
    require(e.undead().loadout.set(std::move(gear)), "a weapon in the main hand");
}
bool struck(const Scene& scene, EntityId by, EntityId whom) {
    return std::ranges::any_of(of_kind(scene.strict->events(), TraceKind::mob_melee_source),
                               [&](const TraceRecord& e) { return e.a == by.value && e.b == whom.value; });
}
// A quiet neighbor within reach. A turtle has to touch the ground.
Entity& neighbor(WorldDump& state, EntityKind kind, bool young = false, Vec3 at = {feet.x + 1.2, feet.y, feet.z}) {
    auto& e = put(state, kind, at, 97, true);
    e.air = 20000;
    if (young) {
        if (kind == villager) e.edit_resident().age = -24000;
        else e.mob().edit_equipped().profile.age = -24000;
    }
    if (kind == turtle) {
        e.mob().no_gravity = false;
        e.on_ground = true;
    }
    return e;
}
CommandBody ground() { return place({57, 63, 8}, blocks::stone()); }

struct Pair {
    EntityKind hunter, other;
    bool young{};
};

CIRCUIT_TEST("each undead attacks the creatures it attacked on both official servers and leaves the others") {
    constexpr std::array dead{zombie, husk, drowned, zombie_villager};
    std::vector<Pair> yes, no;
    for (const auto kind : dead) {
        for (const auto other : {villager, wandering_trader, iron_golem}) yes.push_back({kind, other});
        yes.push_back({kind, villager, true});
        yes.push_back({kind, turtle, true});
        for (const auto other : {cow, wolf, creeper, piglin, turtle}) no.push_back({kind, other});
    }
    yes.push_back({drowned, axolotl});
    no.push_back({zombie, axolotl});
    for (const auto kind : {skeleton, stray, bogged, wither_skeleton}) {
        yes.push_back({kind, iron_golem});
        for (const auto other : {villager, cow, wolf, zombie}) no.push_back({kind, other});
    }
    yes.push_back({wither_skeleton, piglin});
    yes.push_back({wither_skeleton, turtle, true});
    no.push_back({skeleton, piglin});
    for (const auto kind : {zombified_piglin, endermite})
        for (const auto other : {villager, iron_golem, cow}) no.push_back({kind, other});
    for (const auto game : games) for (const bool wanted : {true, false}) for (const auto& pair : wanted ? yes : no) {
        Scene scene(game);
        auto state = scene.step({ground()});
        const auto hunter = put(state, pair.hunter, feet).id;
        const auto prey = neighbor(state, pair.other, pair.young).id;
        scene.open(state);
        bool hit{};
        for (int i = 0; i < (wanted ? 12 : 60) && !hit; ++i) {
            state = scene.step();
            hit = struck(scene, hunter, prey);
            if (hit) require(activity(body(state, hunter)).victim == body(state, prey).uuid &&
                             activity(body(state, hunter)).attack_delay == 20, "it remembers whom it hit");
        }
        require(hit == wanted, std::format("{} {} a {}{}", name(pair.hunter), wanted ? "attacks" : "leaves",
                                           pair.young ? "young " : "", name(pair.other)));
        if (hit) scene.save(state);
    }
}

CIRCUIT_TEST("an archer and a drowned with a trident attack a creature from a distance") {
    for (const auto game : games) for (const auto kind : {skeleton, stray, bogged, drowned}) {
        Scene scene(game);
        // Strays and bogged shoot the arrows of the data pack.
        auto data = std::make_shared<GameData>();
        data->stray_arrow = data->bogged_arrow = {items::arrow, 1, 0,
            ComponentPatch::make(scene.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {})};
        scene.options.data = data;
        auto state = scene.step();
        auto& archer = put(state, kind, {feet.x - 4., feet.y, feet.z});
        hold(archer, kind == drowned ? items::trident : items::bow);
        const auto hunter = archer.id;
        const auto prey = neighbor(state, iron_golem, false, {feet.x + 4., feet.y, feet.z}).id;
        scene.open(state);
        // The draw takes 20 ticks, a trident 40, after at most five to look.
        int first{};
        for (int i = 1; i <= 46 && !first; ++i) {
            state = scene.step();
            for (const auto& e : state.level(level).entities)
                if ((e.kind == arrow && e.arrow().shot && e.arrow().shot->mob_owner() == body(state, hunter).uuid) ||
                    (e.kind == trident && e.trident().mob_owner == body(state, hunter).uuid)) first = i;
        }
        require(kind == drowned ? first >= 40 : first >= 20 && first <= 27,
                std::format("the first shot of a {} after {} ticks", name(kind), first));
        require(activity(body(state, hunter)).victim == body(state, prey).uuid, "the golem stays the target");
        scene.save(state);
    }
}

CIRCUIT_TEST("an undead and an endermite strike back at the creature that hurt them") {
    for (const auto game : games)
        for (const auto kind : {zombie, husk, drowned, zombie_villager, skeleton, stray, bogged, wither_skeleton,
                                zombified_piglin, endermite})
            for (const auto other : {cow, wolf, snow_golem}) {
                Scene scene(game);
                auto state = scene.step();
                const auto hunter = put(state, kind, feet).id;
                const auto culprit = neighbor(state, other).id;
                scene.open(state);
                state = scene.step();
                require(activity(body(state, hunter)).victim == circuit::entity::Uuid{}, "no quarrel yet");
                state = scene.step({blame(body(state, hunter), body(state, culprit))});
                bool hit = struck(scene, hunter, culprit);
                for (int i = 0; i < 40 && !hit; ++i) {
                    state = scene.step();
                    hit = struck(scene, hunter, culprit);
                }
                require(hit, std::format("a {} strikes back at a {}", name(kind), name(other)));
                scene.save(state);
            }
    for (const auto game : games) {
        Scene scene(game);
        auto state = scene.step();
        const auto first = put(state, drowned, feet).id, second = neighbor(state, drowned).id;
        scene.open(state);
        state = scene.step({blame(body(state, first), body(state, second))});
        require(activity(body(state, first)).victim == circuit::entity::Uuid{}, "a drowned does not answer another drowned");
    }
}

circuit::entity::Uuid enemy(const WorldDump& state, EntityId id) {
    const auto& e = *entity_in(state, id);
    return e.uses_mob_payload() ? e.mob().victim : e.undead_family() ? e.undead().activity.victim :
           e.kind == endermite ? e.endermite().activity.victim : e.hostile_mob().activity.victim;
}

CIRCUIT_TEST("the other monsters turn on whatever hurt them, except on those they left alone when recorded") {
    std::vector<Pair> yes, no;
    for (const auto kind : {spider, cave_spider, creeper, silverfish, enderman, blaze, hoglin, piglin, vindicator, pillager})
        for (const auto other : {cow, snow_golem, zombie}) yes.push_back({kind, other});
    for (const auto kind : {spider, silverfish, enderman, creeper}) yes.push_back({kind, kind});
    for (const auto other : {cow, snow_golem, creeper}) yes.push_back({witch, other});
    yes.push_back({slime, iron_golem});
    for (const auto kind : {blaze, hoglin, piglin, vindicator, pillager, witch}) no.push_back({kind, kind});
    for (const auto other : {zombie, skeleton, spider}) no.push_back({witch, other});
    for (const auto other : {cow, zombie}) no.push_back({slime, other});
    for (const auto kind : {phantom, guardian}) no.push_back({kind, iron_golem});
    for (const auto game : games) for (const bool turns : {true, false}) for (const auto& pair : turns ? yes : no) {
        Scene scene(game);
        auto state = scene.step();
        auto& actor = put(state, pair.hunter, feet);
        if (pair.hunter == pillager) actor.mob().edit_equipped().profile.gear[0] = {items::crossbow, 1};
        if (pair.hunter == piglin || pair.hunter == hoglin)
            std::get<NetherData>(actor.mob().edit_equipped().profile.data).immune = true;
        if (pair.hunter == slime) {
            actor.mob().slime.size = 2;
            actor.mob().health = 4.f;
        }
        const auto hunter = actor.id;
        const auto culprit = neighbor(state, pair.other, false, {feet.x + 4., feet.y, feet.z}).id;
        scene.open(state);
        state = scene.step({blame(body(state, hunter), body(state, culprit))});
        require((enemy(state, hunter) == body(state, culprit).uuid) == turns,
                std::format("a {} {} a {} that hurt it", name(pair.hunter), turns ? "turns on" : "leaves", name(pair.other)));
        scene.save(state);
    }
}

CIRCUIT_TEST("a spider bites the cow that hurt it and a creeper explodes beside it") {
    for (const auto game : games) for (const auto kind : {spider, cave_spider, silverfish, enderman, vindicator, piglin, hoglin}) {
        Scene scene(game);
        auto state = scene.step();
        auto& actor = put(state, kind, feet);
        if (kind == piglin || kind == hoglin) std::get<NetherData>(actor.mob().edit_equipped().profile.data).immune = true;
        const auto hunter = actor.id;
        const auto culprit = neighbor(state, cow).id;
        scene.open(state);
        state = scene.step({blame(body(state, hunter), body(state, culprit))});
        bool hit = struck(scene, hunter, culprit);
        for (int i = 0; i < 40 && !hit; ++i) {
            state = scene.step();
            hit = struck(scene, hunter, culprit);
        }
        require(hit, std::format("a {} strikes the cow", name(kind)));
    }
    for (const auto game : games) {
        Scene scene(game);
        auto state = scene.step();
        const auto bomb = put(state, creeper, feet).id;
        const auto culprit = neighbor(state, cow, false, {feet.x + 2., feet.y, feet.z}).id;
        scene.open(state);
        state = scene.step({blame(body(state, bomb), body(state, culprit))});
        int fuse{};
        while (entity_in(state, bomb) && fuse < 60) {
            state = scene.step();
            ++fuse;
        }
        require(fuse >= 28 && fuse <= 33, std::format("the fuse burnt for {} ticks", fuse));
    }
}

CIRCUIT_TEST("a spider leaps at a creature from between two and four blocks and from no farther") {
    for (const auto game : games) for (const bool near : {true, false}) {
        Scene scene(game);
        // A fifth of the looks end in a leap: twenty spiders with streams of their own.
        auto state = scene.step({ground()});
        const auto culprit = neighbor(state, cow, false, {feet.x + (near ? 3. : 5.), feet.y, feet.z}).uuid;
        std::vector<EntityId> ids;
        for (int i = 0; i < 20; ++i) {
            auto& e = put(state, spider, feet, 4411 + i);
            e.on_ground = true;
            activity(e).victim = culprit;
            ids.push_back(e.id);
        }
        scene.open(state);
        state = scene.step();
        const auto leaps = std::ranges::count_if(ids, [&](EntityId id) {
            return entity_in(state, id)->position.y - feet.y > .39;
        });
        require(near ? leaps > 0 && leaps < 20 : !leaps, std::format("{} of 20 spiders leapt", leaps));
    }
}

CIRCUIT_TEST("a piglin, a vindicator and a creeper stay with the player when a cow hurts them and a spider does not") {
    for (const auto game : games) for (const auto kind : {piglin, vindicator, creeper, spider}) {
        Scene scene(game);
        auto state = scene.with_player();
        auto& actor = put(state, kind, {feet.x - 6., feet.y, feet.z});
        activity(actor).target = visitor;
        if (kind == piglin) std::get<NetherData>(actor.mob().edit_equipped().profile.data).immune = true;
        const auto hunter = actor.id;
        const auto culprit = neighbor(state, cow, false, {feet.x - 10., feet.y, feet.z}).id;
        scene.open(state);
        state = scene.step({blame(body(state, hunter), body(state, culprit))});
        const bool stays = kind != spider;
        require((activity(body(state, hunter)).target == visitor) == stays &&
                (enemy(state, hunter) == circuit::entity::Uuid{}) == stays, std::format("whom a {} is after", name(kind)));
    }
}

CIRCUIT_TEST("raiders attack traders but no young villagers, and a zoglin attacks fish but no creeper or vex") {
    const std::array yes{Pair{vindicator, wandering_trader}, Pair{ravager, wandering_trader}, Pair{vindicator, villager},
                         Pair{zoglin, cod}, Pair{zoglin, axolotl}, Pair{zoglin, villager}};
    const std::array no{Pair{vindicator, villager, true}, Pair{ravager, villager, true}, Pair{vindicator, cow},
                        Pair{zoglin, creeper}, Pair{zoglin, vex}};
    for (const auto game : games) for (const bool wanted : {true, false})
        for (const auto& pair : wanted ? std::span<const Pair>{yes} : std::span<const Pair>{no}) {
            Scene scene(game);
            auto state = scene.step();
            const auto hunter = put(state, pair.hunter, feet).id;
            const auto prey = neighbor(state, pair.other, pair.young).id;
            scene.open(state);
            bool hit{};
            for (int i = 0; i < 60 && !hit; ++i) {
                state = scene.step();
                hit = struck(scene, hunter, prey);
            }
            require(hit == wanted, std::format("{} {} a {}{}", name(pair.hunter), wanted ? "attacks" : "leaves",
                                               pair.young ? "young " : "", name(pair.other)));
        }
}

CIRCUIT_TEST("a thrown snowball is answered like a blow") {
    for (const auto game : games) for (const auto kind : {zombified_piglin, endermite, wither_skeleton}) {
        Scene scene(game);
        auto state = scene.step();
        const auto target = put(state, kind, {feet.x + 5., feet.y, feet.z}).id;
        const auto thrower = put(state, snow_golem, feet).id;
        scene.open(state);
        bool turned{};
        // Some balls fly past a target as small as an endermite.
        for (int i = 0; i < 300 && !turned; ++i) {
            state = scene.step();
            turned = activity(body(state, target)).victim == body(state, thrower).uuid;
        }
        require(turned, std::format("a {} turns on the snow golem", name(kind)));
    }
}

CIRCUIT_TEST("a creature in a quarrel leaves the player alone and returns after the death of its enemy") {
    for (const auto game : games) for (const auto kind : {zombie, skeleton, endermite}) {
        Scene scene(game);
        auto state = scene.with_player();
        auto& actor = put(state, kind, {feet.x - 6., feet.y, feet.z});
        activity(actor).target = visitor;
        const auto hunter = actor.id;
        const auto enemy = neighbor(state, cow, false, {feet.x - 12., feet.y, feet.z}).id;
        scene.open(state);
        state = scene.step({blame(body(state, hunter), body(state, enemy))});
        for (int i = 0; i < 40; ++i) {
            const auto& now = activity(body(state, hunter));
            require(now.target == PlayerKey{} && now.victim == body(state, enemy).uuid,
                    std::format("a {} turns away from the player", name(kind)));
            state = scene.step();
        }
        state = scene.step({order(DamageAction{bound(body(state, enemy)), 1000.f, "minecraft:generic_kill"})});
        bool back{};
        for (int i = 0; i < 160 && !back; ++i) {
            state = scene.step();
            back = activity(body(state, hunter)).target == visitor;
        }
        require(back && activity(body(state, hunter)).victim == circuit::entity::Uuid{}, "the player is the target again");
    }
}

// The time behind a wall is the one recorded for a player as the target.
CIRCUIT_TEST("an enemy out of range is forgotten at once and one behind a wall after three seconds") {
    for (const auto game : games) for (const bool wall : {true, false}) {
        Scene scene(game, 4);
        auto state = scene.step();
        const auto hunter = put(state, endermite, feet).id;
        const auto enemy = neighbor(state, cow, false, {feet.x + 6., feet.y, feet.z}).id;
        scene.open(state);
        state = scene.step({blame(body(state, hunter), body(state, enemy))});
        std::vector<CommandBody> change;
        if (wall) {
            for (int y = 63; y <= 67; ++y) for (int z = 4; z <= 12; ++z) change.push_back(place({59, y, z}, blocks::stone()));
        } else {
            body(state, enemy).position.x = feet.x + 16.6;
            scene.open(state);
        }
        state = scene.step(std::move(change));
        int kept{};
        while (activity(body(state, hunter)).victim != circuit::entity::Uuid{} && kept < 100) {
            state = scene.step();
            ++kept;
        }
        require(wall ? kept >= 58 && kept <= 62 : !kept, std::format("forgotten after {} ticks", kept));
    }
}

CIRCUIT_TEST("a creature remembered behind a wall survives a save") {
    for (const auto game : games) for (const auto kind : {spider, cave_spider, creeper, zombie, skeleton, endermite})
        for (const int hidden : {1, 60}) {
            Scene scene(game, 4);
            auto state = scene.step();
            const auto hunter = put(state, kind, feet).id;
            const auto enemy = neighbor(state, cow, false, {feet.x + 6., feet.y, feet.z}).id;
            auto& mind = activity(body(state, hunter));
            mind.victim = body(state, enemy).uuid;
            mind.unseen = static_cast<std::uint8_t>(hidden);
            const auto label = std::format("{} hidden for {}", name(kind), hidden);
            scene.save(state);
            {
                const disk::Checkpoint c{std::string(scene.bundle.id), std::string(portal_rules), 41, state, {}};
                MemoryFilesystem files;
                const disk::Path root{"/hidden"};
                const auto written = disk::WorldDirectory(files, root, c.bundle_id, c.rules_id, state.entity_namespace).checkpoint_columns(c);
                require(written.has_value(), written ? "" : label + ": " + written.error());
                auto image = files.crashed();
                const auto back = disk::WorldDirectory(image, root, c.bundle_id, c.rules_id, state.entity_namespace).recover();
                require(back.has_value(), back ? "" : label + ": " + back.error());
                require(*back && (**back).checkpoint == c, label + ": the columns keep the state");
            }
            state = scene.step();
            scene.save(state);
        }
    // The way it comes up in play.
    for (const auto game : games) for (const auto kind : {spider, cave_spider, creeper}) {
        Scene scene(game, 4);
        auto state = scene.step();
        const auto hunter = put(state, kind, feet).id;
        const auto enemy = neighbor(state, cow, false, {feet.x + 6., feet.y, feet.z}).id;
        scene.open(state);
        std::vector<CommandBody> change{blame(body(state, hunter), body(state, enemy))};
        for (int y = 63; y <= 69; ++y) for (int z = 4; z <= 12; ++z) change.push_back(place({59, y, z}, blocks::stone()));
        state = scene.step(std::move(change));
        for (int i = 0; i < 5; ++i) state = scene.step();
        const auto& mind = activity(body(state, hunter));
        require(mind.victim != circuit::entity::Uuid{} && mind.unseen, std::format("a {} remembers it", name(kind)));
        scene.save(state);
    }
}

CIRCUIT_TEST("a wither skeleton withers the creature it hits and a zombie turns the villager it kills") {
    for (const auto game : games) {
        Scene scene(game);
        auto state = scene.step({SetDifficulty{3}});
        put(state, wither_skeleton, feet);
        const auto golem = neighbor(state, iron_golem).id;
        const auto killer = put(state, zombie, {feet.x, feet.y, feet.z + 20.}).id;
        auto& resident = neighbor(state, villager, false, {feet.x + 1.2, feet.y, feet.z + 20.});
        resident.mob().health = 1.f;
        scene.open(state);
        for (int i = 0; i < 12; ++i) state = scene.step();
        const auto wither = effects::id("wither").value();
        require(std::ranges::contains(body(state, golem).animal_effects(), wither, &effects::Effect::id),
                "ten seconds of wither");
        require(entity_in(state, killer) && std::ranges::contains(state.level(level).entities, zombie_villager, &Entity::kind) &&
                !std::ranges::contains(state.level(level).entities, villager, &Entity::kind), "the villager turned");
    }
}

CIRCUIT_TEST("a creature never has a player and a creature as targets together") {
    for (const auto kind : {zombie, skeleton, spider, creeper, endermite}) {
        auto e = Entity{kind};
        e.assign_spawn_id({3});
        e.uuid = {21, 3};
        activity(e).victim = {21, 4};
        require(!entity_payload_fault(e), "a creature alone");
        activity(e).target = visitor;
        require(entity_payload_fault(e).has_value(), "both");
    }
}

PlayerKey grudge(const Entity& e) {
    namespace wild = circuit::contracts::wildlife;
    if (e.kind == zombified_piglin) return e.piglin().angry_at;
    if (e.kind == iron_golem || e.kind == enderman) return e.mob().angry_at;
    const auto& profile = e.mob().equipped().profile;
    return e.kind == wolf ? wild::as<wild::Wolf>(profile).angry_at :
           e.kind == bee ? wild::as<wild::Bee>(profile).angry_at : wild::as<wild::PolarBear>(profile).angry_at;
}
void anger(Entity& e, PlayerKey foe) {
    namespace wild = circuit::contracts::wildlife;
    const auto stir = [&](auto& mind) {
        mind.angry_at = foe;
        mind.anger = 500;
    };
    if (e.kind == zombified_piglin) e.piglin() = {.angry_at = foe, .anger_time = 500};
    else if (e.kind == iron_golem || e.kind == enderman) {
        e.mob().angry_at = foe;
        e.mob().anger_time = 500;
        e.mob().enderman.aggressive = e.kind == enderman;
    } else {
        auto& profile = e.mob().edit_equipped().profile;
        if (e.kind == wolf) stir(wild::as<wild::Wolf>(profile));
        else if (e.kind == bee) stir(wild::as<wild::Bee>(profile));
        else stir(wild::as<wild::PolarBear>(profile));
    }
    activity(e).target = foe;
}

CIRCUIT_TEST("with universalAnger a creature whose enemy dies turns on another player, and a bee calms down") {
    constexpr PlayerKey other{17, 21};
    for (const auto game : games) for (const bool universal : {true, false}) for (const bool forgiving : {true, false}) {
        // Whether the anger ends without this rule is up to the other one.
        if (!universal && forgiving) continue;
        for (const auto kind : {zombified_piglin, wolf, bee, iron_golem, polar_bear, enderman}) {
            // A bear forgets a dead player already, whatever forgiveDeadPlayers says.
            if (!universal && kind == polar_bear) continue;
            Scene scene(game);
            scene.step({SetGameRule{"universalAnger", universal}, SetGameRule{"forgiveDeadPlayers", forgiving},
                        PlayerPresence{other, {feet.x, feet.y, feet.z + 6.}}, PlayerMode{other, 0}});
            auto state = scene.with_player();
            auto& actor = put(state, kind, {feet.x - 5., feet.y, feet.z + 3.});
            anger(actor, visitor);
            // In its first turn a creature takes no new enemy, but it forgives.
            actor.tick_count = 20;
            const auto id = actor.id;
            scene.open(state);
            state = scene.step({order(DamageAction{{{}, visitor.hi, visitor.lo, level}, 1000.f, "minecraft:generic_kill"})});
            for (int i = 0; i < 4; ++i) state = scene.step();
            const auto now = grudge(body(state, id));
            require(now == (!universal ? visitor : kind == bee ? PlayerKey{} : other),
                    std::format("the enemy of a {} with universal={} forgive={}", name(kind), universal, forgiving));
            if (universal && kind != bee) require(activity(body(state, id)).target == other, "it hunts the other player");
            scene.save(state);
        }
    }
}

} // namespace
