// SPDX-License-Identifier: AGPL-3.0-only
// Whom a creature takes for its target, from how far, and how often it hits:
// recorded on both official servers with rings of one kind around a player.
#include "species_scene.hpp"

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
        const auto after = guise.sneaking ? scene.step({PlayerSneak{player}}) : scene.step();
        auto id = ids.begin();
        for (const auto& row : guise.rows) for (const bool near : {true, false}) {
            int found{};
            for (int i = 0; i < looks; ++i, ++id) {
                auto body = *entity_in(after, *id);
                found += activity(body).target == player;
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
        state.level(level).entities.back().zombie().activity.target = player;
        scene.open(state);
        const auto after = scene.step({PlayerSneak{player}});
        require(entity_in(after, id)->zombie().activity.target == player, "the shorter range is for a search only");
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
    std::get<NetherData>(e.mob().edit_equipped().profile.data).baby = true;
}

CIRCUIT_TEST("two hits on a player who stands still are as far apart as on both official servers") {
    for (const auto game : games) for (const auto& pace : paces) {
        Scene scene(game);
        auto state = scene.with_player();
        auto& body = put(state, pace.kind, {feet.x, feet.y, feet.z + 1.});
        if (pace.young) grow_young(body);
        activity(body).target = player;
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
            state = scene.step({PlayerPresence{player, feet}});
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
        require(entity_payload_fault(body), "a longer one is refused");
    }
}

} // namespace
