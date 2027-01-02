// SPDX-License-Identifier: AGPL-3.0-only
// Explosions and the bodies around them. Every number was recorded on both
// official servers: the damage (i * i + i) / 2 * 7 * r + 1 for the impact
// i = (1 - d / r) * exposure at the distance d of the feet, twice the power
// r, and a push of i away from the center towards the eyes.
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/rules.hpp>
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
    if (e.kind == EntityKind::armor_stand) return;
    if (e.has_ground_body()) {
        (void)calm.set_ground_roam({});
        calm.hostile_mob().activity = {};
        calm.hostile_mob().no_ai = true;
        if (e.fire_mob()) calm.mob().edit_airborne() = {};
    }
    else if (e.undead_family()) calm.undead().no_ai = true;
    else if (e.fish_family()) calm.fish().no_ai = true;
    else if (e.kind == EntityKind::endermite) calm.endermite().traits.no_ai = true;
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
    // The world after a spawn egg or the summon of a stand, the body at rest in `at`.
    std::optional<WorldDump> hatch(EntityKind kind, Vec3 at) {
        if (kind == EntityKind::armor_stand) {
            open(ready);
            SpawnGroundMob stand{.species = GroundSpecies::armor_stand, .equipment = EquipmentProfile::initial(GroundSpecies::armor_stand)};
            stand.position = at;
            stand.health = stand.equipment->maximum(stand.species);
            return step({watching, stand});
        }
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

struct Blow {
    double loss{}, x{}, y{}; // health at the hit, and the push; all zero for a miss
};
struct Shots {
    std::string_view kind;
    std::array<std::array<Blow, 4>, 2> by; // release, then fireball, wither skull, wind charge, breeze wind charge
};
// Shot from 4.1 blocks away and 0.8 above the feet at (1.3, 0.02) per tick.
constexpr Shots shots[]{
    {"bee",
     {{{{{6, 0.753197, -0.300531}, {5.7518, 0.353197, -0.300531}, {1, 0.913944, -0.437308}, {1, 1.02547, -0.532204}}},
      {{{}, {}, {}, {}}}}}},
    {"blaze",
     {{{{{5.9483, 0.317403, 0.357689}, {5.9483, 0.317403, 0.357689}, {1, 0.857652, 0.515738}, {1, 0.948288, 0.617878}}},
      {{{6.775, 0.247887, 0.476161}, {6.775, 0.247887, 0.476161}, {1, 0.745912, 0.664454}, {1, 0.790474, 0.750054}}}}}},
    {"breeze",
     {{{{{}, {}, {1, 0.933461, 0.436864}, {1, 1.03911, 0.523383}}},
      {{{}, {}, {1, 0.836877, 0.608517}, {1, 0.893159, 0.686911}}}}}},
    {"chicken",
     {{{{{6.3146, 0.864772, -0.196491}, {6.3146, 0.464772, -0.196491}, {1, 1.0598, -0.278944}, {1, 1.16897, -0.325097}}},
      {{{}, {}, {}, {}}}}}},
    {"cow",
     {{{{{6, 0.771316, 0.222028}, {5.3386, 0.371316, 0.222028}, {1, 0.952019, 0.330079}, {1, 1.09595, 0.416143}}},
      {{{6.3146, 0.777079, 0.33531}, {6.3146, 0.377079, 0.33531}, {1, 0.935311, 0.476015}, {1, 1.02388, 0.554774}}}}}},
    {"enderman",
     {{{{{5.9483, 0.159479, 0.450835}, {5.9483, 0.159479, 0.450835}, {0, 0.229947, 0.650043}, {0, 0.275487, 0.778781}}},
      {{{6.775, 0.108724, 0.525697}, {6.775, 0.108724, 0.525697}, {0, 0.151717, 0.733578}, {0, 0.171263, 0.828083}}}}}},
    {"horse",
     {{{{{6, 0.686312, 0.192821}, {5, 0.286312, 0.192821}, {1, 0.859737, 0.309616}, {1, 1.0484, 0.436672}}},
      {{{6, 0.723066, 0.288608}, {5.3461, 0.323066, 0.288608}, {1, 0.880088, 0.428882}, {1, 1.00486, 0.540347}}}}}},
    {"husk",
     {{{{{5.904, 0.668113, 0.395982}, {5.8904, 0.268113, 0.395982}, {0.94, 0.786582, 0.570951}, {0.94, 0.863143, 0.684026}}},
      {{{6.629, 0.597945, 0.498995}, {6.696, 0.197945, 0.498995}, {0.94, 0.67622, 0.696317}, {0.94, 0.711804, 0.786021}}}}}},
    {"iron_golem",
     {{{{{6, 0.195845, 0.283449}, {5, 0.195845, 0.283449}, {1, 0.314694, 0.455459}, {1, 0.444247, 0.642962}}},
      {{{6, 0.199471, 0.383905}, {5.3386, 0.199471, 0.383905}, {1, 0.296545, 0.570735}, {1, 0.373865, 0.719547}}}}}},
    {"skeleton",
     {{{{{6, 0.668113, 0.395982}, {5.9483, 0.268113, 0.395982}, {1, 0.786582, 0.570951}, {1, 0.863143, 0.684026}}},
      {{{6.775, 0.597945, 0.498995}, {6.775, 0.197945, 0.498995}, {1, 0.67622, 0.696317}, {1, 0.711804, 0.786021}}}}}},
    {"snow_golem",
     {{{{{6, 0.682352, 0.367893}, {5.7518, 0.282352, 0.367893}, {1, 0.810855, 0.535327}, {1, 0.90001, 0.651493}}},
      {{{6.6354, 0.625968, 0.476271}, {6.6354, 0.225968, 0.476271}, {1, 0.716894, 0.667914}, {1, 0.761091, 0.76107}}}}}},
    {"spider",
     {{{{{6, 0.737985, -0.066817}, {5, 0.337985, -0.066817}, {1, 0.943091, -0.107365}, {1, 1.16667, -0.151565}}},
      {{{6, 0.817812, -0.112274}, {5.3386, 0.417812, -0.112274}, {1, 1.02114, -0.166912}, {1, 1.1831, -0.210432}}}}}},
    {"villager",
     {{{{{6, 0.694848, 0.376498}, {5.9483, 0.294848, 0.376498}, {1, 0.82513, 0.542858}, {1, 0.909325, 0.650369}}},
      {{{6.775, 0.623991, 0.487858}, {6.775, 0.223991, 0.487858}, {1, 0.712566, 0.680776}, {1, 0.752834, 0.768479}}}}}},
    {"zombie",
     {{{{{5.904, 0.668113, 0.395982}, {5.8904, 0.268113, 0.395982}, {0.94, 0.786582, 0.570951}, {0.94, 0.863143, 0.684026}}},
      {{{6.629, 0.597945, 0.498995}, {6.696, 0.197945, 0.498995}, {0.94, 0.67622, 0.696317}, {0.94, 0.711804, 0.786021}}}}}},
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
            auto v = now->velocity;
            // It falls against the ground all the time (own_kinds_in_carts).
            if (kind == EntityKind::squid || kind == EntityKind::glow_squid) v.y += .08 * .98f;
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

CIRCUIT_TEST("waterlogged blocks resist a creeper blast like their registry states") {
    // The two resistance reports give water 100 and an ender chest 600.
    for_each_modeled_state([](BlockState s) {
        if (!waterlogged_block(s)) return;
        const auto state = BlockState::registered(registry_equivalent(s).value());
        require(blast_resistance(s) == blast_resistance(state), block_notation(s));
    });
    constexpr BlockPos at{8, 64, 8};
    for (auto game : games) for (bool wet : {false, true}) {
        Yard yard(game);
        const auto rail = blocks::rail().with_extra(wet);
        auto before = yard.step({watching, place(at, rail), SetGameRule{"mobGriefing", 1}});
        require(yard.strict->block(home, at) == rail, "rail under the creeper");
        auto& e = before.level(home).entities.emplace_back(EntityKind::creeper);
        e.assign_spawn_id({before.next_entity_id++});
        e.uuid = {24, e.id.value};
        e.position = {8.5, 64., 8.5};
        e.creeper().ignited = e.creeper().no_ai = true;
        e.creeper().fuse = 1;
        yard.open(before);
        yard.step({watching, PlayerMode{user, 1}});
        require(of_kind(yard.strict->events(), TraceKind::explosion).size() == 1, "the creeper exploded");
        require(yard.strict->block(home, at) == (wet ? rail : blocks::air()), "only the wet rail survives");
    }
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

CIRCUIT_TEST("fireballs, wither skulls and wind charges hit and push creatures as recorded") {
    constexpr std::array<std::string_view, 4> types{"fireball", "wither_skull", "wind_charge", "breeze_wind_charge"};
    for (std::size_t g = 0; g < games.size(); ++g) {
        Yard yard(games[g]);
        for (const auto& row : shots) for (std::size_t n = 0; n < types.size(); ++n) {
            const auto name = std::format("{} at a {} on {}", types[n], row.kind, games[g]);
            const auto& want = row.by[g][n];
            auto before = yard.hatch(spawner_kind(std::format("minecraft:{}", row.kind)).value(), {6.6, 70.2, 8.5}).value();
            auto& target = before.level(home).entities.front();
            target.on_ground = false;
            if (target.undead_family() && target.undead().loadout.present()) {
                // The recorded one was summoned without a spawn bonus.
                auto plain = target.undead().loadout.get();
                plain.knockback_bonus.reset();
                require(target.undead().loadout.set(plain), "drop the bonus");
            }
            yard.open(before);
            if (target.kind == EntityKind::enderman) {
                // Without ground in reach it cannot step aside, as in the recording.
                std::vector<CommandBody> dig{watching};
                for (int x = 1; x <= 14; ++x) for (int z = 1; z <= 14; ++z) dig.push_back(place({x, 63, z}, {}));
                before = yard.step(std::move(dig));
            }
            const auto body = before.level(home).entities.front();
            SummonEntity ball{std::format("minecraft:{}", types[n]), {2.5, 71., 8.5}, {1.3, .02, 0.}};
            if (n == 0) ball.projectile.emplace().item = ItemStack{items::fire_charge, 1};
            else ball.projectile.emplace();
            auto& launch = ball.projectile->directional.emplace();
            // Summoned wind charges speed up in the newer release only.
            launch.acceleration = n < 2 || g ? .1 : 0.;
            launch.power = n == 0;
            auto state = yard.step({watching, ball});
            Blow got{};
            for (int i = 0; i < 6; ++i) {
                const auto* now = entity_in(state, body.id);
                if (!now || now->velocity != Vec3{} || health(*now) != health(body)) {
                    got = {health(body) - (now ? health(*now) : 0.f), now ? now->velocity.x : 0., now ? now->velocity.y : 0.};
                    break;
                }
                state = yard.step({watching});
            }
            const double loss = std::min<double>(want.loss, health(body));
            if (std::abs(got.loss - loss) > 2e-3 || std::abs(got.x - want.x) > 2e-5 || std::abs(got.y - want.y) > 2e-5)
                note_fault(std::format("{}: {} {} {}, recorded {} {} {}", name, got.loss, got.x, got.y, loss, want.x, want.y), "shot");
        }
    }
}

CIRCUIT_TEST("shots stop at stands, crystals, lit TNT, large fireballs and wind charges as recorded") {
    // Recorded on both servers (vehicles/targets): what is left of the target and of the shot.
    enum class End { stops, passes, breaks };
    struct Row {
        std::string_view target, shot;
        End end;
    };
    using enum End;
    constexpr Row rows[]{
        {"armor_stand", "fireball", stops}, {"armor_stand", "small_fireball", stops}, {"armor_stand", "dragon_fireball", stops},
        {"armor_stand", "shulker_bullet", stops}, {"armor_stand", "wither_skull", breaks}, {"armor_stand", "wind_charge", breaks},
        {"armor_stand", "breeze_wind_charge", breaks}, {"armor_stand", "llama_spit", passes},
        {"fireball", "fireball", stops}, {"fireball", "small_fireball", stops}, {"fireball", "wither_skull", stops}, {"fireball", "dragon_fireball", stops},
        {"tnt", "fireball", stops}, {"tnt", "small_fireball", stops}, {"tnt", "wither_skull", stops}, {"tnt", "dragon_fireball", stops},
        {"wind_charge", "small_fireball", stops}, {"wind_charge", "shulker_bullet", stops}, {"wind_charge", "wind_charge", passes},
        {"wind_charge", "breeze_wind_charge", passes},
        {"end_crystal", "small_fireball", stops}, {"end_crystal", "fireball", stops}, {"end_crystal", "wind_charge", passes},
    };
    const auto summoned = [](std::string_view type, Vec3 at, Vec3 v) {
        SummonEntity one{std::format("minecraft:{}", type), at, v};
        if (type == "tnt") one.fuse = 200;
        if (type == "end_crystal") one.crystal.emplace();
        if (type == "tnt" || type == "end_crystal") return one;
        one.projectile.emplace().directional.emplace().acceleration = 0.;
        if (type == "fireball" || type == "small_fireball") one.projectile->item = ItemStack{items::fire_charge, 1};
        return one;
    };
    for (auto game : games) {
        Yard yard(game);
        for (const auto& row : rows) {
            const auto name = std::format("a {} on a {} on {}", row.shot, row.target, game);
            WorldDump state = row.target == "armor_stand" ? yard.hatch(EntityKind::armor_stand, {6.5, 64., 8.5}).value() : yard.ready;
            yard.open(state);
            if (row.target != "armor_stand") state = yard.step({watching, summoned(row.target, {6.5, 64., 8.5}, {})});
            if (state.level(home).entities.empty()) {
                note_fault(name + " has no target", "flight");
                continue;
            }
            const auto target = state.level(home).entities.front().id;
            // Spit and bullets sink on their way.
            const double height = row.shot == "llama_spit" ? 66. : row.target == "armor_stand" ? 65. : row.target != "wind_charge" ? 64.5 : row.shot == "shulker_bullet" ? 64.35 : 64.15;
            state = yard.step({watching, summoned(row.shot, {3.2, height, 8.5}, {.9, 0., 0.})});
            const auto& born = state.level(home).entities;
            const auto shot = std::ranges::find_if(born, [&](const Entity& e) { return e.id != target; });
            if (shot == born.end()) {
                note_fault(name + " does not fly", "flight");
                continue;
            }
            const auto id = shot->id;
            for (int i = 0; i < 7; ++i) state = yard.step({watching});
            if (!entity_in(state, target) != (row.end == breaks)) note_fault(name + (row.end == breaks ? " leaves it whole" : " breaks it"), "flight");
            if (!entity_in(state, id) != (row.end != passes)) note_fault(name + (row.end == passes ? " is stopped" : " flies on"), "flight");
        }
    }
}

CIRCUIT_TEST("fire lights a TNT cart, a stand takes no potion and a still allay heals, as recorded") {
    // Recorded on both servers (vehicles/targets).
    for (auto game : games) {
        Yard yard(game);
        for (const auto* type : {"small_fireball", "fireball"}) {
            yard.open(yard.ready);
            SummonEntity charge{"minecraft:tnt_minecart", {6.5, 64., 8.5}, {}};
            charge.cart.emplace().device = ExplosiveCart{};
            auto state = yard.step({watching, charge});
            require(state.level(home).entities.size() == 1, "a cart");
            const auto cart = state.level(home).entities.front().id;
            SummonEntity ball{std::format("minecraft:{}", type), {3.2, 64.2, 8.5}, {.9, 0., 0.}};
            ball.projectile.emplace().directional.emplace().acceleration = 0.;
            ball.projectile->item = ItemStack{items::fire_charge, 1};
            state = yard.step({watching, ball});
            for (int i = 0; i < 7; ++i) state = yard.step({watching});
            const auto* left = entity_in(state, cart);
            if (!left || !left->minecart().load) {
                note_fault(std::format("the cart does not outlive a {} on {}", type, game), "after-effect");
                continue;
            }
            const auto fuse = std::get<ExplosiveCart>(left->minecart().load->device).fuse;
            if (fuse <= 0 || fuse >= 80) note_fault(std::format("a {} does not light the cart on {}: {}", type, game, fuse), "after-effect");
        }

        auto hurt = yard.hatch(EntityKind::allay, {6.5, 64., 8.5}).value();
        auto& allay = hurt.level(home).entities.front();
        const auto id = allay.id;
        still(allay);
        allay.hostile_mob().health = 10.f;
        yard.open(hurt);
        for (int i = 0; i < 20; ++i) hurt = yard.step({watching});
        if (health(*entity_in(hurt, id)) != 12.f) note_fault(std::format("a still allay has {} of 12 on {}", health(*entity_in(hurt, id)), game), "after-effect");

        auto data = std::make_shared<GameData>();
        data->splash_effects_of = [](const ItemStack&) {
            GameData::SplashEffects potion;
            potion.effects.emplace_back(effects::id("poison").value(), effects::Level{0, 900});
            return potion;
        };
        yard.options.data = data;
        for (const auto kind : {EntityKind::allay, EntityKind::armor_stand}) {
            auto state = yard.hatch(kind, {6.5, 64., 8.5}).value();
            const auto body = state.level(home).entities.front().id;
            auto& bottle = state.level(home).entities.emplace_back(EntityKind::splash);
            bottle.assign_spawn_id({state.next_entity_id++});
            bottle.uuid = {7, 7};
            bottle.seeded = true;
            bottle.position = {6.5, 67., 8.5};
            bottle.last_tick = state.time;
            bottle.splash().thrown = SnowballThrow{{}, 0, 0, true, {items::splash_potion, 1}};
            bottle.splash().thrown->ownerless = true;
            yard.open(state);
            for (int i = 0; i < 20; ++i) state = yard.step({watching});
            require(state.level(home).entities.size() == 1, "the bottle broke");
            const auto& got = entity_in(state, body)->animal_effects();
            if (got.empty() != (kind == EntityKind::armor_stand)) note_fault(std::format("{} effects on {} on {}", got.size(), entity_kind_name(kind), game), "after-effect");
        }
        yard.options.data.reset();
    }
}

CIRCUIT_TEST("an enderman hurt by a blast without an author may teleport and keeps the push") {
    // 3 of 8 recorded ones stood 7.8 to 10.2 blocks away in the tick of the wound.
    for (auto game : games) for (const bool cart : {false, true}) {
        Yard yard(game);
        auto before = yard.hatch(EntityKind::enderman, {8.5, 64., 8.5}).value();
        const auto pattern = before.level(home).entities.front();
        auto& crowd = before.level(home).entities;
        crowd.clear();
        constexpr Vec3 at{8.5, 64., 8.5};
        // Apart from each other, so that nothing but the blast pushes them.
        for (int i = 0; i < 24; ++i) {
            auto e = pattern;
            e.assign_spawn_id({before.next_entity_id++});
            e.uuid = {25, e.id.value};
            const double turn = i * .26;
            e.position = {at.x + 5. * std::cos(turn), at.y, at.z + 5. * std::sin(turn)};
            e.own_random = 0x5DEECE66DULL * (2 * i + 1) & ((1ULL << 48) - 1);
            crowd.push_back(std::move(e));
        }
        WorldDump after;
        if (cart) {
            SummonEntity one{"minecraft:tnt_minecart", at, {}};
            one.cart.emplace().device = ExplosiveCart{1};
            yard.open(before);
            after = yard.step({watching, one});
            for (int i = 0; i < 4 && std::ranges::contains(after.level(home).entities, EntityKind::minecart, &Entity::kind); ++i)
                after = yard.step({watching});
        } else after = yard.blast(before, at);
        int moved = 0;
        for (const auto& old : before.level(home).entities) {
            const auto* now = entity_in(after, old.id);
            require(now != nullptr, "all endermen remain");
            moved += std::hypot(now->position.x - old.position.x, now->position.z - old.position.z) > 1.;
            const auto v = now->velocity;
            const double push = std::hypot(v.x, v.y, v.z), i = cart ? 1. - 5. / 8. : impact(5.);
            if (!(health(*now) < health(old)) || (std::abs(push - i) > 1e-5 && std::abs(push - i * .98) > 1e-5))
                note_fault(std::format("push {} for {}, health {}", push, i, health(*now)), "enderman");
        }
        if (!moved || moved == 24) note_fault(std::format("{} of 24 moved, cart {}, on {}", moved, cart, game), "enderman");
    }
}

CIRCUIT_TEST("a blast breaks the shulker bullets in reach") {
    // Recorded at 1 to 7 blocks and at 8.2.
    for (auto game : games) {
        Yard yard(game);
        yard.open(yard.ready);
        std::vector<CommandBody> fire{watching};
        constexpr double gaps[]{2., 5., 7., 8.4};
        for (const double gap : gaps) {
            SummonEntity one{"minecraft:shulker_bullet", {1.5 + gap, 65., 8.5}, {}};
            one.projectile.emplace().directional.emplace().acceleration = 0.;
            fire.push_back(one);
        }
        const auto before = yard.step(std::move(fire));
        const auto after = yard.blast(before, {1.5, 65., 8.5});
        const auto left = std::ranges::count(after.level(home).entities, EntityKind::shulker_bullet, &Entity::kind);
        require(std::ranges::count(before.level(home).entities, EntityKind::shulker_bullet, &Entity::kind) == 4 && left == 1 &&
                std::ranges::count(yard.strict->trace(), TraceKind::bullet_broken, &TraceRecord::kind) == 3,
                std::format("{} bullets left on {}", left, game));
    }
}

CIRCUIT_TEST("a crystal's saved motion adds no projectile knockback to its radial push") {
    for (auto game : games) {
        Yard yard(game);
        for (auto kind : {EntityKind::villager, EntityKind::cod}) {
            auto before = yard.hatch(kind, {8.5, 64., 8.5}).value();
            const auto target = before.level(home).entities.front().id;
            auto& gem = before.level(home).entities.emplace_back(EntityKind::end_crystal);
            gem.assign_spawn_id({before.next_entity_id++});
            gem.uuid = {24, gem.id.value};
            gem.position = {8.5, 64., 5.5};
            const auto strike = [&](double motion) {
                gem.velocity.x = motion;
                yard.open(before);
                const auto after = yard.step({watching, PlayerMode{user, 1}, PlayerAttackAnimal{user, gem.id, 30}});
                const auto* body = entity_in(after, target);
                require(body && health(*body) == 0.f && body->velocity.z > 0., "lethal push away from the crystal");
                return std::pair{body->position, body->velocity};
            };
            const auto resting = strike(0.);
            require(strike(1.) == resting, "no sideways push from the crystal's Motion");
        }
    }
}

CIRCUIT_TEST("every explosion hurts and pushes creatures by its power") {
    // The recordings of beds and anchors (201 bodies) and of the other sources
    // (12 kinds, 16 distances) all follow this formula.
    enum class Source { anchor, crystal, creeper, charged, cart, wind };
    constexpr std::array kinds{EntityKind::villager, EntityKind::cow, EntityKind::chicken, EntityKind::pig, EntityKind::sheep,
                               EntityKind::iron_golem, EntityKind::enderman, EntityKind::bat, EntityKind::cod,
                               EntityKind::endermite, EntityKind::shulker, EntityKind::armor_stand};
    constexpr Vec3 at{8.5, 64., 5.5};
    for (auto game : games) {
        Yard yard(game);
        for (const auto source : {Source::anchor, Source::crystal, Source::creeper, Source::charged, Source::cart, Source::wind})
            for (const auto kind : kinds) for (const double far : {1.2, 3.}) {
                const auto name = std::format("source {} and {} at {} on {}", static_cast<int>(source), entity_kind_name(kind), far, game);
                auto before = yard.hatch(kind, {8.5, 64., at.z + far}).value();
                const auto body = before.level(home).entities.front();
                std::vector<CommandBody> act{watching, PlayerMode{user, 1}};
                const double power = source == Source::anchor ? 5. : source == Source::creeper ? 3. : source == Source::cart ? 4. :
                                     source == Source::wind ? 3. : 6.;
                if (source == Source::anchor) {
                    act.push_back(SetPlayerSlot{user, hotbar_first, {}});
                    act.push_back(place({8, 64, 5}, registry_block("respawn_anchor", {{"charges", "1"}})));
                    act.push_back(PlayerUse{user, hotbar_first, {8, 64, 5}, Direction::up, Direction::south, Direction::south, false, false, 3, 3});
                } else if (source == Source::creeper || source == Source::charged) {
                    auto& e = before.level(home).entities.emplace_back(EntityKind::creeper);
                    e.assign_spawn_id({before.next_entity_id++});
                    e.uuid = {24, e.id.value};
                    e.position = at;
                    e.on_ground = true;
                    auto& c = e.creeper();
                    c.no_ai = false;
                    c.ignited = true;
                    c.fuse = 1;
                    c.powered = source == Source::charged;
                } else {
                    SummonEntity one{source == Source::crystal ? "minecraft:end_crystal" : source == Source::cart ? "minecraft:tnt_minecart" :
                                     "minecraft:breeze_wind_charge", at, {}};
                    if (source == Source::crystal) one.crystal.emplace();
                    else if (source == Source::cart) one.cart.emplace().device = ExplosiveCart{1};
                    else {
                        one.position.y += .5;
                        one.velocity = {0., -.8, 0.};
                        one.projectile.emplace().directional.emplace();
                    }
                    yard.open(before);
                    before = yard.step({watching, PlayerMode{user, 1}, one});
                    if (source == Source::crystal) {
                        const auto gem = std::ranges::find(before.level(home).entities, EntityKind::end_crystal, &Entity::kind);
                        require(gem != before.level(home).entities.end(), "a crystal");
                        act.push_back(PlayerAttackAnimal{user, gem->id, 30});
                    }
                }
                std::optional<Vec3> center;
                const auto boom = [&] {
                    const auto& trace = yard.strict->trace();
                    const auto it = std::ranges::find(trace, TraceKind::explosion, &TraceRecord::kind);
                    if (it != trace.end()) center = Vec3{std::bit_cast<double>(it->a), std::bit_cast<double>(it->b), std::bit_cast<double>(it->c)};
                };
                boom();
                auto after = before;
                if (!center) {
                    yard.open(before);
                    after = yard.step(std::move(act));
                    boom();
                }
                for (int i = 0; i < 6 && !center; ++i) after = yard.step({watching}), boom();
                if (!center) { note_fault(name + ": no explosion", "source"); continue; }
                const auto* now = entity_in(after, body.id);
                if (kind == EntityKind::armor_stand) {
                    if (source != Source::wind && now) note_fault(name + ": the stand remains", "source");
                    continue;
                }
                if (!now) { note_fault(name + " is gone", "source"); continue; }
                const double d = std::hypot(8.5 - center->x, 64. - center->y, at.z + far - center->z), i = 1. - d / (2. * power);
                const auto v = now->velocity;
                // The turn of a bat after the blast slows its climb, also without a mind.
                const double climb = kind == EntityKind::bat ? v.y / .6 : v.y;
                const double push = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z), lost = health(body) - health(*now);
                const double loss = source == Source::wind ? 0. : std::min<double>(health(body), (i * i + i) / 2. * 14. * power + 1.);
                const double moved = kind == EntityKind::shulker ? 0. : i;
                // A body that ticks after the blast has slowed by a tick's drag.
                if (kind != EntityKind::shulker && std::abs(lost - loss) > 2e-3) note_fault(std::format("{} loses {}, not {}", name, lost, loss), "source");
                const double slowed = std::sqrt(v.x * v.x + climb * climb + v.z * v.z);
                if (std::abs(push - moved) > 1e-5 && std::abs(slowed - moved) > 1e-5 && std::abs(slowed - moved * .98) > 1e-5)
                    note_fault(std::format("{} is pushed by {}, not {}", name, push, moved), "source");
            }
    }
}
} // namespace
