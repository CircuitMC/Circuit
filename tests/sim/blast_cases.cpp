// SPDX-License-Identifier: AGPL-3.0-only
// Primed TNT and the bodies around it. Every number was recorded on both
// official servers: the damage (i * i + i) / 2 * 7 * r + 1 for the impact
// i = (1 - d / r) * exposure at the distance d of the feet, twice the power
// r, and a push of i away from the center towards the eyes.
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/spawner.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace {
using namespace circuit::test;
constexpr std::array games{"java-1.21.4", "java-1.21.8"};
constexpr PlayerKey user{41, 58};
constexpr PlayerPresence watching{user, {8.5, 64, 2.5}};
constexpr auto home = DimensionId::overworld;
constexpr double lift = 0.06125;

struct Eyes {
    std::string_view kind;
    double height;
};
// The height the recorded pushes point at, grown bodies.
constexpr Eyes recorded[]{
    {"allay", .36}, {"armadillo", .26}, {"axolotl", .275}, {"bat", .45}, {"bee", .3}, {"blaze", 1.53}, {"bogged", 1.74},
    {"breeze", 1.345}, {"camel", 2.275}, {"cat", .35}, {"cave_spider", .45}, {"chicken", .644}, {"cod", .195}, {"cow", 1.3},
    {"creaking", 2.3}, {"creeper", 1.445}, {"dolphin", .3}, {"donkey", 1.425}, {"drowned", 1.74}, {"elder_guardian", .999},
    {"enderman", 2.55}, {"endermite", .13}, {"evoker", 1.658}, {"fox", .4}, {"frog", .425}, {"ghast", 2.6}, {"glow_squid", .4},
    {"goat", 1.105}, {"guardian", .425}, {"happy_ghast", 2.6}, {"hoglin", 1.19}, {"horse", 1.52}, {"husk", 1.74},
    {"iron_golem", 2.295}, {"llama", 1.776}, {"mooshroom", 1.3}, {"mule", 1.52}, {"ocelot", .595}, {"panda", 1.062},
    {"parrot", .54}, {"phantom", .175}, {"pig", .765}, {"piglin", 1.79}, {"piglin_brute", 1.79}, {"pillager", 1.658},
    {"polar_bear", 1.19}, {"pufferfish", .228}, {"rabbit", .425}, {"ravager", 1.87}, {"salmon", .26}, {"sheep", 1.235},
    {"silverfish", .13}, {"skeleton", 1.74}, {"skeleton_horse", 1.52}, {"sniffer", 1.05}, {"snow_golem", 1.7}, {"spider", .65},
    {"squid", .4}, {"stray", 1.74}, {"strider", 1.445}, {"tadpole", .195}, {"trader_llama", 1.776}, {"tropical_fish", .26},
    {"turtle", .34}, {"vex", .519}, {"villager", 1.62}, {"vindicator", 1.658}, {"wandering_trader", 1.62}, {"warden", 2.465},
    {"witch", 1.62}, {"wither_skeleton", 2.1}, {"zoglin", 1.19}, {"zombie", 1.74}, {"zombie_horse", 1.52},
    {"zombie_villager", 1.74}, {"zombified_piglin", 1.79}};

float health(const Entity& e) {
    if (e.has_ground_body()) return e.hostile_mob().health;
    if (e.undead_family()) return e.undead().health;
    if (e.fish_family()) return e.fish().health;
    if (e.kind == EntityKind::endermite) return e.endermite().health;
    return e.animal_health();
}
// Without AI, as recorded, where the kind and its state allow that.
void still(Entity& e) {
    e.velocity = {};
    auto calm = e;
    if (e.has_ground_body()) {
        (void)calm.set_ground_roam({});
        calm.hostile_mob().activity = {};
        calm.hostile_mob().no_ai = true;
    }
    else if (e.undead_family()) calm.undead().no_ai = true;
    else if (e.fish_family()) calm.fish().no_ai = true;
    else if (animal_species(e.kind)) {
        require(calm.set_animal_traits({}), "forget the pose");
        calm.animal().activity = {};
        calm.animal().timers.no_ai = calm.animal().no_gravity = true;
    } else return;
    if (!entity_payload_fault(calm)) e = std::move(calm);
}
bool rests(const Entity& e) {
    return e.has_ground_body() ? e.hostile_mob().no_ai : e.undead_family() ? e.undead().no_ai :
           e.fish_family() ? e.fish().no_ai : animal_species(e.kind) && e.animal().timers.no_ai;
}

struct Yard : dispenser::Rack {
    explicit Yard(std::string_view game) : Rack(game, home) {
        std::vector<CommandBody> field{SetDifficulty{2}, SetDayTime{18000}, SetGameRule{"randomTickSpeed", 0},
                                       SetGameRule{"doMobSpawning", 0}, watching, PlayerMode{user, 0}};
        for (int x = 1; x <= 14; ++x) for (int z = 1; z <= 14; ++z) field.push_back(place({x, 63, z}, part("grass_block")));
        ready = step(std::move(field));
    }
    BlockState part(std::string_view name) const {
        return BlockState::registered(registry::block(registry::find_block(bundle.schema.content_release, name).value()).default_state);
    }
    // The world after a spawn egg, the creature at rest in `at`.
    std::optional<WorldDump> hatch(EntityKind kind, Vec3 at) {
        const auto egg = items::by_name(std::string(entity_kind_name(kind)) + "_spawn_egg");
        require(egg.has_value(), std::format("an egg of {}", entity_kind_name(kind)));
        open(ready);
        const auto born = [&] { return std::ranges::find(state.level(home).entities, kind, &Entity::kind); };
        state = step({watching, SetPlayerSlot{user, hotbar_first, {*egg, 1}},
                      PlayerUse{user, hotbar_first, {8, 63, 8}, Direction::up, Direction::north, Direction::north, false, true, 3, 3}});
        std::string seen;
        for (const auto& t : strict->trace()) seen += std::format(" {}({},{})", static_cast<int>(t.kind), t.a, t.b);
        for (int i = 0; i < 4 && born() == state.level(home).entities.end(); ++i) state = step({watching});
        if (born() == state.level(home).entities.end()) {
            require(false, std::format("no {} came:{}", entity_kind_name(kind), seen));
        }
        auto body = *born();
        still(body);
        body.position = at;
        body.on_ground = true;
        state.level(home).entities = {body};
        return state;
    }
    // One tick in which TNT with its feet in `at` goes off.
    WorldDump blast(WorldDump from, Vec3 at, std::vector<CommandBody> input = {watching}) {
        auto& bomb = from.level(home).entities.emplace_back(EntityKind::primed_tnt);
        bomb.position = at;
        bomb.on_ground = true;
        bomb.assign_spawn_id({from.next_entity_id++});
        bomb.uuid = {21, bomb.id.value};
        bomb.tnt().fuse = 1;
        open(from);
        return step(std::move(input));
    }
    WorldDump ready, state;
};

double impact(double d, double exposure = 1.) { return (1. - std::hypot(d, lift) / 8.) * exposure; }
double wound(double i) { return (i * i + i) / 2. * 56. + 1.; }

CIRCUIT_TEST("primed TNT pushes every creature towards its eyes and hurts it") {
    std::size_t kinds = 0;
    std::string restless;
    for (auto game : games) {
        Yard yard(game);
        for (const auto& eyes : recorded) {
            const auto id = std::format("minecraft:{}", eyes.kind);
            if (id == "minecraft:happy_ghast" && yard.bundle.protocol == 769) continue;
            const auto known = id == "minecraft:warden" ? std::optional{EntityKind::warden} : spawner_kind(id);
            require(known.has_value(), "unknown " + id);
            const auto kind = *known;
            const auto before = yard.hatch(kind, {8.5, 64., 8.5});
            if (!before) continue;
            const auto name = std::format("{} on {}", eyes.kind, game);
            const auto& victim = before->level(home).entities.front();
            const auto after = yard.blast(*before, {1.5, 64., 8.5});
            const auto* now = entity_in(after, victim.id);
            require(now != nullptr, name + " remains");
            const auto v = now->velocity;
            if (!rests(*now)) {
                // Its own steps mix with the push.
                require(health(*now) < health(victim), name + " is hurt");
                restless += ' ' + name;
                continue;
            }
            const auto feet = now->position;
            const double x = feet.x - 1.5, z = feet.z - 8.5, i = impact(std::hypot(x, feet.y - 64., z)), push = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
            if (!(std::abs(push / i - 1.) < 1e-5)) note_fault(std::format("{} takes a push of {} for {}", name, push, i), "in the blast");
            const double eye = v.y / std::hypot(v.x, v.z) * std::hypot(x, z) + lift - (feet.y - 64.);
            // Some eggs hold a young one, whose eyes are lower.
            if (eye < eyes.height * .8) continue;
            if (!(std::abs(eye - eyes.height) < .002)) note_fault(std::format("{} has its eyes at {}, recorded {}", name, eye, eyes.height), "in the blast");
            if (health(victim) > 6.f && (kind == EntityKind::cow || kind == EntityKind::sheep || kind == EntityKind::villager ||
                                         kind == EntityKind::iron_golem || kind == EntityKind::creeper || kind == EntityKind::squid))
                require(std::abs(health(victim) - health(*now) - wound(i)) < 3e-3,
                        std::format("{} loses {}, recorded {}", name, health(victim) - health(*now), wound(i)));
            else require(health(*now) < health(victim), name + " is hurt");
            ++kinds;
        }
    }
    require(kinds > 125, std::format("only {} creatures, not{}", kinds, restless));
}

CIRCUIT_TEST("a shulker keeps its place in a blast") {
    for (auto game : games) {
        Yard yard(game);
        const auto before = yard.hatch(EntityKind::shulker, {8.5, 64., 8.5}).value();
        const auto after = yard.blast(before, {4.5, 64., 8.5});
        const auto* now = entity_in(after, before.level(home).entities.front().id);
        require(now && now->velocity == Vec3{}, "no push");
        require(health(*now) < health(before.level(home).entities.front()), "but a wound");
    }
}

CIRCUIT_TEST("cover takes its recorded share of a blast") {
    struct Row {
        std::string_view cover;
        std::array<double, 4> share; // villager, cow, chicken, iron golem
    };
    constexpr std::array bodies{EntityKind::villager, EntityKind::cow, EntityKind::chicken, EntityKind::iron_golem};
    constexpr Row rows[]{{"torch", {1., 1., 1., 1.}},
                         {"white_carpet", {.8, .75, 2. / 3., 6. / 7.}},
                         {"stone_slab", {.4, 1. / 6., 0., 4. / 7.}},
                         {"obsidian", {0., 0., 0., 1. / 7.}}};
    for (auto game : games) {
        Yard yard(game);
        for (const auto& row : rows) for (std::size_t n = 0; n < bodies.size(); ++n) {
            const auto name = std::format("{} behind {} on {}", entity_kind_name(bodies[n]), row.cover, game);
            const auto before = yard.hatch(bodies[n], {8., 64., 8.5}).value();
            std::vector<CommandBody> wall{watching};
            for (int z = 4; z <= 12; ++z) wall.push_back(place({6, 64, z}, row.cover == "obsidian" ? blocks::obsidian() : yard.part(row.cover)));
            const auto id = before.level(home).entities.front().id;
            const auto after = yard.blast(before, {4.5, 64., 8.5}, std::move(wall));
            const auto* now = entity_in(after, id);
            require(now != nullptr, name + " remains");
            const auto v = now->velocity;
            const auto share = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) / impact(3.5);
            require(std::abs(share - row.share[n]) < 1e-4, std::format("{}: {}, recorded {}", name, share, row.share[n]));
            if (!row.share[n]) require(std::abs(health(before.level(home).entities.front()) - health(*now) - 1.f) < 1e-4,
                                       name + " still loses one point");
        }
    }
}

CIRCUIT_TEST("primed TNT hurts players by difficulty and pushes them in peace") {
    for (auto game : games) for (std::uint8_t difficulty : {0, 1, 2, 3}) {
        Yard yard(game);
        auto state = yard.step({watching, SetDifficulty{difficulty}});
        // Seven blocks away, as recorded.
        const auto after = yard.blast(state, {8.5, 64., 9.5});
        const auto life = [](const WorldDump& w) {
            return std::ranges::find(w.players, user, &PlayerInventory::player)->avatar->living.health;
        };
        const double x = wound(impact(7.));
        const double expected = difficulty == 0 ? 0. : difficulty == 1 ? std::min(x, x / 2. + 1.) : difficulty == 3 ? x * 1.5 : x;
        require(std::abs(life(state) - life(after) - expected) < 3e-3,
                std::format("difficulty {} on {}: {} for {}", difficulty, game, life(state) - life(after), expected));
        const auto& trace = yard.strict->trace();
        const auto blow = std::ranges::find(trace, TraceKind::explosion, &TraceRecord::kind);
        const auto hurt = std::ranges::find(trace, TraceKind::player_hurt, &TraceRecord::kind);
        const auto push = std::ranges::find(blow, trace.end(), TraceKind::player_impulse, &TraceRecord::kind);
        require(blow != trace.end() && push != trace.end(), "the push goes with the explosion");
        require((hurt != trace.end()) == (difficulty != 0) && (hurt == trace.end() || hurt < blow), "the wound comes first");
        const Vec3 v{std::bit_cast<double>(push->a), std::bit_cast<double>(push->b), std::bit_cast<double>(push->c)};
        require(std::abs(std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) - impact(7.)) < 1e-6 && v.z < 0. && v.y > 0.,
                std::format("push {} {} {}", v.x, v.y, v.z));
    }
}
} // namespace
